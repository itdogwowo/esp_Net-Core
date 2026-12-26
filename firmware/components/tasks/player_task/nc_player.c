// player_task — 播放器 controller v2（2026-12-26 read/decode 拆分＋read-ahead）：
// raw RGB565／排序 JPEG sequence／MJPEG AVI。職責：掃 media、開場、pacing、
// 混音 session，唔再自己做 file read／JPEG decode；雙 buffer read-ahead：
//   player_read_task（file/AVI/seq → bytes）
//   → player_decode_task（JPEG → RGB565_BE）
//   → nc_player_mix_frame()（player_mix_task → lvgl page ring → render_task）。
// 只支援 FULLSCREEN；back／confirm 由 hw_action 接住並 nc_player_stop()。
// read(decode) 重疊：wait i 後立即 start read i+1，先 decode/mix i；decode 仍同步。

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
#include "nc_player_mix.h"
#include "nc_player_read.h"
#include "nc_disp_stage.h"
#include "nc_task.h"
#include "nc_tft.h"

#include "sdkconfig.h"

#define PLAYER_JPEG_IN_MAX (1024u * 1024u)

static const char *TAG = "player";

typedef struct {
    char uri[NC_MEDIA_URI_MAX];
    uint8_t mode;
} player_req_t;

static QueueHandle_t s_q;
static volatile bool s_busy;
static volatile bool s_stop_req;
static char s_cur_uri[NC_MEDIA_URI_MAX];
static int s_last_err;
static uint32_t s_done;
static uint32_t s_total;
static uint16_t s_w, s_h;
static RTC_NOINIT_ATTR uint32_t s_dbg_stage;
static volatile int s_dbg_jerr;

// lvgl_task 提供（nc_ui_spec.h 會拉 lvgl.h；player 唔想直接 depend LVGL headers）。
void nc_ui_request_reload(void);

