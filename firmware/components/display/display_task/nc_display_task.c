// nc_display_task.c — 顯示任務：drv_tft（面板）＋ LVGL（UI 引擎）。
//
// 這一層係「顯示輸出」的 owner：
//   · on_start：由 config（hardware.tft＋devices.tft）組 tft cfg → install／init 面板；
//               LVGL init；建 UI（M1 測試頁）。
//   · loop：lv_timer_handler＋UI tick（5 ms 節拍）。
//   · flush：LVGL dirty area → RGB565 byte swap → nc_tft_draw_bitmap（同步 DMA）。
//
// 唔知 pixel／燈／協議：那些係 render／NC4 的事。
// 唔知配置細節：腳位在 hardware.json，面板參數在 driver.json（本檔只係組裝）。
//
// 重要邊界：
//   · LVGL **只可以由呢條 task 郁**（LVGL 唔係 thread-safe）；其他 task 要改 UI 就
//     經 action／queue（M2）。所以呢個 component 唔 export LVGL 物件。
//   · 面板 init 失敗／config 未 enable → on_start 回 NOT_FOUND，任務唔會開 loop
//     （明示，唔會靜默用半死狀態跑）。
#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "nc_cfg.h"
#include "nc_prio.h"
#include "nc_task.h"
#include "nc_tft_drv.h"
#include "nc_ui_demo.h"
#include "nc_ui_data.h"
#include "nc_ui_spec.h"

static const char *TAG = "display";

#define DISP_LINES      40          // partial buffer 行數（舊專案 320×40×2 = 25.6 KB）
#define DISP_PERIOD_MS  5           // LVGL timer handler 節拍

static lv_display_t *s_disp;
static uint8_t      *s_buf1;
static uint8_t      *s_buf2;
static uint32_t      s_flush_fail;
static uint32_t      s_flush_calls;
static uint32_t      s_fps;
static uint32_t      s_last_fps_us;
static bool          s_started;
static bool          s_ui_spec;

static uint32_t tick_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

// RGB565 小端（LVGL native）→ 大端（ST7789 等 SPI 面板要 BE）。
// 自己寫 2-byte swap：唔靠 lv_draw_sw_rgb565_swap 的版本差異（API 細微改名风险）。
static void rgb565_swap_be(uint8_t *buf, size_t px)
{
    for (size_t i = 0; i + 1 < px * 2; i += 2) {
        const uint8_t t = buf[i];
        buf[i] = buf[i + 1];
        buf[i + 1] = t;
    }
}

static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    const int32_t w = lv_area_get_width(area);
    const int32_t h = lv_area_get_height(area);
    if (w > 0 && h > 0) {
        rgb565_swap_be(px_map, (size_t)w * (size_t)h);
        s_flush_calls++;
        if (nc_tft_draw_bitmap(area->x1, area->y1, (int)w, (int)h, px_map) != ESP_OK) {
            s_flush_fail++;
        }
    }
    lv_display_flush_ready(disp);
}

static esp_err_t tft_cfg_from_config(nc_tft_drv_cfg_t *out)
{
    const nc_hardware_cfg_t *hw = nc_cfg_hardware();
    const nc_devices_cfg_t *dv = nc_cfg_devices();

    if (hw == NULL || !hw->tft.enable) {
        ESP_LOGW(TAG, "hardware.json 的 TFT 段未 enable → 唔開顯示");
        return ESP_ERR_NOT_FOUND;
    }
    if (dv == NULL || !dv->tft.present || !dv->tft.enable) {
        ESP_LOGW(TAG, "driver.json 的 TFT 段未 enable → 唔開顯示");
        return ESP_ERR_NOT_FOUND;
    }
    if (hw->tft.bus < 0 || hw->tft.bus >= (int)hw->n_spi) {
        ESP_LOGE(TAG, "hardware.json TFT.bus=%d 無效（SPI 只有 %u 條）",
                 hw->tft.bus, (unsigned)hw->n_spi);
        return ESP_ERR_INVALID_STATE;
    }
    const nc_spi_cfg_t *sp = &hw->spi[hw->tft.bus];
    if (sp->sck < 0 || (sp->n_data == 0 && sp->mosi < 0)) {
        ESP_LOGE(TAG, "SPI[%d] 未填 sck／data", hw->tft.bus);
        return ESP_ERR_INVALID_STATE;
    }

    memset(out, 0, sizeof(*out));
    out->spi.host = sp->host;
    out->spi.sck = sp->sck;
    for (int i = 0; i < NC_SPI_LANES_MAX; i++) {
        out->spi.data[i] = -1;
    }
    uint8_t n = sp->n_data ? sp->n_data : 1;
    for (uint8_t i = 0; i < n && i < NC_SPI_LANES_MAX; i++) {
        out->spi.data[i] = sp->data[i];
    }
    out->spi.n_data = n;
    out->spi.miso = sp->miso;
    out->spi.quadwp = -1;
    out->spi.quadhd = -1;
    out->spi.clock_hz = sp->baud;
    out->spi.mode = (uint8_t)((sp->polarity << 1) | sp->phase);
    out->spi.max_transfer = 32768;
    out->cs = hw->tft.cs;
    out->dc = hw->tft.dc;
    out->rst = hw->tft.rst;
    out->bl = hw->tft.bl;
    out->width = dv->tft.width;
    out->height = dv->tft.height;
    out->rotation = dv->tft.rotation;
    out->color_order = dv->tft.color_order;
    out->invert = dv->tft.invert;
    out->init_variant = dv->tft.init_variant;
    out->madctl_override = 0;
    out->profile = dv->tft.profile;
    return ESP_OK;
}

