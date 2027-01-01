// player_task — 播放器 controller v2（2026-12-26 read/decode 拆分＋read-ahead）：
// raw RGB565／排序 JPEG sequence／MJPEG AVI。職責：掃 media、開場、pacing、
// 混音 session，唔再自己做 file read／JPEG decode；雙 buffer read-ahead：
//   player_read_task（file/AVI/seq → bytes）
//   → player_decode_task（JPEG → RGB565_BE）
//   → nc_player_mix_frame()（player_mix_task → lvgl page ring → render_task）。
// 只支援 FULLSCREEN；back／confirm 由 hw_action 接住並 nc_player_stop()。
// read/decode/mix 重疊：async mix 期間等 read i+1、decode i+1。

#include "nc_player.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nc_media.h"
#include "nc_player_decode.h"
#include "nc_player_mode.h"
#include "nc_player_mix.h"
#include "nc_player_read.h"
#include "nc_disp_stage.h"
#include "nc_task.h"
#include "nc_tft.h"

#include "sdkconfig.h"

#define PLAYER_JPEG_IN_MAX (1024u * 1024u)

static const char *TAG = "player";

#define PLAYER_REQ_PLAY    0u
#define PLAYER_REQ_PREPARE 1u

typedef struct {
    char target[NC_MEDIA_URI_MAX];   // is_track=0：media:// URI；is_track=1：FS path
    uint8_t is_track;
    uint8_t mode;
    uint8_t kind;                    // PLAYER_REQ_*
    uint32_t seq;                    // job sequence（stop 用）
    uint32_t start_frame;
    uint32_t frames_mode;
    uint16_t frame_ms;
    uint32_t prep_id;                // kind=PREPARE：owner ack generation
} player_req_t;

static QueueHandle_t s_q;
static volatile bool s_busy;
static volatile uint32_t s_job_seq;     // 最新 enqueue 嘅 job seq（由 1 起）
static volatile uint32_t s_cur_seq;     // worker 而家處理緊嘅 job seq（0 = 冇）
static volatile uint32_t s_stop_upto;   // nc_player_stop()：停所有 seq <= 呢個值嘅 job
static char s_cur_uri[NC_MEDIA_URI_MAX];
static int s_last_err;
static uint32_t s_done;
static uint32_t s_total;
static uint32_t s_start;
static uint16_t s_w, s_h;
static RTC_NOINIT_ATTR uint32_t s_dbg_stage;
static volatile int s_dbg_jerr;

// mode media prepare barrier：prepare job 做齊 probe／alloc／open／mix_begin／
// read0／decode0 之後 park 喺 s_prep_state=READY；content release（RUN）後先
// submit frame0／pacing。s_prep_job_id 對舊 prep_id 查詢回 0。
static volatile uint32_t s_prep_job_id;
static volatile uint8_t  s_prep_state;
static volatile int      s_prep_err;
static volatile bool     s_prep_go;
static volatile bool     s_prep_cancel;

static inline bool job_stopped(void)
{
    return (s_cur_seq != 0u) && (s_stop_upto >= s_cur_seq);
}

// 排隊一個 job。stop 用單調 seq：nc_player_stop() 只停「當時已 enqueue」嘅 job，
// 所以 mode 換場（stop 舊 video → 即刻 play 新 track）可以照排隊，新 job（seq 更大）
// 唔會被舊 stop 誤殺。舊 job 未收工前只准呢種「已 stop」情況再排隊。
static esp_err_t player_enqueue(player_req_t *r)
{
    if (s_q == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_busy && !job_stopped()) {
        return ESP_ERR_INVALID_STATE;
    }
    r->seq = ++s_job_seq;
    if (xQueueSend(s_q, r, 0) != pdTRUE) {
        // queue 得 1 格：如果排緊嗰個舊 job 已經被 stop，可以由新 job 取代。
        player_req_t pend;
        if (xQueuePeek(s_q, &pend, 0) == pdTRUE && s_stop_upto >= pend.seq &&
            xQueueOverwrite(s_q, r) == pdTRUE) {
            return ESP_OK;
        }
        return ESP_ERR_TIMEOUT;
    }
    return ESP_OK;
}

