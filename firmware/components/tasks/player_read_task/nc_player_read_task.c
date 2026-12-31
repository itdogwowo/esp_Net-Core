// nc_player_read_task.c — player_read_task：media 讀入 stage。
// 2026-12-26 由 player_task 拆出：開 file／AVI／JPEG seq，逐 frame 讀 bytes 去
// caller 嘅 buffer（raw = RGB565_BE frame；JPEG/AVI = 壓縮 JPEG bytes）。
// request（queue＋notify）；NEXT 可 start/wait 拆開做 read-ahead（雙 buffer）。
#include "nc_player_read.h"

#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nc_task.h"

static const char *TAG = "player_read";

#define READ_REQ_OPEN  1
#define READ_REQ_NEXT  2
#define READ_REQ_CLOSE 3
#define PLAYER_SEQ_MAX NC_MEDIA_SEQ_MAX   // 同 nc_media probe 上限一致

typedef struct {
    uint8_t     cmd;
    const nc_media_entry_t *e;
    uint32_t    start_frame;
    uint32_t    frame_count;
    uint8_t    *dst;
    size_t      cap;
    uint32_t    timeout_ms;
    TaskHandle_t waiter;
} read_req_t;

static QueueHandle_t s_q;
static SemaphoreHandle_t s_done;
static volatile bool s_last_ok;
static size_t s_last_len;
static bool s_last_raw;

static FILE *s_rf;
static nc_media_avi_t s_avi;
static bool s_avi_open;
static char (*s_seq)[NC_MEDIA_NAME_MAX];
static int s_seq_n;
static nc_media_kind_t s_kind;
static uint16_t s_w, s_h;
static uint32_t s_start, s_frames, s_idx;
static char s_path[NC_MEDIA_PATH_MAX];
static bool s_async_pending;

static int jpg_cmp(const void *a, const void *b)
{
    return strcmp((const char *)a, (const char *)b);
}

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
            continue;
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

static void read_close_impl(void)
{
    if (s_rf != NULL) {
        fclose(s_rf);
        s_rf = NULL;
    }
    if (s_avi_open) {
        nc_media_avi_close(&s_avi);
        s_avi_open = false;
    }
    if (s_seq != NULL) {
        heap_caps_free(s_seq);
        s_seq = NULL;
    }
    s_seq_n = 0;
    s_start = 0;
    s_idx = 0;
    s_frames = 0;
}

static void read_open_impl(const nc_media_entry_t *e, uint32_t start_frame,
                           uint32_t frame_count)
{
    read_close_impl();
    snprintf(s_path, sizeof(s_path), "%s", e->path);
    s_kind = e->kind;
    s_w = e->w;
    s_h = e->h;
    s_start = start_frame;
    s_frames = frame_count;

    // 範圍再守一次（player 已用 nc_media_frame_range 計好；呢度防止 probe 後檔案變咗）。
    if (e->frames == 0 || start_frame >= e->frames || frame_count == 0 ||
        frame_count > e->frames - start_frame) {
        ESP_LOGW(TAG, "open 範圍無效：%s（start=%u count=%u frames=%u）", s_path,
                 (unsigned)start_frame, (unsigned)frame_count, (unsigned)e->frames);
        read_close_impl();
        s_last_ok = false;
        return;
    }

    if (s_kind == NC_MEDIA_KIND_RAW_RGB565) {
        s_rf = fopen(s_path, "rb");
        if (s_rf != NULL && start_frame > 0) {
            const uint64_t off = (uint64_t)start_frame * (uint64_t)s_w *
                                 (uint64_t)s_h * 2u;
            if (off > (uint64_t)LONG_MAX || fseek(s_rf, (long)off, SEEK_SET) != 0) {
                fclose(s_rf);
                s_rf = NULL;
            }
        }
    } else if (s_kind == NC_MEDIA_KIND_AVI_MJPEG) {
        s_avi_open = (nc_media_avi_open(&s_avi, s_path) == 0);
        if (s_avi_open && nc_media_avi_skip(&s_avi, start_frame) != 0) {
            // probe 的 frames 同實際 chunk 數唔一致／檔案壞：明確失敗，唔靜默讀第 0 格。
            nc_media_avi_close(&s_avi);
            s_avi_open = false;
        }
    } else if (s_kind == NC_MEDIA_KIND_JPEG_SEQ) {
        s_seq_n = seq_load(s_path, &s_seq);
        if (s_seq_n > 0 && (start_frame >= (uint32_t)s_seq_n ||
                            frame_count > (uint32_t)s_seq_n - start_frame)) {
            ESP_LOGW(TAG, "seq 實際格數唔夠：%s（start=%u count=%u seq=%d）", s_path,
                     (unsigned)start_frame, (unsigned)frame_count, s_seq_n);
            read_close_impl();
            s_last_ok = false;
            return;
        }
    }
    s_last_ok = (s_kind == NC_MEDIA_KIND_RAW_RGB565) ? (s_rf != NULL)
              : (s_kind == NC_MEDIA_KIND_AVI_MJPEG) ? s_avi_open
              : (s_kind == NC_MEDIA_KIND_JPEG_SEQ) ? (s_seq_n > 0)
              : false;
    if (!s_last_ok) {
        ESP_LOGW(TAG, "open 失敗：%s（kind=%d）", s_path, (int)s_kind);
        read_close_impl();
    }
}