esp_err_t nc_player_play_uri(const char *uri, nc_player_mode_t mode)
{
    if (s_q == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (uri == NULL || uri[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    if (mode != NC_PLAYER_MODE_FULLSCREEN) {
        return ESP_ERR_NOT_SUPPORTED;   // UI mode：下一步
    }
    if (s_busy) {
        return ESP_ERR_INVALID_STATE;
    }
    player_req_t r;
    memset(&r, 0, sizeof(r));
    snprintf(r.uri, sizeof(r.uri), "%s", uri);
    r.mode = (uint8_t)mode;
    return (xQueueSend(s_q, &r, 0) == pdTRUE) ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t nc_player_stop(void)
{
    s_stop_req = true;
    return ESP_OK;
}

bool nc_player_busy(void)
{
    return s_busy;
}

int nc_player_status_json(char *out, size_t cap)
{
    if (out == NULL || cap == 0) {
        return 0;
    }
    return snprintf(out, cap,
                    "{\"busy\":%d,\"err\":%d,\"done\":%u,\"total\":%u,"
                    "\"w\":%u,\"h\":%u,\"uri\":\"%s\",\"stage\":%u,"
                    "\"jerr\":%d}",
                    s_busy ? 1 : 0, s_last_err, (unsigned)s_done, (unsigned)s_total,
                    (unsigned)s_w, (unsigned)s_h, s_cur_uri,
                    (unsigned)s_dbg_stage, s_dbg_jerr);
}

static uint8_t *player_alloc_buf(size_t bytes)
{
    return (uint8_t *)heap_caps_aligned_alloc(16, bytes,
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

// 2026-12-26 拆分＋read-ahead：read 由 player_read_task、JPEG decode 由
// player_decode_task；player_task 只做 orchestration＋pacing。
// 雙 buffer：wait 到 frame i 之後，即刻 start read i+1（背景讀），先 decode/mix i；
// 所以 read 下一格同 decode/mix 當前格重疊。decode 仍係同步 call（未 async）。
static esp_err_t play_entry_fullscreen(const nc_media_entry_t *e)
{
    if (e->w == 0 || e->h == 0 || e->fps == 0 || e->frames == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (e->w > nc_tft_view_width() || e->h > nc_tft_view_height()) {
        return ESP_ERR_INVALID_ARG;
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
    esp_err_t err = ESP_OK;

    s_dbg_stage = 4;
    if (!nc_player_read_open(e)) {
        err = ESP_FAIL;
    } else {
        read_on = true;
        if (nc_player_mix_begin()) {
            mix_on = true;
            s_dbg_stage = 5;
        } else {
            err = ESP_ERR_INVALID_STATE;
        }
    }

    s_dbg_stage = 7;
    s_total = e->frames;
    const int64_t t_start = esp_timer_get_time();
    int cur = 0;
    if (err == ESP_OK) {
        if (nc_player_read_start(raw_kind ? frame[0] : inbuf[0],
                                 in_cap, 2000)) {
            read_pending = true;
        } else {
            err = ESP_FAIL;
        }
    }

    for (int i = 0; err == ESP_OK && i < (int)e->frames && !s_stop_req; i++) {
        size_t len = 0;
        bool is_raw = false;
        s_dbg_stage = 8;
        if (!read_pending || !nc_player_read_wait(&len, &is_raw, 3000)) {
            // 如果係 timeout，pending 仲喺度：留 read_pending=true 畀 cleanup 再等。
            if (!read_pending) {
                read_pending = false;
            }
            err = ESP_FAIL;
            break;
        }
        read_pending = false;

        const int nxt = cur ^ 1;
        if (i + 1 < (int)e->frames) {
            // 先排下一格 read，再 decode/mix 今格 → read 同 decode/mix 重疊。
            if (!nc_player_read_start(raw_kind ? frame[nxt] : inbuf[nxt],
                                      in_cap, 2000)) {
                err = ESP_FAIL;
                break;
            }
            read_pending = true;
        }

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
            if (!nc_player_decode_jpeg(inbuf[cur], len, frame[cur], frame_bytes,
                                       e->w, e->h, 2000)) {
                err = ESP_FAIL;
                break;
            }
        }

        s_dbg_stage = 9;
        if (!nc_player_mix_frame(frame[cur], e->w, e->h,
                                 NC_DISP_FMT_RGB565_BE, 2000)) {
            err = ESP_FAIL;
            break;
        }
        s_dbg_stage = 10;
        s_done = (uint32_t)(i + 1);
        nc_task_beat();

        const int64_t due = t_start + (int64_t)(i + 1) * 1000000 / (int64_t)e->fps;
        while (!s_stop_req) {
            const int64_t now = esp_timer_get_time();
            if (now >= due) {
                break;
            }
            const int64_t left_ms = (due - now) / 1000;
            vTaskDelay(pdMS_TO_TICKS(left_ms > 10 ? 10 : (left_ms > 0 ? left_ms : 1)));
            nc_task_beat();
        }
        cur = nxt;
    }

    // 停／出錯時可能仲有一個 prefetch read 未 wait；等佢完先 close，唔好留 notification。
    if (read_pending) {
        size_t l = 0;
        bool r = false;
        (void)nc_player_read_wait(&l, &r, 2000);
        read_pending = false;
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
            s_dbg_stage = 1;
            s_busy = true;
            s_stop_req = false;
            s_dbg_jerr = 0;
            s_done = 0;
            s_last_err = (int)ESP_OK;
            snprintf(s_cur_uri, sizeof(s_cur_uri), "%s", r.uri);
            s_total = 0;
            s_w = 0;
            s_h = 0;

            nc_media_list_t *list = heap_caps_malloc(sizeof(*list),
                                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            nc_media_entry_t e;
            memset(&e, 0, sizeof(e));
            esp_err_t err = ESP_ERR_NO_MEM;
            if (list != NULL) {
                static const char *const roots[] = { "/sd/media", "/data/media" };
                static const uint8_t srcs[] = { 0, 1 };
                if (nc_media_scan_roots(roots, srcs, 2, list) == 0) {
                    for (int i = 0; i < list->count; i++) {
                        if (strcmp(list->items[i].uri, r.uri) == 0) {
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
                err = play_entry_fullscreen(&e);
            }
            s_dbg_stage = 15;
            s_last_err = (int)err;
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "play %s → %s", r.uri, esp_err_to_name(err));
            } else {
                ESP_LOGI(TAG, "play %s done %u frames", r.uri, (unsigned)s_done);
            }
            s_busy = false;
        }
        nc_task_beat();
    }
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
    s_busy = false;
    s_stop_req = false;
    return ESP_OK;
}

static void player_stop(void)
{
    s_stop_req = true;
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
