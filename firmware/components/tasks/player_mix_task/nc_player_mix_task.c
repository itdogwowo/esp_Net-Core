// nc_player_mix_task.c — player_mix_task：player ↔ render_task 的 display session 整合。
//
// 2026-12-26 新 flow（第一版 fullscreen pass-through）：
//   - LVGL 只做封面／UI；player play 時 pause lvgl_task loop（唔 destroy state）。
//   - player_task decode 出 RGB565_BE frame → 呢個 task 經 nc_display_external_* 交
//     tft 層的 page ring → render_task 照舊 lcd_dispatch→lcd_out push。
//   - render_task 唔需要知 player／layer：仍然係單一輸出 owner。
//   - end：drain → resume lvgl（如有）→ nc_ui_request_reload()（返 UI 揀片）。
//   - 冇 LVGL 的 TFT+player build：lvgl_task 唔存在；下面 weak stub 令 session end
//     唔會 link 失敗，亦冇 UI 要 reload。
// 之後 overlay 合成（UI layer + video layer）會加喺呢個 task；今次先 pass-through。
#include "nc_player_mix.h"

#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "nc_display_out.h"
#include "nc_task.h"

static const char *TAG = "player_mix";

// lvgl_task 有 strong 定義時 override；TFT-only／player-only build 用呢個 no-op。
// （唔想 include LVGL header。）
__attribute__((weak)) void nc_ui_request_reload(void)
{
}

#define MIX_REQ_BEGIN  1
#define MIX_REQ_FRAME  2
#define MIX_REQ_END    3
#define MIX_REQ_SUBMIT 4
#define MIX_REQ_WAIT   5

typedef struct {
    uint8_t     cmd;
    const uint8_t *px;
    uint16_t    w, h;
    uint8_t     fmt;
    uint32_t    timeout_ms;
    TaskHandle_t waiter;
} mix_req_t;

static QueueHandle_t s_q;
static SemaphoreHandle_t s_done;
static bool s_session;
static bool s_frame_pending;     // submit 咗、仲未 drain 完
static volatile bool s_last_ok;

static bool mix_begin_impl(void)
{
    if (s_session) {
        return true;
    }
    // 注意：nc_task_enable("lvgl_task", false) 對 display_loop 呢個 long-running loop
    // 冇效（要個 loop 自己返先會見 enabled）→ 用 nc_display_pause flag。
    nc_display_pause(true);
    // 等 display_loop 做完手頭一輪（200ms 同舊 player_task 一樣），再 drain 已交 UI page。
    vTaskDelay(pdMS_TO_TICKS(200));
    if (!nc_display_external_drain(2000)) {
        ESP_LOGW(TAG, "drain UI page timeout → 恢復 lvgl");
        nc_display_pause(false);
        return false;
    }
    s_session = true;
    s_frame_pending = false;
    ESP_LOGI(TAG, "session begin（lvgl paused）");
    return true;
}

static bool mix_end_impl(void)
{
    if (!s_session) {
        return true;
    }
    const bool drain_ok = nc_display_external_drain(2000);
    s_frame_pending = false;
    nc_display_pause(false);
    nc_ui_request_reload();
    s_session = false;
    ESP_LOGI(TAG, "session end（lvgl resumed%s）", drain_ok ? "" : "，drain timeout");
    return drain_ok;
}

