// player_task — 播放器 producer v0（功能驗證）：
// raw RGB565／排序 JPEG sequence／MJPEG AVI → esp_new_jpeg → nc_tft_submit。
//
// 現階段只支援 FULLSCREEN：先 nc_task_enable("lvgl_task",false) → 等 200 ms →
// nc_task_stop("render_task",2000)，確保唯一 TFT writer，然後由呢個 task
// submit full frame。完結順序回頭 start render、enable lvgl、request UI reload。
// UI mode（LVGL 下共存）下一步（API 已預留，會回 ESP_ERR_NOT_SUPPORTED）。

#include "nc_player.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_jpeg_dec.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nc_media.h"
#include "nc_task.h"
#include "nc_tft.h"

#include "sdkconfig.h"

#define PLAYER_JPEG_IN_MAX (1024u * 1024u)
#define PLAYER_SEQ_MAX      128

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

static int jpg_cmp(const void *a, const void *b)
{
    return strcmp((const char *)a, (const char *)b);
}

/* 排序 folder 內 .jpg name（heap PSRAM）；成功回 count（0 = 唔係 sequence）。 */
static int seq_load(const char *dir, char (**out)[NC_MEDIA_NAME_MAX])
{
    *out = NULL;
    DIR *d = opendir(dir);
    if (d == NULL) {
        return 0;
    }
    char (*names)[NC_MEDIA_NAME_MAX] =
        heap_caps_malloc((size_t)PLAYER_SEQ_MAX * NC_MEDIA_NAME_MAX,
                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (names == NULL) {
        closedir(d);
        return -1;
    }
    int n = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && n < PLAYER_SEQ_MAX) {
        if (de->d_name[0] == '.') {
            continue;   // 跳過 macOS AppleDouble（._xxx.jpg）／隱藏檔
        }
        const size_t l = strlen(de->d_name);
        if (l < 5 || l >= NC_MEDIA_NAME_MAX) {
            continue;
        }
        if (strcasecmp(de->d_name + l - 4, ".jpg") != 0 &&
            strcasecmp(de->d_name + l - 5, ".jpeg") != 0) {
            continue;
        }
        snprintf(names[n], NC_MEDIA_NAME_MAX, "%s", de->d_name);
        n++;
    }
    closedir(d);
    if (n == 0) {
        heap_caps_free(names);
        return 0;
    }
    qsort(names, (size_t)n, NC_MEDIA_NAME_MAX, jpg_cmp);
    *out = names;
    return n;
}

