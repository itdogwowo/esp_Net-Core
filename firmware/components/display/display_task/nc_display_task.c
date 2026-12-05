// nc_display_task.c — 顯示任務：display_renderer（面板）＋ LVGL（UI 引擎）。
//
// 這一層係「顯示輸出」的 owner：
//   · on_start：由 config（hardware.tft＋devices.tft）組 renderer cfg → install／init 面板；
//               LVGL init；建 UI（M1 測試頁）。
//   · loop：lv_timer_handler＋UI tick（5 ms 節拍）。
//   · flush：LVGL dirty area → nc_renderer_draw_bitmap（色彩格式由 descriptor 決定，同步 DMA）。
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
#include "nc_render_i80.h"
#include "nc_render_spi.h"
#include "nc_renderer.h"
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
static void         *s_bus_ctx;
static uint8_t       s_bus_kind;   // NC_TFT_BUS_SPI／NC_TFT_BUS_I80

static uint32_t tick_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    const int32_t w = lv_area_get_width(area);
    const int32_t h = lv_area_get_height(area);
    if (w > 0 && h > 0) {
        s_flush_calls++;
        if (nc_renderer_draw_bitmap(area->x1, area->y1, (int)w, (int)h, px_map) != ESP_OK) {
            s_flush_fail++;
        }
    }
    lv_display_flush_ready(disp);
}

typedef struct {
    uint8_t             kind;    // NC_TFT_BUS_SPI／NC_TFT_BUS_I80
    nc_render_spi_cfg_t spi;
    nc_render_i80_cfg_t i80;
    nc_renderer_cfg_t   rc;
} panel_cfg_t;

static esp_err_t panel_cfg_from_config(panel_cfg_t *out)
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
    memset(out, 0, sizeof(*out));
    out->kind = hw->tft.bus_kind;

    if (out->kind == NC_TFT_BUS_I80) {
        if (hw->tft.bus < 0 || hw->tft.bus >= (int)hw->n_i80) {
            ESP_LOGE(TAG, "hardware.json TFT.bus=%d 無效（I80 只有 %u 條）",
                     hw->tft.bus, (unsigned)hw->n_i80);
            return ESP_ERR_INVALID_STATE;
        }
        const nc_i80_cfg_t *i80 = &hw->i80[hw->tft.bus];
        if (!i80->enable || i80->n_data < 8 || i80->wr < 0 || i80->dc < 0) {
            ESP_LOGE(TAG, "I80[%d] 未齊（enable／data>=8／wr／dc）", hw->tft.bus);
            return ESP_ERR_INVALID_STATE;
        }
        out->i80.data = i80->data;
        out->i80.bus_width = i80->bus_width;
        out->i80.wr = i80->wr;
        out->i80.dc = i80->dc;
        out->i80.cs = hw->tft.cs;
        out->i80.pclk_hz = i80->freq_hz ? i80->freq_hz : 20000000u;
        out->i80.slot_bytes = 0;   // backend 預設 4096
        out->i80.slots = 0;        // backend 預設 3
    } else {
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
        out->spi.bus.host = sp->host;
        out->spi.bus.sck = sp->sck;
        for (int i = 0; i < NC_SPI_LANES_MAX; i++) {
            out->spi.bus.data[i] = -1;
        }
        const uint8_t n = sp->n_data ? sp->n_data : 1;
        for (uint8_t i = 0; i < n && i < NC_SPI_LANES_MAX; i++) {
            out->spi.bus.data[i] = sp->data[i];
        }
        out->spi.bus.n_data = n;
        out->spi.bus.miso = sp->miso;
        out->spi.bus.quadwp = -1;
        out->spi.bus.quadhd = -1;
        out->spi.bus.clock_hz = sp->baud;
        out->spi.bus.mode = (uint8_t)((sp->polarity << 1) | sp->phase);
        out->spi.bus.max_transfer = 32768;
        out->spi.dev.cs = hw->tft.cs;
        out->spi.dev.dc = hw->tft.dc;
        out->spi.dev.clock_hz = out->spi.bus.clock_hz;
        out->spi.dev.mode = out->spi.bus.mode;
        out->spi.dev.queue_depth = 2;
    }

    out->rc.panel_id = dv->tft.profile;
    out->rc.pin_rst = hw->tft.rst;
    out->rc.pin_bl = hw->tft.bl;
    out->rc.rotation = (int8_t)dv->tft.rotation;
    out->rc.color_order = (int8_t)dv->tft.color_order;
    out->rc.invert = (int8_t)dv->tft.invert;
    out->rc.init_variant = (int8_t)dv->tft.init_variant;
    return ESP_OK;
}