static esp_err_t display_start(const nc_task_res_view_t *res, int nres)
{
    (void)res;
    (void)nres;

    nc_tft_drv_cfg_t tcfg;
    esp_err_t e = tft_cfg_from_config(&tcfg);
    if (e != ESP_OK) {
        return e;
    }
    e = nc_tft_drv_install(&tcfg);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "面板 install 失敗：%s", esp_err_to_name(e));
        return e;
    }
    e = nc_tft_init();
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "面板 init 失敗：%s", esp_err_to_name(e));
        nc_tft_drv_uninstall();
        return e;
    }

    // ── LVGL ──
    lv_init();
    lv_tick_set_cb(tick_ms);
    const uint16_t w = nc_tft_view_width();
    const uint16_t h = nc_tft_view_height();
    s_disp = lv_display_create(w, h);
    if (s_disp == NULL) {
        ESP_LOGE(TAG, "lv_display_create(%ux%u) 失敗", (unsigned)w, (unsigned)h);
        nc_tft_drv_uninstall();
        return ESP_ERR_NO_MEM;
    }
    lv_display_set_color_format(s_disp, LV_COLOR_FORMAT_RGB565);
    const size_t buf_bytes = (size_t)w * DISP_LINES * 2u;
    s_buf1 = heap_caps_malloc(buf_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    s_buf2 = heap_caps_malloc(buf_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (s_buf1 == NULL || s_buf2 == NULL) {
        ESP_LOGE(TAG, "LVGL draw buffer（2×%u B internal DMA）配置失敗", (unsigned)buf_bytes);
        heap_caps_free(s_buf1);
        heap_caps_free(s_buf2);
        s_buf1 = s_buf2 = NULL;
        nc_tft_drv_uninstall();
        return ESP_ERR_NO_MEM;
    }
    lv_display_set_buffers(s_disp, s_buf1, s_buf2, buf_bytes,
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(s_disp, flush_cb);
    // UI：設計層（ui_design/ JSON spec）優先；失敗就 fallback 內建 demo 頁（明示，唔靜默）。
    if (nc_ui_init() && nc_ui_load() > 0) {
        s_ui_spec = true;
        nc_ui_stat_t st;
        nc_ui_stat(&st);
        ESP_LOGI(TAG, "UI：JSON spec page=%s src=%s %d widgets／%d bindings／%d nav",
                 st.page_id, st.src, st.widgets, st.bindings, st.nav);
    } else {
        ESP_LOGE(TAG, "UI：JSON spec 載入失敗 → fallback demo 頁（ui_design/ 熱載入停用）");
        nc_ui_demo_build();
    }
    s_started = true;
    ESP_LOGI(TAG, "顯示就緒：%s %ux%u、LVGL partial %u 行、double buffer %u B",
             nc_tft_profile_name(), (unsigned)w, (unsigned)h,
             (unsigned)DISP_LINES, (unsigned)buf_bytes);
    return ESP_OK;
}

static void display_stop(void)
{
    s_started = false;
    if (s_disp != NULL) {
        lv_deinit();
        s_disp = NULL;
    }
    if (s_buf1 != NULL) {
        heap_caps_free(s_buf1);
        s_buf1 = NULL;
    }
    if (s_buf2 != NULL) {
        heap_caps_free(s_buf2);
        s_buf2 = NULL;
    }
    nc_tft_drv_uninstall();
}

static void display_loop(void *arg)
{
    (void)arg;
    uint32_t next = 0;
    while (!nc_task_exit_requested()) {
        if (!s_started) {
            vTaskDelay(pdMS_TO_TICKS(100));
            nc_task_beat();
            continue;
        }
        const uint32_t now = (uint32_t)esp_timer_get_time() / 1000u;
        lv_timer_handler();
        if (s_ui_spec) {
            nc_ui_tick(now);
        } else {
            nc_ui_demo_tick();
        }
        if (s_last_fps_us == 0) {
            s_last_fps_us = now;
        } else if (now - s_last_fps_us >= 1000u) {
            s_fps = (s_flush_calls * 1000u) / (now - s_last_fps_us);
            s_flush_calls = 0;
            s_last_fps_us = now;
        }
        if (next == 0) {
            next = now;
        }
        next += DISP_PERIOD_MS;
        if ((int32_t)(next - now) > 0) {
            vTaskDelay(pdMS_TO_TICKS(next - now));
        } else {
            next = now;
            vTaskDelay(1);
        }
        nc_task_beat();
    }
}

static const nc_task_loop_t s_loops[] = {
    {
        .name = "display",
        .fn = display_loop,
        .stack = 6144,
        .prio = 5,             // 唔搶解碼（8）／生產者（7）；反應夠快
        .core = NC_TASK_CORE_ANY,   // 由 tasks.json affinity 決定（同 pixel 一樣）
        .layer = 6,
        .period_ms = 0,        // loop 自己控節拍（LVGL 要穩定 5 ms）
    },
};

static const nc_task_claim_t s_claims[] = {
    { .id = "display:tft", .exclusive = true },
};

static const nc_task_t s_task = {
    .name = "display",
    .kind = NC_TASK_NORMAL,
    .level = 4,
    .order = 20,
    .claims = s_claims,
    .nclaims = (int)(sizeof(s_claims) / sizeof(s_claims[0])),
    .on_start = display_start,
    .on_stop = display_stop,
    .loops = s_loops,
    .nloops = 1,
};

NC_TASK_AUTO_REG(display, &s_task);

// ── 診斷（status 用；唔 export LVGL 物件）──
uint32_t nc_display_flush_fail(void)
{
    return s_flush_fail;
}

uint32_t nc_display_draws(void)
{
    return nc_tft_draws();
}

uint32_t nc_display_pixels(void)
{
    return nc_tft_pixels();
}

// status 區塊（main.c 以 weak symbol 呼叫；OFF 的建置冇呢個 component）。
// 回傳完整 `"display":{...}` 字串（每個 status_put_* 自己寫 key）。
size_t nc_display_status_json(char *buf, size_t cap)
{
    if (buf == NULL || cap == 0) {
        return 0;
    }
    if (!s_started) {
        const int n = snprintf(buf, cap, "\"display\":{\"en\":0}");
        return (n > 0 && (size_t)n < cap) ? (size_t)n : 0;
    }
    nc_ui_stat_t ust;
    nc_ui_stat(&ust);
    const int n = snprintf(
        buf, cap,
        "\"display\":{\"en\":1,\"profile\":\"%s\",\"w\":%u,\"h\":%u,"
        "\"rot\":%u,\"madctl\":%u,\"qspi\":%u,\"fps\":%u,"
        "\"draws\":%u,\"px\":%u,\"fail\":%u,\"flush_fail\":%u,"
        "\"ui\":{\"spec\":%d,\"src\":\"%s\",\"page\":\"%s\",\"widgets\":%d,"
        "\"bind\":%d,\"reloads\":%u,\"errors\":%u,\"events\":%u}}",
        nc_tft_profile_name(), (unsigned)nc_tft_view_width(),
        (unsigned)nc_tft_view_height(), (unsigned)nc_tft_rotation(),
        (unsigned)nc_tft_madctl(), nc_tft_qspi() ? 1u : 0u, (unsigned)s_fps,
        (unsigned)nc_tft_draws(), (unsigned)nc_tft_pixels(),
        (unsigned)nc_tft_fail(), (unsigned)s_flush_fail,
        s_ui_spec ? 1 : 0, s_ui_spec ? ust.src : "none",
        s_ui_spec ? ust.page_id : "-",
        ust.widgets, ust.bindings, (unsigned)ust.reloads, (unsigned)ust.errors,
        (unsigned)nc_ui_data_events());
    return (n > 0 && (size_t)n < cap) ? (size_t)n : 0;
}