static bool read_next_impl(uint8_t *dst, size_t cap, size_t *len_out, bool *is_raw_out)
{
    if (s_idx >= s_frames) {
        return false;
    }
    bool is_raw = false;
    size_t len = 0;

    if (s_kind == NC_MEDIA_KIND_RAW_RGB565) {
        const size_t need = (size_t)s_w * (size_t)s_h * 2u;
        if (s_rf == NULL || need > cap || fread(dst, 1, need, s_rf) != need) {
            return false;
        }
        len = need;
        is_raw = true;
    } else if (s_kind == NC_MEDIA_KIND_AVI_MJPEG) {
        if (!s_avi_open) {
            return false;
        }
        const int r = nc_media_avi_next(&s_avi, dst, cap, &len);
        if (r != 1) {
            return false;
        }
    } else if (s_kind == NC_MEDIA_KIND_JPEG_SEQ) {
        const uint32_t si = s_start + s_idx;
        if (si >= (uint32_t)s_seq_n) {
            return false;
        }
        char fp[NC_MEDIA_PATH_MAX + NC_MEDIA_NAME_MAX + 4];
        snprintf(fp, sizeof(fp), "%s/%s", s_path, s_seq[si]);
        FILE *jf = fopen(fp, "rb");
        if (jf == NULL) {
            return false;
        }
        fseek(jf, 0, SEEK_END);
        const long jsz = ftell(jf);
        fseek(jf, 0, SEEK_SET);
        if (jsz <= 0 || (size_t)jsz > cap ||
            fread(dst, 1, (size_t)jsz, jf) != (size_t)jsz) {
            fclose(jf);
            return false;
        }
        fclose(jf);
        len = (size_t)jsz;
    } else {
        return false;
    }

    s_idx++;
    *len_out = len;
    *is_raw_out = is_raw;
    return true;
}

static void read_loop(void *arg)
{
    (void)arg;
    while (!nc_task_exit_requested()) {
        read_req_t req;
        if (xQueueReceive(s_q, &req, pdMS_TO_TICKS(200)) != pdTRUE) {
            continue;
        }
        bool ok = false;
        size_t len = 0;
        bool raw = false;
        switch (req.cmd) {
        case READ_REQ_OPEN:
            if (req.e != NULL) {
                read_open_impl(req.e, req.start_frame, req.frame_count);
                ok = s_last_ok;
            }
            break;
        case READ_REQ_NEXT:
            if (req.dst != NULL) {
                ok = read_next_impl(req.dst, req.cap, &len, &raw);
            }
            break;
        case READ_REQ_CLOSE:
            read_close_impl();
            ok = true;
            break;
        default:
            break;
        }
        s_last_ok = ok;
        s_last_len = len;
        s_last_raw = raw;
        if (s_done != NULL) {
            xSemaphoreGive(s_done);
        }
        nc_task_beat();
    }
    read_close_impl();
}

static esp_err_t read_start(const nc_task_res_view_t *res, int nres)
{
    (void)res;
    (void)nres;
    if (s_q == NULL) {
        s_q = xQueueCreate(1, sizeof(read_req_t));
    }
    if (s_done == NULL) {
        s_done = xSemaphoreCreateBinary();
    }
    if (s_q == NULL || s_done == NULL) {
        return ESP_ERR_NO_MEM;
    }
    xQueueReset(s_q);
    return ESP_OK;
}

static void read_stop(void)
{
}