static esp_err_t bus_install(const panel_cfg_t *cfg,
                             const nc_render_bus_ops_t **ops, void **ctx)
{
    if (cfg->kind == NC_TFT_BUS_I80) {
        return nc_render_bus_i80_install(&cfg->i80, ops, ctx);
    }
    return nc_render_bus_spi_install(&cfg->spi, ops, ctx);
}

static void bus_uninstall(uint8_t kind, void *ctx)
{
    if (ctx == NULL) {
        return;
    }
    if (kind == NC_TFT_BUS_I80) {
        nc_render_bus_i80_uninstall(ctx);
    } else {
        nc_render_bus_spi_uninstall(ctx);
    }
}

static esp_err_t display_start(const nc_task_res_view_t *res, int nres)
{
    (void)res;
    (void)nres;

    panel_cfg_t pcfg;
    esp_err_t e = panel_cfg_from_config(&pcfg);
    if (e != ESP_OK) {
        return e;
    }
    const nc_render_bus_ops_t *bus = NULL;
    void *bus_ctx = NULL;
    e = bus_install(&pcfg, &bus, &bus_ctx);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "%s backend install 失敗：%s",
                 pcfg.kind == NC_TFT_BUS_I80 ? "I80" : "SPI", esp_err_to_name(e));
        return e;
    }
    pcfg.rc.bus = bus;
    e = nc_renderer_install(&pcfg.rc);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "渲染器 install 失敗：%s", esp_err_to_name(e));
        bus_uninstall(pcfg.kind, bus_ctx);
        return e;
    }
    e = nc_renderer_init();
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "面板 init 失敗：%s（%s）", esp_err_to_name(e),
                 nc_renderer_last_err());
        nc_renderer_uninstall();
        bus_uninstall(pcfg.kind, bus_ctx);
        return e;
    }
    s_bus_ctx = bus_ctx;
    s_bus_kind = pcfg.kind;

    // ── LVGL ──
    lv_init();
    lv_tick_set_cb(tick_ms);
    const uint16_t w = nc_renderer_view_width();
    const uint16_t h = nc_renderer_view_height();
    s_disp = lv_display_create(w, h);
    if (s_disp == NULL) {
        ESP_LOGE(TAG, "lv_display_create(%ux%u) 失敗", (unsigned)w, (unsigned)h);
        nc_renderer_uninstall();
        bus_uninstall(s_bus_kind, s_bus_ctx);
        s_bus_ctx = NULL;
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
        nc_renderer_uninstall();
        bus_uninstall(s_bus_kind, s_bus_ctx);
        s_bus_ctx = NULL;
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
    ESP_LOGI(TAG, "顯示就緒：panel %s（%s）%ux%u、LVGL partial %u 行、double buffer %u B",
             nc_renderer_panel_id(), nc_renderer_panel_src(), (unsigned)w, (unsigned)h,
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
    nc_renderer_uninstall();
    bus_uninstall(s_bus_kind, s_bus_ctx);
    s_bus_ctx = NULL;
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
    return nc_renderer_draws();
}

uint32_t nc_display_pixels(void)
{
    return nc_renderer_pixels();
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
        "\"display\":{\"en\":1,\"panel\":\"%s\",\"src\":\"%s\",\"w\":%u,\"h\":%u,"
        "\"rot\":%u,\"madctl\":%u,\"fmt\":%u,\"qspi\":%u,\"fps\":%u,"
        "\"draws\":%u,\"px\":%u,\"fail\":%u,\"flush_fail\":%u,"
        "\"ui\":{\"spec\":%d,\"src\":\"%s\",\"page\":\"%s\",\"widgets\":%d,"
        "\"bind\":%d,\"reloads\":%u,\"errors\":%u,\"events\":%u}}",
        nc_renderer_panel_id(), nc_renderer_panel_src(),
        (unsigned)nc_renderer_view_width(),
        (unsigned)nc_renderer_view_height(), (unsigned)nc_renderer_rotation(),
        (unsigned)nc_renderer_madctl(), (unsigned)nc_renderer_color_format(),
        nc_renderer_qspi() ? 1u : 0u, (unsigned)s_fps,
        (unsigned)nc_renderer_draws(), (unsigned)nc_renderer_pixels(),
        (unsigned)nc_renderer_fail(), (unsigned)s_flush_fail,
        s_ui_spec ? 1 : 0, s_ui_spec ? ust.src : "none",
        s_ui_spec ? ust.page_id : "-",
        ust.widgets, ust.bindings, (unsigned)ust.reloads, (unsigned)ust.errors,
        (unsigned)nc_ui_data_events());
    return (n > 0 && (size_t)n < cap) ? (size_t)n : 0;
}