esp_err_t nc_player_play_uri(const char *uri, nc_player_mode_t mode)
{
    if (s_q == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (uri == NULL || uri[0] == '\0' || strlen(uri) >= NC_MEDIA_URI_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    if (mode != NC_PLAYER_MODE_FULLSCREEN) {
        return ESP_ERR_NOT_SUPPORTED;   // UI mode：下一步
    }
    player_req_t r;
    memset(&r, 0, sizeof(r));
    snprintf(r.target, sizeof(r.target), "%s", uri);
    r.is_track = 0;
    r.mode = (uint8_t)mode;
    return player_enqueue(&r);
}

esp_err_t nc_player_play_track(const char *file, uint32_t start_frame,
                               uint32_t frames_mode, uint16_t frame_ms)
{
    if (s_q == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (file == NULL || file[0] == '\0' || strlen(file) >= NC_MEDIA_PATH_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    if (frames_mode > 0 && frame_ms == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    player_req_t r;
    memset(&r, 0, sizeof(r));
    snprintf(r.target, sizeof(r.target), "%s", file);
    r.is_track = 1;
    r.mode = (uint8_t)NC_PLAYER_MODE_FULLSCREEN;
    r.start_frame = start_frame;
    r.frames_mode = frames_mode;
    r.frame_ms = frame_ms;
    return player_enqueue(&r);
}

// ── prepare barrier：video track 預先準備，唔出 frame ─────────────────
esp_err_t nc_player_prepare_track(const char *file, uint32_t start_frame,
                                  uint32_t frames_mode, uint16_t frame_ms,
                                  uint32_t prep_id)
{
    if (s_q == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (file == NULL || file[0] == '\0' || strlen(file) >= NC_MEDIA_PATH_MAX ||
        prep_id == 0u) {
        return ESP_ERR_INVALID_ARG;
    }
    if (frames_mode > 0 && frame_ms == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_busy || s_prep_state == NC_PLAYER_PREP_BUSY ||
        s_prep_state == NC_PLAYER_PREP_READY) {
        return ESP_ERR_INVALID_STATE;
    }
    player_req_t r;
    memset(&r, 0, sizeof(r));
    snprintf(r.target, sizeof(r.target), "%s", file);
    r.is_track = 1;
    r.mode = (uint8_t)NC_PLAYER_MODE_FULLSCREEN;
    r.kind = PLAYER_REQ_PREPARE;
    r.start_frame = start_frame;
    r.frames_mode = frames_mode;
    r.frame_ms = frame_ms;
    r.prep_id = prep_id;
    s_prep_job_id = prep_id;
    s_prep_state = NC_PLAYER_PREP_BUSY;
    s_prep_err = 0;
    s_prep_go = false;
    s_prep_cancel = false;
    const esp_err_t e = player_enqueue(&r);
    if (e != ESP_OK && s_prep_job_id == prep_id) {
        s_prep_state = NC_PLAYER_PREP_NONE;
    }
    return e;
}

int nc_player_prepare_state(uint32_t prep_id, int *err)
{
    if (prep_id == 0u || s_prep_job_id != prep_id) {
        if (err != NULL) {
            *err = 0;
        }
        return (int)NC_PLAYER_PREP_NONE;
    }
    if (err != NULL) {
        *err = s_prep_err;
    }
    return (int)s_prep_state;
}

esp_err_t nc_player_release_prepared(uint32_t prep_id)
{
    if (prep_id == 0u || s_prep_job_id != prep_id ||
        s_prep_state != NC_PLAYER_PREP_READY) {
        return ESP_ERR_INVALID_STATE;
    }
    s_prep_go = true;
    return ESP_OK;
}

esp_err_t nc_player_cancel_prepared(uint32_t prep_id)
{
    if (prep_id == 0u || s_prep_job_id != prep_id) {
        return ESP_OK;
    }
    if (s_prep_state == NC_PLAYER_PREP_BUSY || s_prep_state == NC_PLAYER_PREP_READY) {
        s_prep_cancel = true;
    } else if (s_prep_state == NC_PLAYER_PREP_RELEASED) {
        (void)nc_player_stop();
    }
    return ESP_OK;
}

esp_err_t nc_player_stop(void)
{
    s_stop_upto = s_job_seq;   // 停晒而家已 enqueue（running／pending）嘅 job
    return ESP_OK;
}

bool nc_player_busy(void)
{
    return s_busy;
}

// URI／path 由 caller 控制；escape `"`／`\`（控制字元→'?'）令 status 永遠係合法 JSON。
static void json_escape(char *dst, size_t cap, const char *src)
{
    if (dst == NULL || cap == 0) {
        return;
    }
    size_t o = 0;
    for (; src != NULL && *src != '\0' && o + 1 < cap; src++) {
        const unsigned char c = (unsigned char)*src;
        if (c == '"' || c == '\\') {
            if (o + 2 >= cap) {
                break;
            }
            dst[o++] = '\\';
            dst[o++] = (char)c;
        } else {
            dst[o++] = (c < 0x20) ? '?' : (char)c;
        }
    }
    dst[o] = '\0';
}

int nc_player_status_json(char *out, size_t cap)
{
    if (out == NULL || cap == 0) {
        return 0;
    }
    char esc[NC_MEDIA_URI_MAX * 2];
    json_escape(esc, sizeof(esc), s_cur_uri);
    return snprintf(out, cap,
                    "{\"busy\":%d,\"err\":%d,\"done\":%u,\"total\":%u,\"start\":%u,"
                    "\"w\":%u,\"h\":%u,\"uri\":\"%s\",\"stage\":%u,"
                    "\"jerr\":%d}",
                    s_busy ? 1 : 0, s_last_err, (unsigned)s_done, (unsigned)s_total,
                    (unsigned)s_start, (unsigned)s_w, (unsigned)s_h, esc,
                    (unsigned)s_dbg_stage, s_dbg_jerr);
}

static uint8_t *player_alloc_buf(size_t bytes)
{
    return (uint8_t *)heap_caps_aligned_alloc(16, bytes,
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

// 2026-12-26 拆分＋read-ahead＋async mix：
//   player_read_task → player_decode_task → player_mix_task → page ring → render_task
// Pipeline（雙 frame／inbuf）：start mix i（async，唔等 TFT）→ 喺 mix i 進行中：
//   wait read i+1、decode i+1（JPEG）、（JPEG）start read i+2 → wait mix i → pacing →
//   start mix i+1。即係 read i+1／decode i+1 同 display mix i 重疊。
// 2026-12-31：加 start_frame／frame_count（已由 nc_media_frame_range 計好、clamp 好）。
// 只播 range 內嘅格；s_total = frame_count（實際格數），s_done = 已播格數。
static esp_err_t play_entry_fullscreen(const nc_media_entry_t *e,
                                       uint32_t start_frame, uint32_t frame_count,
                                       uint32_t prep_id)
{
    s_total = frame_count;
    s_done = 0;
    if (e->w == 0 || e->h == 0 || e->fps == 0 || e->frames == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (frame_count == 0 || start_frame >= e->frames ||
        frame_count > e->frames - start_frame || frame_count > 0x7fffffffu) {
        ESP_LOGW(TAG, "range 無效：start=%u count=%u frames=%u", (unsigned)start_frame,
                 (unsigned)frame_count, (unsigned)e->frames);
        return ESP_ERR_INVALID_ARG;
    }
    if (e->w > nc_tft_view_width() || e->h > nc_tft_view_height()) {
        return ESP_ERR_INVALID_ARG;
    }
    if (job_stopped()) {
        s_dbg_stage = 14;
        return ESP_OK;   // 排隊期間已叫 stop：唔開 session、唔讀檔
    }

    s_dbg_stage = 3;
    const size_t frame_bytes = (size_t)e->w * (size_t)e->h * 2u;
    const bool raw_kind = (e->kind == NC_MEDIA_KIND_RAW_RGB565);
    const size_t in_cap = raw_kind ? frame_bytes : PLAYER_JPEG_IN_MAX;
    uint8_t *frame[2] = {NULL, NULL};
    uint8_t *inbuf[2] = {NULL, NULL};
    for (int k = 0; k < 2; k++) {
        frame[k] = player_alloc_buf(frame_bytes);
        if (frame[k] == NULL) {
            goto no_mem;
        }
        if (!raw_kind) {
            inbuf[k] = player_alloc_buf(PLAYER_JPEG_IN_MAX);
            if (inbuf[k] == NULL) {
                goto no_mem;
            }
        }
    }

    bool mix_on = false;
    bool read_on = false;
    bool read_pending = false;
    bool mix_pending = false;
    esp_err_t err = ESP_OK;

    s_dbg_stage = 4;
    if (!nc_player_read_open_range(e, start_frame, frame_count)) {
        err = ESP_FAIL;
    } else {
        read_on = true;
        if (job_stopped()) {
            err = ESP_OK;   // open 完成先見 stop：直接 cleanup，唔 pause lvgl
        } else if (nc_player_mix_begin()) {
            mix_on = true;
            s_dbg_stage = 5;
        } else {
            err = ESP_ERR_INVALID_STATE;
        }
    }

    s_dbg_stage = 7;
    int64_t t_start = esp_timer_get_time();
    int cur = 0;

    if (err == ESP_OK && job_stopped()) {
        goto cleanup;
    }

    // ── Prologue：read0 → start read1 → decode0 → start mix0（async）──
    if (err == ESP_OK) {
        if (!nc_player_read_start(raw_kind ? frame[0] : inbuf[0], in_cap, 2000)) {
            err = ESP_FAIL;
        } else {
            read_pending = true;
        }
    }
    if (err == ESP_OK) {
        size_t len = 0;
        bool is_raw = false;
        s_dbg_stage = 8;
        if (!nc_player_read_wait(&len, &is_raw, 3000)) {
            err = ESP_FAIL;
        } else {
            read_pending = false;
            if (raw_kind) {
                if (!is_raw || len != frame_bytes) {
                    err = ESP_FAIL;
                }
            } else if (is_raw) {
                err = ESP_FAIL;
            } else if (!nc_player_decode_jpeg(inbuf[0], len, frame[0], frame_bytes,
                                              e->w, e->h, 2000)) {
                err = ESP_FAIL;
            }
        }
    }
    if (err == ESP_OK && job_stopped()) {
        goto cleanup;   // decode 期間收到 stop：唔好開始讀下一格／出第一格
    }
    // prepare barrier：decode0 已完成，park 喺 mix_submit 之前等 content release。
    // 期間唔出 frame、唔開始 read1／pacing；cancel／stop 都要 cleanup（resume LVGL）。
    if (err == ESP_OK && prep_id != 0u) {
        if (s_prep_job_id != prep_id) {
            err = ESP_ERR_INVALID_STATE;   // 已被新 prep／cancel 取代：唔好照播
            goto cleanup;
        }
        if (s_prep_cancel || job_stopped()) {
            err = ESP_ERR_INVALID_STATE;
            goto cleanup;
        }
        s_prep_err = 0;
        s_prep_state = NC_PLAYER_PREP_READY;
        ESP_LOGI(TAG, "prepare ready: %s（%u source frames、等 release）",
                 e->path, (unsigned)frame_count);
        while (!s_prep_go && !s_prep_cancel && !job_stopped()) {
            vTaskDelay(pdMS_TO_TICKS(2));
            nc_task_beat();
        }
        if (s_prep_cancel || job_stopped() || !s_prep_go) {
            err = ESP_ERR_INVALID_STATE;
            goto cleanup;
        }
        s_prep_state = NC_PLAYER_PREP_RELEASED;
        t_start = esp_timer_get_time();   // release 時刻 = video pacing 零點
    }
    if (err == ESP_OK && frame_count > 1) {
        if (!nc_player_read_start(raw_kind ? frame[1] : inbuf[1], in_cap, 2000)) {
            err = ESP_FAIL;
        } else {
            read_pending = true;
        }
    }
    if (err == ESP_OK) {
        s_dbg_stage = 9;
        if (!nc_player_mix_submit(frame[0], e->w, e->h,
                                  NC_DISP_FMT_RGB565_BE, 2000)) {
            err = ESP_FAIL;
        } else {
            mix_pending = true;
        }
    }

    for (int i = 0; err == ESP_OK && i < (int)frame_count && !job_stopped(); i++) {
        const int nxt = cur ^ 1;

        // ── 喺 mix i 進行中：等 read i+1、decode i+1、（JPEG）start read i+2 ──
        if (i + 1 < (int)frame_count) {
            if (!read_pending) {
                err = ESP_FAIL;
                break;
            }
            size_t len = 0;
            bool is_raw = false;
            s_dbg_stage = 8;
            if (!nc_player_read_wait(&len, &is_raw, 3000)) {
                err = ESP_FAIL;
                break;
            }
            read_pending = false;
            if (raw_kind) {
                if (!is_raw || len != frame_bytes) {
                    err = ESP_FAIL;
                    break;
                }
            } else {
                if (is_raw) {
                    err = ESP_FAIL;
                    break;
                }
                if (i + 2 < (int)frame_count) {
                    // inbuf[cur] 嘅 decode i 已完成 → free，可讀下一格。
                    if (!nc_player_read_start(inbuf[cur], in_cap, 2000)) {
                        err = ESP_FAIL;
                        break;
                    }
                    read_pending = true;
                }
                if (!nc_player_decode_jpeg(inbuf[nxt], len, frame[nxt],
                                           frame_bytes, e->w, e->h, 2000)) {
                    err = ESP_FAIL;
                    break;
                }
            }
        }

        // ── 等 mix i（TFT）完成 ──
        if (!mix_pending || !nc_player_mix_wait(3000)) {
            err = ESP_FAIL;
            break;
        }
        mix_pending = false;
        s_dbg_stage = 10;
        s_done = (uint32_t)(i + 1);
        nc_task_beat();

        const int64_t due = t_start + (int64_t)(i + 1) * 1000000 / (int64_t)e->fps;
        while (!job_stopped()) {
            const int64_t now = esp_timer_get_time();
            if (now >= due) {
                break;
            }
            const int64_t left_ms = (due - now) / 1000;
            vTaskDelay(pdMS_TO_TICKS(left_ms > 10 ? 10 : (left_ms > 0 ? left_ms : 1)));
            nc_task_beat();
        }
        if (job_stopped()) {
            break;
        }

        if (i + 1 < (int)frame_count) {
            if (raw_kind && i + 2 < (int)frame_count) {
                // raw：frame[cur] 啱啱 mix 完 free → 讀 i+2。
                if (!nc_player_read_start(frame[cur], in_cap, 2000)) {
                    err = ESP_FAIL;
                    break;
                }
                read_pending = true;
            }
            s_dbg_stage = 9;
            if (!nc_player_mix_submit(frame[nxt], e->w, e->h,
                                      NC_DISP_FMT_RGB565_BE, 2000)) {
                err = ESP_FAIL;
                break;
            }
            mix_pending = true;
        }
        cur = nxt;
    }

cleanup:
    // 停／出錯：可能有 async read／mix 仲喺度 → 先等完成（唔好 free 咗 buffer）。
    if (read_pending) {
        size_t l = 0;
        bool r = false;
        (void)nc_player_read_wait(&l, &r, 2000);
        read_pending = false;
    }
    if (mix_pending) {
        (void)nc_player_mix_wait(3000);
        mix_pending = false;
    }
    if (read_on) {
        nc_player_read_close();
    }
    if (mix_on) {
        (void)nc_player_mix_end();
        s_dbg_stage = 13;
    }
    for (int k = 0; k < 2; k++) {
        if (inbuf[k] != NULL) {
            heap_caps_free(inbuf[k]);
        }
        if (frame[k] != NULL) {
            heap_caps_free(frame[k]);
        }
    }
    s_dbg_stage = 14;
    return err;

no_mem:
    for (int k = 0; k < 2; k++) {
        if (inbuf[k] != NULL) {
            heap_caps_free(inbuf[k]);
        }
        if (frame[k] != NULL) {
            heap_caps_free(frame[k]);
        }
    }
    return ESP_ERR_NO_MEM;
}

static void player_loop(void *arg)
{
    (void)arg;
    if (s_q == NULL) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        return;
    }
    while (!nc_task_exit_requested()) {
        player_req_t r;
        if (xQueueReceive(s_q, &r, pdMS_TO_TICKS(100)) == pdTRUE) {
            const bool prep = (r.kind == PLAYER_REQ_PREPARE);
            s_dbg_stage = 1;
            s_cur_seq = r.seq;
            s_busy = true;
            s_dbg_jerr = 0;
            s_done = 0;
            s_last_err = (int)ESP_OK;
            snprintf(s_cur_uri, sizeof(s_cur_uri), "%s", r.target);
            s_total = 0;
            s_start = r.is_track ? r.start_frame : 0u;
            s_w = 0;
            s_h = 0;

            if (s_stop_upto >= s_cur_seq) {
                // 排隊期間已叫 stop：唔 probe／唔讀檔，直接當完成（done=0）。
                s_dbg_stage = 15;
                s_last_err = (int)ESP_OK;
                ESP_LOGI(TAG, "play %s：排隊期間已 stop → 跳過", r.target);
                if (prep && s_prep_job_id == r.prep_id) {
                    s_prep_state = NC_PLAYER_PREP_NONE;
                }
                s_busy = false;
                nc_task_beat();
                continue;
            }
            if (prep && s_prep_cancel) {
                if (s_prep_job_id == r.prep_id) {
                    s_prep_state = NC_PLAYER_PREP_NONE;
                }
                s_busy = false;
                nc_task_beat();
                continue;
            }

            nc_media_entry_t e;
            memset(&e, 0, sizeof(e));
            esp_err_t err = ESP_OK;
            if (r.is_track) {
                // mode JSON video track：直接 probe 檔案（唔 scan 媒體庫）。
                s_dbg_stage = 2;
                if (nc_media_probe_path(r.target, &e) != 0) {
                    ESP_LOGW(TAG,
                             "track %.100s：搵唔到／唔係支援媒體（AVI MJPEG／JPEG seq／"
                             "RAW+sidecar）",
                             r.target);
                    err = ESP_ERR_NOT_FOUND;
                } else {
                    nc_media_frame_range_t rg;
                    const int rr = nc_media_frame_range(
                        e.frames, e.fps, r.start_frame, r.frames_mode,
                        (uint32_t)r.frame_ms, &rg);
                    if (rr != NC_MEDIA_RANGE_OK) {
                        ESP_LOGW(TAG,
                                 "track %.100s：range 無效（start=%u frames_mode=%u "
                                 "frame_ms=%u → %s；media frames=%u fps=%u）",
                                 r.target, (unsigned)r.start_frame,
                                 (unsigned)r.frames_mode, (unsigned)r.frame_ms,
                                 (rr == NC_MEDIA_RANGE_ERR_RANGE) ? "start_frame 越界"
                                                                   : "參數錯誤",
                                 (unsigned)e.frames, (unsigned)e.fps);
                        err = ESP_ERR_INVALID_ARG;
                    } else {
                        s_w = e.w;
                        s_h = e.h;
                        s_total = rg.frames;
                        if (rg.clamped) {
                            ESP_LOGI(TAG,
                                     "track %.100s：%u mode 格 × %u ms @ %u fps 超過剩餘 "
                                     "→ clamp 到 %u source frames（start=%u／media %u）",
                                     r.target, (unsigned)r.frames_mode,
                                     (unsigned)r.frame_ms, (unsigned)e.fps,
                                     (unsigned)rg.frames, (unsigned)rg.start_frame,
                                     (unsigned)e.frames);
                        }
                        err = play_entry_fullscreen(&e, rg.start_frame, rg.frames,
                                                    prep ? r.prep_id : 0u);
                    }
                }
            } else {
                // 舊 URI playback：scan 媒體庫再搵 URI（相容原行為）。
                nc_media_list_t *list = heap_caps_malloc(
                    sizeof(*list), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                err = ESP_ERR_NO_MEM;
                if (list != NULL) {
                    static const char *const roots[] = { "/sd/media", "/data/media" };
                    static const uint8_t srcs[] = { 0, 1 };
                    if (nc_media_scan_roots(roots, srcs, 2, list) == 0) {
                        for (int i = 0; i < list->count; i++) {
                            if (strcmp(list->items[i].uri, r.target) == 0) {
                                e = list->items[i];
                                break;
                            }
                        }
                        err = (e.kind == NC_MEDIA_KIND_NONE) ? ESP_ERR_NOT_FOUND : ESP_OK;
                    } else {
                        err = ESP_FAIL;
                    }
                    heap_caps_free(list);
                }
                s_dbg_stage = 2;
                if (err == ESP_OK) {
                    s_w = e.w;
                    s_h = e.h;
                    s_total = e.frames;
                    err = play_entry_fullscreen(&e, 0, e.frames, 0u);
                }
            }
            s_dbg_stage = 15;
            s_last_err = (int)err;
            if (prep && s_prep_job_id == r.prep_id) {
                if (err != ESP_OK && !s_prep_cancel && s_stop_upto < s_cur_seq) {
                    s_prep_state = NC_PLAYER_PREP_FAILED;
                    s_prep_err = (int)err;
                    ESP_LOGW(TAG, "prepare %s → %s", r.target,
                             esp_err_to_name(err));
                } else {
                    s_prep_state = NC_PLAYER_PREP_NONE;
                    s_prep_err = 0;
                }
            }
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "play %s → %s", r.target, esp_err_to_name(err));
            } else {
                ESP_LOGI(TAG, "play %s done %u/%u frames%s", r.target,
                         (unsigned)s_done, (unsigned)s_total,
                         job_stopped() ? "（stop）" : "");
            }
            s_busy = false;
        }
        nc_task_beat();
    }
}

// mode JSON video／audio track 控制（10 ms）：player_task 自己訂閱 mode state，
// 唔再俾 render_task 直接 call nc_player_play_track／nc_audio_mode_*。
static void player_mode_loop(void *arg)
{
    (void)arg;
    nc_player_mode_tick();
}

static const nc_task_loop_t s_loops[] = {
    {
        .name = "player_loop",
        .fn = player_loop,
        .stack = 6144,
        .prio = 5,
        .core = NC_TASK_CORE_ANY,
        .layer = 6,
        .period_ms = 0,
        .watchdog = false,
    },
    {
        .name = "player_mode_loop",
        .fn = player_mode_loop,
        .stack = 4096,
        .prio = 5,
        .core = NC_TASK_CORE_ANY,
        .layer = 6,
        .period_ms = 10,
        .watchdog = false,
    },
};

static esp_err_t player_start(const nc_task_res_view_t *res, int nres)
{
    (void)res;
    (void)nres;
    if (s_q == NULL) {
        s_q = xQueueCreate(1, sizeof(player_req_t));
        if (s_q == NULL) {
            return ESP_ERR_NO_MEM;
        }
    }
    xQueueReset(s_q);
    nc_player_mode_reset();
    s_busy = false;
    s_job_seq = 0;
    s_cur_seq = 0;
    s_stop_upto = 0;
    return ESP_OK;
}

static void player_stop(void)
{
    nc_player_mode_reset();
    s_stop_upto = s_job_seq;
}

static const nc_task_t s_task = {
    .name = "player_task",
    .is_task = true,
    .kind = NC_TASK_NORMAL,
    .level = 4,
    .order = 25,
    .on_start = player_start,
    .on_stop = player_stop,
    .loops = s_loops,
    .nloops = (int)(sizeof(s_loops) / sizeof(s_loops[0])),
};

NC_TASK_AUTO_REG(player, &s_task);