static const nc_task_loop_t s_loops[] = {
    {
        // ⚠ /data 係 SPI flash：讀 flash 時 IDF 會 disable cache；PSRAM stack 會
        // assert（§7.973 同款）。read task 必須 internal stack（用 ~4KB）。
        .name = "read_loop",
        .fn = read_loop,
        .stack = 4096,
        .stack_in_ext = false,
        .prio = 5,
        .core = NC_TASK_CORE_ANY,
        .layer = 6,
        .period_ms = 0,
        .watchdog = false,
    },
};

static const nc_task_t s_task = {
    .name = "player_read_task",
    .is_task = true,
    .kind = NC_TASK_NORMAL,
    .level = 4,
    .order = 27,
    .on_start = read_start,
    .on_stop = read_stop,
    .loops = s_loops,
    .nloops = 1,
};

NC_TASK_AUTO_REG(player_read, &s_task);

static bool read_request(uint8_t cmd, const nc_media_entry_t *e,
                         uint32_t start_frame, uint32_t frame_count,
                         uint8_t *dst, size_t cap, uint32_t timeout_ms)
{
    if (s_q == NULL || s_done == NULL || s_async_pending) {
        return false;
    }
    (void)xSemaphoreTake(s_done, 0);
    read_req_t r = {
        .cmd = cmd, .e = e, .start_frame = start_frame,
        .frame_count = frame_count, .dst = dst, .cap = cap,
        .timeout_ms = timeout_ms,
        .waiter = xTaskGetCurrentTaskHandle(),
    };
    if (xQueueSend(s_q, &r, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        return false;
    }
    if (xSemaphoreTake(s_done, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        return false;
    }
    return s_last_ok;
}

bool nc_player_read_open(const nc_media_entry_t *e)
{
    return (e != NULL) && nc_player_read_open_range(e, 0, e->frames);
}

bool nc_player_read_open_range(const nc_media_entry_t *e, uint32_t start_frame,
                               uint32_t frame_count)
{
    if (e == NULL || frame_count == 0) {
        return false;
    }
    return read_request(READ_REQ_OPEN, e, start_frame, frame_count, NULL, 0, 2000);
}

bool nc_player_read_start(uint8_t *dst, size_t cap, uint32_t timeout_ms)
{
    if (s_q == NULL || s_done == NULL || dst == NULL || cap == 0 || s_async_pending) {
        return false;
    }
    // 清走上次可能剩低嘅通知，保證 wait 等到嘅係今次。
    (void)xSemaphoreTake(s_done, 0);
    read_req_t r = {
        .cmd = READ_REQ_NEXT, .dst = dst, .cap = cap,
        .timeout_ms = timeout_ms,
        .waiter = xTaskGetCurrentTaskHandle(),
    };
    if (xQueueSend(s_q, &r, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        return false;
    }
    s_async_pending = true;
    return true;
}

bool nc_player_read_wait(size_t *len_out, bool *is_raw_out, uint32_t timeout_ms)
{
    if (!s_async_pending) {
        return false;
    }
    if (xSemaphoreTake(s_done, pdMS_TO_TICKS(timeout_ms)) != pdTRUE) {
        return false;       // 仲未完成：pending 留住，caller cleanup 可以再等
    }
    s_async_pending = false;
    if (!s_last_ok) {
        return false;
    }
    if (len_out != NULL) {
        *len_out = s_last_len;
    }
    if (is_raw_out != NULL) {
        *is_raw_out = s_last_raw;
    }
    return true;
}

bool nc_player_read_next(uint8_t *dst, size_t cap, size_t *len_out,
                         bool *is_raw_out, uint32_t timeout_ms)
{
    if (dst == NULL || len_out == NULL || is_raw_out == NULL) {
        return false;
    }
    const uint32_t t = timeout_ms > 0 ? timeout_ms : 2000;
    if (!nc_player_read_start(dst, cap, t)) {
        return false;
    }
    return nc_player_read_wait(len_out, is_raw_out, t);
}

void nc_player_read_close(void)
{
    // 如果仲有一個 async read 未 wait，先等佢完咗，否則通知會亂。
    if (s_async_pending) {
        size_t l = 0;
        bool r = false;
        (void)nc_player_read_wait(&l, &r, 2000);
    }
    (void)read_request(READ_REQ_CLOSE, NULL, 0, 0, NULL, 0, 1000);
}