static esp_err_t jpeg_to_rgb565_be(const uint8_t *in, int inlen, uint8_t *out,
                                   int outcap, uint16_t *ow, uint16_t *oh)
{
    jpeg_dec_config_t cfg = DEFAULT_JPEG_DEC_CONFIG();
    // 用 bench 已驗證嘅 RGB565_LE output，再 in-place byteswap 去 panel 要嘅
    // RGB565_BE（唔假設 decoder 嘅 BE output path 同 bench 驗過嘅行為一致）。
    cfg.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
    jpeg_dec_handle_t dh = NULL;
    jpeg_error_t je = jpeg_dec_open(&cfg, &dh);
    if (je != JPEG_ERR_OK) {
        return ESP_FAIL;
    }
    jpeg_dec_io_t io;
    jpeg_dec_header_info_t info;
    memset(&io, 0, sizeof(io));
    memset(&info, 0, sizeof(info));
    io.inbuf = (uint8_t *)in;
    io.inbuf_len = inlen;
    je = jpeg_dec_parse_header(dh, &io, &info);
    if (je == JPEG_ERR_OK) {
        const int need = (int)info.width * (int)info.height * 2;
        if (need <= 0 || need > outcap) {
            je = JPEG_ERR_INVALID_PARAM;
        } else {
            io.outbuf = out;
            io.out_size = need;
            je = jpeg_dec_process(dh, &io);
            if (je == JPEG_ERR_OK) {
                const size_t npx = (size_t)info.width * (size_t)info.height;
                for (size_t i = 0; i < npx; i++) {
                    uint8_t *p = out + i * 2u;
                    const uint8_t t = p[0];
                    p[0] = p[1];
                    p[1] = t;
                }
                *ow = info.width;
                *oh = info.height;
            }
        }
    }
    (void)jpeg_dec_close(dh);
    if (je != JPEG_ERR_OK) {
        s_dbg_jerr = (int)je;
    }
    return (je == JPEG_ERR_OK) ? ESP_OK : ESP_FAIL;
}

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
    uint8_t *frame = jpeg_calloc_align(frame_bytes, 16);
    if (frame == NULL) {
        return ESP_ERR_NO_MEM;
    }
    uint8_t *inbuf = NULL;
    if (e->kind != NC_MEDIA_KIND_RAW_RGB565) {
        inbuf = jpeg_calloc_align(PLAYER_JPEG_IN_MAX, 16);
        if (inbuf == NULL) {
            jpeg_free_align(frame);
            return ESP_ERR_NO_MEM;
        }
    }

    bool lvgl_off = false, render_stopped = false;
    esp_err_t err = ESP_OK;
    FILE *rf = NULL;
    nc_media_avi_t avi;
    memset(&avi, 0, sizeof(avi));
    bool avi_open = false;
    char (*seq_names)[NC_MEDIA_NAME_MAX] = NULL;
    int seq_n = 0;

    if (e->kind == NC_MEDIA_KIND_RAW_RGB565) {
        rf = fopen(e->path, "rb");
        if (rf == NULL) {
            err = ESP_FAIL;
        }
    } else if (e->kind == NC_MEDIA_KIND_AVI_MJPEG) {
        if (nc_media_avi_open(&avi, e->path) != 0) {
            err = ESP_FAIL;
        } else {
            avi_open = true;
        }
    } else if (e->kind == NC_MEDIA_KIND_JPEG_SEQ) {
        seq_n = seq_load(e->path, &seq_names);
        if (seq_n <= 0) {
            err = ESP_FAIL;
        }
    } else {
        err = ESP_ERR_INVALID_ARG;
    }

    s_dbg_stage = 4;
    if (err == ESP_OK) {
        if (nc_task_enable("lvgl_task", false) != ESP_OK) {
            err = ESP_ERR_INVALID_STATE;
        } else {
            lvgl_off = true;
            s_dbg_stage = 5;
            vTaskDelay(pdMS_TO_TICKS(200));
            s_dbg_stage = 6;
            if (nc_task_stop("render_task", 2000) != ESP_OK) {
                err = ESP_ERR_TIMEOUT;
            } else {
                render_stopped = true;
            }
        }
    }

    s_dbg_stage = 7;
    s_total = e->frames;
    const int64_t t_start = esp_timer_get_time();
    for (int i = 0; err == ESP_OK && i < (int)e->frames && !s_stop_req; i++) {
        const uint8_t *jpg = NULL;
        size_t jlen = 0;

        if (e->kind == NC_MEDIA_KIND_RAW_RGB565) {
            if (fseek(rf, (long)i * (long)frame_bytes, SEEK_SET) != 0 ||
                fread(frame, 1, frame_bytes, rf) != frame_bytes) {
                err = ESP_FAIL;
                break;
            }
        } else if (e->kind == NC_MEDIA_KIND_AVI_MJPEG) {
            const int r = nc_media_avi_next(&avi, inbuf, PLAYER_JPEG_IN_MAX, &jlen);
            if (r != 1) {
                err = ESP_FAIL;
                break;
            }
            jpg = inbuf;
        } else {
            const char *nm = seq_names[i % seq_n];
            char fp[NC_MEDIA_PATH_MAX + NC_MEDIA_NAME_MAX + 4];
            snprintf(fp, sizeof(fp), "%s/%s", e->path, nm);
            FILE *jf = fopen(fp, "rb");
            if (jf == NULL) {
                err = ESP_FAIL;
                break;
            }
            fseek(jf, 0, SEEK_END);
            const long jsz = ftell(jf);
            fseek(jf, 0, SEEK_SET);
            if (jsz <= 0 || jsz > (long)PLAYER_JPEG_IN_MAX ||
                fread(inbuf, 1, (size_t)jsz, jf) != (size_t)jsz) {
                fclose(jf);
                err = ESP_FAIL;
                break;
            }
            fclose(jf);
            jpg = inbuf;
            jlen = (size_t)jsz;
        }

        s_dbg_stage = 8;
        if (jpg != NULL) {
            uint16_t dw = 0, dh = 0;
            if (jpeg_to_rgb565_be(jpg, (int)jlen, frame, (int)frame_bytes,
                                  &dw, &dh) != ESP_OK) {
                err = ESP_FAIL;
                break;
            }
            if (dw != e->w || dh != e->h) {
                err = ESP_FAIL;
                break;
            }
        }

        nc_tft_frame_t fr = {
            .pixels = frame, .x = 0, .y = 0, .w = e->w, .h = e->h,
            .format = NC_TFT_FMT_RGB565_BE,
        };
        s_dbg_stage = 9;
        if (nc_tft_submit(&fr) != ESP_OK) {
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
    }

    if (rf != NULL) fclose(rf);
    if (avi_open) nc_media_avi_close(&avi);
    if (seq_names != NULL) heap_caps_free(seq_names);
    if (inbuf != NULL) jpeg_free_align(inbuf);
    jpeg_free_align(frame);

    s_dbg_stage = 11;
    if (render_stopped) {
        (void)nc_task_start("render_task");
    }
    s_dbg_stage = 12;
    if (lvgl_off) {
        (void)nc_task_enable("lvgl_task", true);
        s_dbg_stage = 13;
        nc_ui_request_reload();     // 重繪 LVGL page（唔係 full redraw 都要 reload）
    }
    s_dbg_stage = 14;
    return err;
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