static void mix_loop(void *arg)
{
    (void)arg;
    while (!nc_task_exit_requested()) {
        mix_req_t req;
        if (xQueueReceive(s_q, &req, pdMS_TO_TICKS(200)) != pdTRUE) {
            continue;
        }
        bool ok = false;
        switch (req.cmd) {
        case MIX_REQ_BEGIN:
            ok = mix_begin_impl();
            break;
        case MIX_REQ_FRAME:
            if (s_session && !s_frame_pending) {
                ok = nc_display_external_submit(req.px, 0, 0, req.w, req.h,
                                                req.fmt, req.timeout_ms);
                if (ok) {
                    s_frame_pending = true;
                    ok = nc_display_external_drain(req.timeout_ms);
                    if (ok) {
                        s_frame_pending = false;
                    }
                }
            }
            break;
        case MIX_REQ_SUBMIT:
            if (s_session && !s_frame_pending) {
                ok = nc_display_external_submit(req.px, 0, 0, req.w, req.h,
                                                req.fmt, req.timeout_ms);
                if (ok) {
                    s_frame_pending = true;
                }
            }
            break;
        case MIX_REQ_WAIT:
            if (s_session) {
                if (s_frame_pending) {
                    ok = nc_display_external_drain(req.timeout_ms);
                    if (ok) {
                        s_frame_pending = false;
                    }
                } else {
                    ok = true;
                }
            }
            break;
        case MIX_REQ_END:
            ok = mix_end_impl();
            break;
        default:
            break;
        }
        s_last_ok = ok;
        if (s_done != NULL) {
            xSemaphoreGive(s_done);
        }
        nc_task_beat();
    }
    if (s_session) {
        (void)mix_end_impl();
    }
}

static esp_err_t mix_start(const nc_task_res_view_t *res, int nres)
{
    (void)res;
    (void)nres;
    if (s_q == NULL) {
        s_q = xQueueCreate(1, sizeof(mix_req_t));
    }
    if (s_done == NULL) {
        s_done = xSemaphoreCreateBinary();
    }
    if (s_q == NULL || s_done == NULL) {
        return ESP_ERR_NO_MEM;
    }
    xQueueReset(s_q);
    s_session = false;
    s_frame_pending = false;
    s_last_ok = false;
    return ESP_OK;
}

static void mix_stop(void)
{
    // queue 留返（唔 delete），task manager 會停 loop。
}

static const nc_task_loop_t s_loops[] = {
    {
        .name = "player_mix_loop",
        .fn = mix_loop,
        .stack = 3072,
        .stack_in_ext = true,      // PSRAM stack，唔搶 internal
        .prio = 5,
        .core = NC_TASK_CORE_ANY,
        .layer = 6,
        .period_ms = 0,
        .watchdog = false,
    },
};

static const nc_task_t s_task = {
    .name = "player_mix_task",
    .is_task = true,
    .kind = NC_TASK_NORMAL,
    .level = 4,
    .order = 26,
    .on_start = mix_start,
    .on_stop = mix_stop,
    .loops = s_loops,
    .nloops = 1,
};

NC_TASK_AUTO_REG(player_mix, &s_task);

static bool mix_request(uint8_t cmd, const uint8_t *px, uint16_t w, uint16_t h,
                        uint8_t fmt, uint32_t timeout_ms)
{
    if (s_q == NULL || s_done == NULL) {
        return false;
    }
    (void)xSemaphoreTake(s_done, 0);   // 清舊 completion
    mix_req_t r = {
        .cmd = cmd, .px = px, .w = w, .h = h, .fmt = fmt,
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

bool nc_player_mix_begin(void)
{
    return mix_request(MIX_REQ_BEGIN, NULL, 0, 0, 0, 3000);
}

bool nc_player_mix_frame(const uint8_t *pixels, uint16_t w, uint16_t h,
                         uint8_t fmt, uint32_t timeout_ms)
{
    return mix_request(MIX_REQ_FRAME, pixels, w, h, fmt,
                       timeout_ms > 0 ? timeout_ms : 2000);
}

bool nc_player_mix_submit(const uint8_t *pixels, uint16_t w, uint16_t h,
                          uint8_t fmt, uint32_t timeout_ms)
{
    return mix_request(MIX_REQ_SUBMIT, pixels, w, h, fmt,
                       timeout_ms > 0 ? timeout_ms : 2000);
}

bool nc_player_mix_wait(uint32_t timeout_ms)
{
    return mix_request(MIX_REQ_WAIT, NULL, 0, 0, 0,
                       timeout_ms > 0 ? timeout_ms : 3000);
}

bool nc_player_mix_end(void)
{
    return mix_request(MIX_REQ_END, NULL, 0, 0, 0, 3000);
}
