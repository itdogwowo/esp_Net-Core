// nc_player_decode_task.c — player_decode_task：JPEG → RGB565_BE。
// 由 player_task 原先的 jpeg_to_rgb565_be() 搬出（2026-12-26 read/decode 拆分）；
// 同步 request queue；caller 提供 output buffer。
#include "nc_player_decode.h"

#include <string.h>

#include "esp_jpeg_dec.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nc_task.h"

static const char *TAG = "player_decode";

typedef struct {
    const uint8_t *in;
    size_t   in_len;
    uint8_t *out;
    size_t   out_cap;
    uint16_t expect_w, expect_h;
    uint32_t timeout_ms;
    TaskHandle_t waiter;
} decode_req_t;

static QueueHandle_t s_q;
static SemaphoreHandle_t s_done;
static volatile bool s_last_ok;

static bool decode_jpeg_impl(const uint8_t *in, size_t in_len, uint8_t *out,
                             size_t out_cap, uint16_t expect_w, uint16_t expect_h)
{
    jpeg_dec_config_t cfg = DEFAULT_JPEG_DEC_CONFIG();
    // 同之前一樣：decode 用 RGB565_LE，再 in-place byteswap 去 panel 的 RGB565_BE。
    cfg.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
    jpeg_dec_handle_t dh = NULL;
    jpeg_error_t je = jpeg_dec_open(&cfg, &dh);
    if (je != JPEG_ERR_OK) {
        return false;
    }
    jpeg_dec_io_t io;
    jpeg_dec_header_info_t info;
    memset(&io, 0, sizeof(io));
    memset(&info, 0, sizeof(info));
    io.inbuf = (uint8_t *)in;
    io.inbuf_len = in_len;
    je = jpeg_dec_parse_header(dh, &io, &info);
    if (je == JPEG_ERR_OK) {
        const size_t need = (size_t)info.width * (size_t)info.height * 2u;
        if (info.width == 0 || info.height == 0 || need > out_cap ||
            info.width != expect_w || info.height != expect_h) {
            je = JPEG_ERR_INVALID_PARAM;
        } else {
            io.outbuf = out;
            io.out_size = (int)need;
            je = jpeg_dec_process(dh, &io);
            if (je == JPEG_ERR_OK) {
                const size_t npx = (size_t)info.width * (size_t)info.height;
                for (size_t i = 0; i < npx; i++) {
                    uint8_t *p = out + i * 2u;
                    const uint8_t t = p[0];
                    p[0] = p[1];
                    p[1] = t;
                }
            }
        }
    }
    (void)jpeg_dec_close(dh);
    if (je != JPEG_ERR_OK) {
        ESP_LOGW(TAG, "JPEG decode err=%d (%ux%u)", (int)je,
                 (unsigned)expect_w, (unsigned)expect_h);
    }
    return je == JPEG_ERR_OK;
}

static void decode_loop(void *arg)
{
    (void)arg;
    while (!nc_task_exit_requested()) {
        decode_req_t req;
        if (xQueueReceive(s_q, &req, pdMS_TO_TICKS(200)) != pdTRUE) {
            continue;
        }
        s_last_ok = decode_jpeg_impl(req.in, req.in_len, req.out, req.out_cap,
                                     req.expect_w, req.expect_h);
        if (s_done != NULL) {
            xSemaphoreGive(s_done);
        }
        nc_task_beat();
    }
}

static esp_err_t decode_start(const nc_task_res_view_t *res, int nres)
{
    (void)res;
    (void)nres;
    if (s_q == NULL) {
        s_q = xQueueCreate(1, sizeof(decode_req_t));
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

static void decode_stop(void)
{
}

static const nc_task_loop_t s_loops[] = {
    {
        .name = "decode_loop",
        .fn = decode_loop,
        .stack = 8192,
        .stack_in_ext = true,
        .prio = 5,
        .core = NC_TASK_CORE_ANY,
        .layer = 6,
        .period_ms = 0,
        .watchdog = false,
    },
};

static const nc_task_t s_task = {
    .name = "player_decode_task",
    .is_task = true,
    .kind = NC_TASK_NORMAL,
    .level = 4,
    .order = 28,
    .on_start = decode_start,
    .on_stop = decode_stop,
    .loops = s_loops,
    .nloops = 1,
};

NC_TASK_AUTO_REG(player_decode, &s_task);

bool nc_player_decode_jpeg(const uint8_t *in, size_t in_len,
                           uint8_t *out, size_t out_cap,
                           uint16_t expect_w, uint16_t expect_h,
                           uint32_t timeout_ms)
{
    if (s_q == NULL || s_done == NULL || in == NULL || out == NULL || in_len == 0 || out_cap == 0) {
        return false;
    }
    (void)xSemaphoreTake(s_done, 0);
    decode_req_t r = {
        .in = in, .in_len = in_len, .out = out, .out_cap = out_cap,
        .expect_w = expect_w, .expect_h = expect_h,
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
