// nc_lvgl_task.c — LVGL 任務：display_renderer（面板）＋ LVGL（UI 引擎）。
//
// 這一層係「顯示輸出」的 owner：
//   · on_start：由 config（hardware.tft＋devices.tft）組 renderer cfg → install／init 面板；
//               LVGL init；建 UI（M1 測試頁）。
//   · loop：lv_timer_handler＋UI tick（5 ms 節拍）。
//   · flush：LVGL dirty area → **copy 入 tile 環**（唔直接出 panel）。
//   · 兩個 loop：`display`（LVGL／UI 生產者）＋ `display_out`（環消費者：stage→renderer）。
//
// 緩衝層（同 LED 的 nc_pixel_q／效果器同一精神）：
//   tile ring（nc_disp_q）→ stage 鏈（fmt／brightness…）→ nc_renderer_submit(buffer)。
//   LVGL 只負責畫入 draw buffer；renderer 只認 buffer＋rect＋format。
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
#include "nc_display_out.h"
#include "nc_display_settings.h"
#include "nc_enc_drv.h"
#include "nc_disp_stage.h"
#include "nc_lvgl_tune.h"
#include "nc_render_i80.h"
#include "nc_render_spi.h"
#include "nc_renderer.h"
#include "nc_ui_demo.h"
#include "nc_ui_data.h"
#include "nc_state.h"
#include "nc_ui_spec.h"

// pixel 管線（paint）的弱符號：產品（冇 pixel）唔存在 → NULL，mode 時間顯示 0。
// 步數／時間語義見 nc_px_paint_api.h：實際時間 = 步數 × frame_interval_ms。
__attribute__((weak)) uint32_t nc_px_paint_steps_played(void);
__attribute__((weak)) uint32_t nc_px_paint_steps_total(void);
__attribute__((weak)) uint16_t nc_px_paint_interval_ms(void);
__attribute__((weak)) uint8_t  nc_px_paint_on_end(void);
__attribute__((weak)) uint8_t  nc_px_paint_play_state(void);

static const char *TAG = "display";

#define DISP_LINES_DEFAULT 20u      // partial buffer 行數（320×20×2 = 12.8 KB；config 可 8..24）
#define DISP_LINES_MIN 8u
#define DISP_LINES_MAX 24u
#define DISP_PIPE_SLOTS 3           // tile 環格數
#define DISP_PIPE_TIMEOUT_MS 200u   // 生產者等空格的 deadline（ms）
#define DISP_PAGE_TIMEOUT_MS 200u   // display 交整頁等 lcd_out 回執的 deadline（ms）
#define DISP_PERIOD_MS  5           // LVGL timer handler 節拍

static lv_display_t *s_disp;
// 2026-12-09：PARTIAL 繪 + 整頁傳輸。
//   s_page_frame = 持久整頁（PSRAM）；LVGL 用 PARTIAL 只畫髒區到 s_scratch，
//   flush_cb 逐條 blit 入 frame；每次 handler 完結只**整頁**送出（SPI 側簡單不變）。
static uint8_t      *s_page_frame;   // LVGL 持久整頁（raw LE，stage 唔准掂）
static uint8_t      *s_page_tx;      // 送出副本（保留舊名，= s_out）
static uint8_t      *s_out;          // 已 stage 的持久整頁（靜態區域直接重用）
static int32_t       s_dirty_x1, s_dirty_y1, s_dirty_x2, s_dirty_y2;  // dirty 矩形（screen）
static uint16_t      s_page_x, s_page_y;   // 今次送出的矩形左上角
static bool          s_force_full_band;
static portMUX_TYPE  s_band_mux = portMUX_INITIALIZER_UNLOCKED;
static uint8_t      *s_scratch;
static uint32_t      s_scratch_bytes;
static volatile bool s_page_dirty;
static uint32_t      s_flush_fail;
static uint32_t      s_flush_calls;
static uint32_t      s_fps;
// 真實量測（唔再靠推算）：LVGL handler 每次時間、flush 等回執時間。
static uint32_t      s_lv_us_last;      // 上一次 lv_timer_handler() 用幾多 µs
static uint64_t      s_lv_us_sum;
static uint32_t      s_lv_us_n;
static uint32_t      s_lv_start_us;     // 今次 lv_timer_handler 開始時間
static uint32_t      s_draw_us_last;    // 由 handler 開始到 flush_cb 被叫（= 真繪製時間）
static uint32_t      s_it_us_last;      // display loop 一次迭代總時間（µs）
static uint64_t      s_it_us_sum; static uint32_t s_it_n;
static uint32_t      s_adj_us_last;     // 旋鈕處理（含 nc_ui_adjust）時間
static uint64_t      s_adj_us_sum; static uint32_t s_adj_n;
static uint32_t      s_tick_us_last;    // nc_ui_tick 時間
static uint64_t      s_tick_us_sum; static uint32_t s_tick_n;
static uint32_t      s_wait_us_last;    // 上一次 flush_cb 等 lcd_out 回執幾多 µs
static uint64_t      s_wait_us_sum;
static uint32_t      s_wait_us_n;
static bool          s_started;
static bool          s_ui_spec;
static void         *s_bus_ctx;
static uint8_t       s_bus_kind;   // NC_TFT_BUS_SPI／NC_TFT_BUS_I80

// 全頁緩衝（2026-12-08 用家定案「一頁一頁更新」）：
//   LVGL 用 LV_DISPLAY_RENDER_MODE_FULL 直接畫入 s_page_buf[0/1]（每頁 w×h×2 B，PSRAM）。
//   flush_cb 把整頁交出去、等輸出 loop 回執（有緩衝才更新）；輸出 loop 跑 stage 鏈
//   → nc_renderer_submit()。tile 環（nc_disp_q）退役，唔再逐小塊更新。
static uint8_t      *s_page_buf[2];
static SemaphoreHandle_t s_page_done;      // 輸出完成回執（flush 等它）
static TaskHandle_t  s_out_task;
// 交給 render 的「工作描述」：區域＋完整長度＋序號，全部喺 notify 之前填好。
//   ready=false → 生產者擁有（可以改）；true → render 擁有（可以讀／送）。
//   回執（s_page_done）代表 render 已經送完，生產者可以重用緩衝。
typedef struct {
    uint8_t  *px;        // pack 好的連續緩衝（rect 左上角開始）
    uint16_t  x, y;      // panel 座標
    uint16_t  w, h;      // 更新區域
    uint32_t  bytes;     // 必須等於 w*h*2（完整性檢查用）
    uint8_t   fmt;       // stage 之後的輸出格式
    uint32_t  seq;       // 單調序號（log／驗證配對）
    volatile bool ready;
} nc_disp_job_t;
static nc_disp_job_t s_job;
static uint32_t      s_job_seq;
static uint32_t      s_page_w, s_page_h;   // 全頁尺寸（status 用）
static volatile uint32_t s_page_puts;      // flush 交頁次數
static volatile uint32_t s_page_cons;      // 實際送出頁數
static volatile uint32_t s_page_drops;     // 等唔到回執（timeout）
static volatile uint32_t s_page_stage_us;
static volatile uint32_t s_page_out_us;
static uint32_t      s_out_frames;    // 這一秒輸出頁數（計 fps）
static uint32_t      s_fps_mark_ms;
#define DISP_STAGES_MAX (NC_CFG_DISP_STAGES_MAX + 1)   // + overlay/OSD
static nc_disp_stage_t  s_stage_pool[DISP_STAGES_MAX];
static nc_disp_stage_t *s_stages[DISP_STAGES_MAX];
static nc_disp_stage_t  s_stage_osd;
static uint8_t          s_n_stages;
static char             s_stage_desc[96];   // "fmt,brightness,..."（status／log）
static bool             s_enc_on;          // 旋鈕 driver 起咗

static volatile int s_bright_pending = -1;   // >=0：等 render_task 套用
static bool        s_bright_nvs_ready;
static uint8_t     s_bright_saved = 100;
static nc_state_t *s_bright_nvs;

static bool        s_osd_nvs_ready;
static uint8_t     s_osd_saved;         // NVS 偏好（0/1）
static nc_state_t *s_osd_nvs;

esp_err_t nc_display_settings_init(uint8_t default_percent)
{
    if (default_percent > 100u) {
        default_percent = 100u;
    }
    s_bright_saved = default_percent;
    s_bright_nvs = nc_state_add(&(nc_state_desc_t){
        .name = "disp.bright",
        .persist = NC_ST_PERSIST_NVS,
        .writer = NC_ST_BY_USER,
        .value = &s_bright_saved,
        .size = sizeof(s_bright_saved),
        .nvs_ns = "display",
        .nvs_key = "bright",
    });
    if (s_bright_nvs != NULL) {
        const esp_err_t le = nc_state_load_one(s_bright_nvs);
        if (le != ESP_OK) {
            ESP_LOGW(TAG, "亮度持久值讀取失敗（%s）→ 用 config 預設 %u%%",
                     esp_err_to_name(le), (unsigned)default_percent);
        }
        s_bright_nvs_ready = true;
    } else {
        ESP_LOGE(TAG, "亮度持久化登記失敗 → 只用 RAM（reboot 會回 config 預設）");
    }
    s_osd_saved = 0;
    s_osd_nvs = nc_state_add(&(nc_state_desc_t){
        .name = "disp.osd",
        .persist = NC_ST_PERSIST_NVS,
        .writer = NC_ST_BY_USER,
        .value = &s_osd_saved,
        .size = sizeof(s_osd_saved),
        .nvs_ns = "display",
        .nvs_key = "osd",
    });
    if (s_osd_nvs != NULL) {
        (void)nc_state_load_one(s_osd_nvs);
        s_osd_nvs_ready = true;
    }
    const esp_err_t e = nc_renderer_set_brightness(s_bright_saved);
    ESP_LOGI(TAG, "背光亮度：%u%%（%s、%s）", (unsigned)s_bright_saved,
             s_bright_nvs_ready ? "NVS" : "RAM",
             nc_renderer_pwm_backlight() ? "PWM" : "GPIO 兩級");
    ESP_LOGI(TAG, "OSD 偏好：%s（%s）", s_osd_saved ? "on" : "off",
             s_osd_nvs_ready ? "NVS" : "RAM");
    return e;
}

esp_err_t nc_display_brightness_apply(uint8_t percent, bool persist)
{
    if (percent > 100u) {
        percent = 100u;
    }
    s_force_full_band = true;
    s_bright_pending = (int)percent;     // 硬件由 render_task 套用
    if (s_bright_nvs_ready) {
        s_bright_saved = percent;
        (void)nc_state_set(s_bright_nvs, &s_bright_saved, NC_ST_BY_USER);
        if (persist) {
            const esp_err_t ce = nc_state_commit();
            if (ce != ESP_OK) {
                ESP_LOGE(TAG, "亮度寫 NVS 失敗：%s", esp_err_to_name(ce));
                return ce;
            }
        }
    }
    return ESP_OK;
}

uint8_t nc_display_brightness_get(void)
{
    return s_bright_saved;              // 快取；實際 PWM 由 render_task 更新
}

static uint32_t tick_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

// LVGL partial mode：draw buf 已按 area 重排（stride = area 寬），所以可以線性 copy。
// PARTIAL 模式：LVGL 只畫 invalidated 區域到 s_scratch，flush 逐段 blit 入
// 持久整頁 frame；真正送頁由 display loop 喺 handler 完之後做（整頁 SPI）。
static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
#if NC_LVGL_FULL_MODE
    // FULL：LVGL 已經畫好整頁（px_map = 整頁 buffer）→ 直接交 job；
    // stage／送出由 render_task 做（每幀整頁覆寫，所以原地 stage 安全）。
    if (s_page_frame == NULL) {
        lv_display_flush_ready(disp);
        return;
    }
    s_flush_calls++;
    if (s_out_task != NULL) {
        s_job.px = px_map;
        s_job.x = 0;
        s_job.y = 0;
        s_job.w = nc_renderer_view_width();
        s_job.h = nc_renderer_view_height();
        s_job.bytes = (uint32_t)s_job.w * (uint32_t)s_job.h * 2u;
        s_job.fmt = NC_DISP_FMT_RGB565_LE;
        s_job.seq = ++s_job_seq;
        s_job.ready = true;
        s_page_puts++;
        xTaskNotifyGive(s_out_task);
        (void)xSemaphoreTake(s_page_done, pdMS_TO_TICKS(DISP_PAGE_TIMEOUT_MS));
    }
    lv_display_flush_ready(disp);
    return;
#else
    const int32_t w = lv_area_get_width(area);
    const int32_t h = lv_area_get_height(area);
    if (w <= 0 || h <= 0 || s_page_frame == NULL) {
        lv_display_flush_ready(disp);
        return;
    }
    s_flush_calls++;
    const int32_t fw = (int32_t)nc_renderer_view_width();
    // blit：scratch（stride = w*2）→ frame（stride = fw*2）
    for (int32_t row = 0; row < h; row++) {
        const int32_t y = area->y1 + row;
        if (y < 0 || y >= (int32_t)nc_renderer_view_height()) {
            continue;
        }
        uint8_t *dst = s_page_frame + ((size_t)y * (size_t)fw + (size_t)area->x1) * 2u;
        const uint8_t *src = px_map + (size_t)row * (size_t)w * 2u;
        memcpy(dst, src, (size_t)w * 2u);
    }
    portENTER_CRITICAL(&s_band_mux);
    if (area->x1 < s_dirty_x1) s_dirty_x1 = area->x1;
    if (area->y1 < s_dirty_y1) s_dirty_y1 = area->y1;
    if (area->x2 > s_dirty_x2) s_dirty_x2 = area->x2;
    if (area->y2 > s_dirty_y2) s_dirty_y2 = area->y2;
    s_page_dirty = true;
    portEXIT_CRITICAL(&s_band_mux);
    lv_display_flush_ready(disp);       // 唔喺度等：送頁喺 loop 尾統一一次
#endif  // NC_LVGL_FULL_MODE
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

static const char *stage_kind_name(uint8_t kind)
{
    switch (kind) {
    case NC_DISP_STAGE_FMT: return "fmt";
    case NC_DISP_STAGE_BRIGHTNESS: return "brightness";
    case NC_DISP_STAGE_GAMMA: return "gamma";
    case NC_DISP_STAGE_CONTRAST: return "contrast";
    case NC_DISP_STAGE_GAIN: return "gain";
    case NC_DISP_STAGE_POSTERIZE: return "posterize";
    case NC_DISP_STAGE_INVERT: return "invert";
    case NC_DISP_STAGE_FILL: return "fill";
    case NC_DISP_STAGE_BORDER: return "border";
    case NC_DISP_STAGE_CHECKSUM: return "checksum";
    default: return "?";
    }
}

static void stage_desc_add(uint8_t kind)
{
    size_t used = strlen(s_stage_desc);
    if (used > 0 && used + 1 < sizeof(s_stage_desc)) {
        s_stage_desc[used++] = ',';
        s_stage_desc[used] = '\0';
    }
    const char *nm = stage_kind_name(kind);
    const size_t room = sizeof(s_stage_desc) - used - 1;
    if (room > 0) {
        strncat(s_stage_desc, nm, room);
    }
}

// 由 driver.json:TFT.pipeline 建 stage 鏈；缺段＝預設 fmt＋brightness(100%)。
// fmt 的 target 由 panel descriptor 決定（唔准 config 寫錯格式）；border 用 view 尺寸。
// ── OSD（設計資料 ui_design/osd.json）：top layer 文字＋pipeline overlay bars ──
static uint8_t  *s_osd_buf[2];
static int       s_osd_active;
static bool      s_osd_on;
static uint32_t  s_osd_updates;
static uint16_t  s_osd_w;
static uint16_t  s_osd_h;
static int16_t   s_osd_x;
static int16_t   s_osd_y;
static uint16_t  s_osd_bg;
static uint16_t  s_osd_fg;
static uint16_t  s_osd_bar_col[3];
static uint8_t   s_osd_nbars;
static uint32_t  s_osd_gen_applied;
static uint16_t  s_view_w;
static uint16_t  s_view_h;
static uint32_t  s_osd_last_ms;
static int       s_osd_soak_left;
static uint32_t  s_osd_soak_done;
static lv_obj_t *s_osd_tl;          // top layer 狀態列（文字）
static lv_obj_t *s_osd_tl_lbl;

static lv_color_t osd_lv_color(uint16_t c565)
{
    const uint32_t r = (c565 >> 11) & 0x1Fu;
    const uint32_t g = (c565 >> 5) & 0x3Fu;
    const uint32_t b = c565 & 0x1Fu;
    return lv_color_make((uint8_t)(r * 255u / 31u), (uint8_t)(g * 255u / 63u),
                         (uint8_t)(b * 255u / 31u));
}

static void osd_px(uint8_t *buf, int x, int y, uint16_t color, int w, int h)
{
    if (x < 0 || y < 0 || x >= w || y >= h) {
        return;
    }
    buf[(y * w + x) * 2] = (uint8_t)(color & 0xFFu);
    buf[(y * w + x) * 2 + 1] = (uint8_t)(color >> 8);
}

// 將 osd.json 的幾何／顏色套落 runtime（gen 變咗或 size 變咗才做）。
static void osd_apply_cfg(void)
{
    const nc_ui_osd_cfg_t *c = nc_ui_osd_cfg();
    const uint32_t gen = nc_ui_osd_gen();
    const bool size_changed = (s_osd_w != c->w || s_osd_h != c->h);
    if (gen == s_osd_gen_applied && !size_changed) {
        return;
    }
    s_osd_gen_applied = gen;
    s_osd_w = c->w;
    s_osd_h = c->h;
    s_osd_x = c->x;
    s_osd_y = c->align ? (int16_t)((int)s_view_h - (int)c->h - (int)c->y) : c->y;
    s_osd_bg = c->bg565;
    s_osd_fg = c->fg565;
    s_osd_nbars = c->bars ? c->n_bars : 0;
    for (int i = 0; i < 3; i++) {
        s_osd_bar_col[i] = (i < (int)c->n_bars) ? c->bar565[i] : c->bar565[0];
    }
    if (size_changed) {
        if (s_osd_buf[0] != NULL) {
            heap_caps_free(s_osd_buf[0]);
            heap_caps_free(s_osd_buf[1]);
            s_osd_buf[0] = s_osd_buf[1] = NULL;
        }
        if (s_osd_tl != NULL) {
            lv_obj_delete(s_osd_tl);
            s_osd_tl = NULL;
            s_osd_tl_lbl = NULL;
        }
        s_osd_active = 0;
    }
    ESP_LOGI(TAG, "OSD 套用配置 gen=%u：%ux%u @(%d,%d)、bars=%u",
             (unsigned)gen, (unsigned)s_osd_w, (unsigned)s_osd_h, (int)s_osd_x,
             (int)s_osd_y, (unsigned)s_osd_nbars);
}

static bool osd_ensure_buffers(void)
{
    if (s_osd_buf[0] != NULL || s_osd_w == 0 || s_osd_h == 0) {
        return s_osd_buf[0] != NULL;
    }
    const size_t bytes = (size_t)s_osd_w * s_osd_h * 2u;
    s_osd_buf[0] = heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL);
    s_osd_buf[1] = heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL);
    if (s_osd_buf[0] == NULL || s_osd_buf[1] == NULL) {
        heap_caps_free(s_osd_buf[0]);
        heap_caps_free(s_osd_buf[1]);
        s_osd_buf[0] = s_osd_buf[1] = NULL;
        ESP_LOGE(TAG, "OSD buffer（2×%u B internal）配置失敗", (unsigned)bytes);
        return false;
    }
    return true;
}

static int osd_field_pct(const char *field, int idx)
{
    (void)idx;
    if (strcmp(field, "bright") == 0) {
        return (int)nc_renderer_brightness();
    }
    if (strcmp(field, "fps") == 0) {
        int p = (int)(s_fps * 100u / 30u);
        return (p > 100) ? 100 : p;
    }
    const uint32_t heap_kb = heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024u;
    int p = (int)(heap_kb * 100u / 120u);
    return (p > 100) ? 100 : p;
}

static void osd_text_update(void)
{
    if (s_osd_tl == NULL || s_osd_tl_lbl == NULL) {
        return;
    }
    const nc_ui_osd_cfg_t *c = nc_ui_osd_cfg();
    const uint32_t heap_kb = heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024u;
    char text[128];
    int off = 0;
    if (c->prefix[0] != '\0') {
        off += snprintf(text + off, sizeof(text) - (size_t)off, "%s ", c->prefix);
    }
    for (int i = 0; i < (int)c->n_fields && off < (int)sizeof(text) - 1; i++) {
        const char *f = c->fields[i];
        if (strcmp(f, "heap") == 0) {
            off += snprintf(text + off, sizeof(text) - (size_t)off, "heap %uK", (unsigned)heap_kb);
        } else if (strcmp(f, "bright") == 0) {
            off += snprintf(text + off, sizeof(text) - (size_t)off, "bright %u%%",
                            (unsigned)nc_renderer_brightness());
        } else {
            off += snprintf(text + off, sizeof(text) - (size_t)off, "fps %u", (unsigned)s_fps);
        }
        if (i + 1 < (int)c->n_fields && off < (int)sizeof(text) - 1) {
            text[off++] = ' ';
            text[off] = '\0';
        }
    }
    lv_label_set_text(s_osd_tl_lbl, text);
}

static void osd_text_show(bool on)
{
    if (!on) {
        if (s_osd_tl != NULL) {
            lv_obj_set_hidden(s_osd_tl, true);
        }
        return;
    }
    osd_apply_cfg();
    if (s_osd_tl == NULL) {
        s_osd_tl = lv_obj_create(lv_layer_top());
        if (s_osd_tl == NULL) {
            ESP_LOGE(TAG, "OSD 文字 layer 建立失敗");
            return;
        }
        lv_obj_set_pos(s_osd_tl, s_osd_x, s_osd_y);
        lv_obj_set_size(s_osd_tl, s_osd_w, s_osd_h);
        lv_obj_set_style_bg_color(s_osd_tl, osd_lv_color(s_osd_bg), 0);
        lv_obj_set_style_bg_opa(s_osd_tl, 220, 0);
        lv_obj_set_style_border_width(s_osd_tl, 0, 0);
        lv_obj_set_style_radius(s_osd_tl, 0, 0);
        lv_obj_set_style_pad_all(s_osd_tl, 0, 0);
        lv_obj_set_scrollable(s_osd_tl, false);
        s_osd_tl_lbl = lv_label_create(s_osd_tl);
        if (s_osd_tl_lbl != NULL) {
            const lv_font_t *f = nc_ui_font_zh();
            lv_obj_set_style_text_font(s_osd_tl_lbl, f, 0);
            lv_obj_set_style_text_color(s_osd_tl_lbl, osd_lv_color(s_osd_fg), 0);
            const int ly = (f != NULL) ? ((int)s_osd_h - f->line_height) / 2 : 0;
            lv_obj_set_pos(s_osd_tl_lbl, 6, (ly > 0) ? ly : 0);
        }
    } else {
        lv_obj_set_pos(s_osd_tl, s_osd_x, s_osd_y);
        lv_obj_set_size(s_osd_tl, s_osd_w, s_osd_h);
        lv_obj_set_style_bg_color(s_osd_tl, osd_lv_color(s_osd_bg), 0);
        if (s_osd_tl_lbl != NULL) {
            lv_obj_set_style_text_color(s_osd_tl_lbl, osd_lv_color(s_osd_fg), 0);
        }
        lv_obj_set_hidden(s_osd_tl, false);
    }
    osd_text_update();
}

static void osd_redraw(void)
{
    if (!s_osd_on) {
        return;
    }
    osd_apply_cfg();
    if (s_osd_nbars > 0 && osd_ensure_buffers()) {
        const int w = (int)s_osd_w;
        const int h = (int)s_osd_h;
        uint8_t *buf = s_osd_buf[1 - s_osd_active];
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                osd_px(buf, x, y, s_osd_bg, w, h);
            }
        }
        const int slot = (h / s_osd_nbars > 0) ? (h / s_osd_nbars) : h;
        const int bh = (slot > 3) ? slot - 1 : 2;
        for (int i = 0; i < (int)s_osd_nbars; i++) {
            const int pct = osd_field_pct(nc_ui_osd_cfg()->fields[i % (int)nc_ui_osd_cfg()->n_fields], i);
            const int len = (w - 8) * pct / 100;
            const int by = i * slot;
            for (int yy = 0; yy < bh; yy++) {
                for (int x = 4; x < 4 + len; x++) {
                    osd_px(buf, x, by + yy, s_osd_bar_col[i], w, h);
                }
            }
        }
        s_osd_active = 1 - s_osd_active;
        s_osd_updates++;
        nc_disp_stage_overlay(&s_stage_osd, s_osd_buf[s_osd_active], (uint16_t)w, (uint16_t)h,
                              s_osd_x, s_osd_y, NC_DISP_FMT_RGB565_LE, 200);
    } else {
        nc_disp_stage_overlay(&s_stage_osd, NULL, 0, 0, 0, 0, NC_DISP_FMT_RGB565_LE, 0);
    }
    osd_text_update();
}

static bool osd_set(bool on, bool persist)
{
    s_force_full_band = true;           // OSD 有變：整頁重 stage（overlay 幾何基於全頁）
    if (on == s_osd_on) {
        return on;
    }
    if (on) {
        osd_apply_cfg();
        s_osd_on = true;
        osd_text_show(true);
        osd_redraw();
        if (s_disp != NULL) {
            lv_obj_invalidate(lv_screen_active());
        }
        if (persist && s_osd_nvs_ready) {
            s_osd_saved = 1;
            (void)nc_state_set(s_osd_nvs, &s_osd_saved, NC_ST_BY_USER);
            (void)nc_state_commit();
        }
        ESP_LOGI(TAG, "OSD：ON（%u×%u @(%d,%d)、fields %u、bars %u%s）",
                 (unsigned)s_osd_w, (unsigned)s_osd_h, (int)s_osd_x, (int)s_osd_y,
                 (unsigned)nc_ui_osd_cfg()->n_fields, (unsigned)s_osd_nbars,
                 persist ? "" : "、volatile");
    } else {
        s_osd_on = false;
        nc_disp_stage_overlay(&s_stage_osd, NULL, 0, 0, 0, 0, NC_DISP_FMT_RGB565_LE, 0);
        osd_text_show(false);
        // OFF = 釋放 buffer＋top layer（default off 就唔食 23 KB heap；再開會重新配置）
        if (s_osd_tl != NULL) {
            lv_obj_delete(s_osd_tl);
            s_osd_tl = NULL;
            s_osd_tl_lbl = NULL;
        }
        if (s_osd_buf[0] != NULL) {
            heap_caps_free(s_osd_buf[0]);
            heap_caps_free(s_osd_buf[1]);
            s_osd_buf[0] = s_osd_buf[1] = NULL;
        }
        s_osd_active = 0;
        if (s_disp != NULL) {
            lv_obj_invalidate(lv_screen_active());
        }
        if (persist && s_osd_nvs_ready) {
            s_osd_saved = 0;
            (void)nc_state_set(s_osd_nvs, &s_osd_saved, NC_ST_BY_USER);
            (void)nc_state_commit();
        }
        ESP_LOGI(TAG, "OSD：OFF%s", persist ? "" : "（volatile）");
    }
    return s_osd_on;
}

bool nc_display_osd_toggle(void)
{
    return osd_set(!s_osd_on, true);
}

bool nc_display_osd_toggle_volatile(void)
{
    return osd_set(!s_osd_on, false);
}

void nc_display_osd_soak_start(int times)
{
    if (times <= 0) {
        return;
    }
    s_osd_soak_left = times;
    ESP_LOGI(TAG, "OSD soak 開始：%d 次開關（非阻塞、唔寫 NVS）", times);
}

uint32_t nc_display_osd_soak_done(void)
{
    return s_osd_soak_done;
}

uint32_t nc_display_osd_soak_left(void)
{
    return (s_osd_soak_left > 0) ? (uint32_t)s_osd_soak_left : 0u;
}

bool nc_display_osd_enabled(void)
{
    return s_osd_on;
}

uint32_t nc_display_osd_updates(void)
{
    return s_osd_updates;
}

uint32_t nc_display_osd_generation(void)
{
    return s_osd_gen_applied;
}

static void build_stage_chain(const nc_devices_cfg_t *dv, uint16_t sw, uint16_t sh)
{
    s_n_stages = 0;
    s_stage_desc[0] = '\0';
    s_view_w = sw;
    s_view_h = sh;
    const nc_disp_fmt_t panel_fmt = (nc_disp_fmt_t)nc_renderer_color_format();

    const bool have_cfg = (dv != NULL && dv->tft.pipeline.present &&
                           dv->tft.pipeline.n_stages > 0);
    if (!have_cfg) {
        if (dv != NULL && dv->tft.pipeline.present) {
            ESP_LOGW(TAG, "TFT.pipeline 冇有效 stage → 用預設 fmt＋brightness(100%%)");
        }
        nc_disp_stage_fmt(&s_stage_pool[0], panel_fmt);
        s_stages[0] = &s_stage_pool[0];
        nc_disp_stage_brightness(&s_stage_pool[1], 100);
        s_stages[1] = &s_stage_pool[1];
        s_n_stages = 2;
        snprintf(s_stage_desc, sizeof(s_stage_desc), "fmt,brightness");
        nc_disp_stage_overlay(&s_stage_osd, NULL, 0, 0, 0, 0, NC_DISP_FMT_RGB565_LE, 0);
        s_stages[s_n_stages++] = &s_stage_osd;
        snprintf(s_stage_desc + strlen(s_stage_desc),
                 sizeof(s_stage_desc) - strlen(s_stage_desc), ",overlay");
        return;
    }

    const uint8_t want = dv->tft.pipeline.n_stages;
    for (uint8_t i = 0; i < want && s_n_stages < NC_CFG_DISP_STAGES_MAX; i++) {
        const nc_cfg_disp_stage_t *c = &dv->tft.pipeline.stages[i];
        nc_disp_stage_t *st = &s_stage_pool[s_n_stages];
        switch (c->kind) {
        case NC_DISP_STAGE_FMT:
            nc_disp_stage_fmt(st, panel_fmt);
            break;
        case NC_DISP_STAGE_BRIGHTNESS:
            nc_disp_stage_brightness(st, c->a);
            break;
        case NC_DISP_STAGE_GAMMA:
            nc_disp_stage_gamma(st, c->a, c->b);
            break;
        case NC_DISP_STAGE_CONTRAST:
            nc_disp_stage_contrast(st, c->a);
            break;
        case NC_DISP_STAGE_GAIN:
            nc_disp_stage_gain(st, c->a, c->b, c->c);
            break;
        case NC_DISP_STAGE_POSTERIZE:
            nc_disp_stage_posterize(st, c->a);
            break;
        case NC_DISP_STAGE_INVERT:
            nc_disp_stage_invert(st);
            break;
        case NC_DISP_STAGE_FILL:
            nc_disp_stage_fill(st, c->color);
            break;
        case NC_DISP_STAGE_BORDER:
            nc_disp_stage_border(st, c->color, c->a, sw, sh);
            break;
        case NC_DISP_STAGE_CHECKSUM:
            nc_disp_stage_checksum(st);
            break;
        default:
            continue;
        }
        stage_desc_add(c->kind);
        s_stages[s_n_stages] = st;
        s_n_stages++;
    }
    if (s_n_stages == 0) {
        ESP_LOGE(TAG, "TFT.pipeline stage 全部無效 → 用預設");
        nc_disp_stage_fmt(&s_stage_pool[0], panel_fmt);
        s_stages[0] = &s_stage_pool[0];
        nc_disp_stage_brightness(&s_stage_pool[1], 100);
        s_stages[1] = &s_stage_pool[1];
        s_n_stages = 2;
        snprintf(s_stage_desc, sizeof(s_stage_desc), "fmt,brightness");
    }
    // overlay 永遠喺鏈尾（alpha 0 = no-op）；OSD toggle 只改 stage params。
    nc_disp_stage_overlay(&s_stage_osd, NULL, 0, 0, 0, 0, NC_DISP_FMT_RGB565_LE, 0);
    s_stages[s_n_stages++] = &s_stage_osd;
    snprintf(s_stage_desc + strlen(s_stage_desc),
             sizeof(s_stage_desc) - strlen(s_stage_desc), ",overlay");
}

// ── 面板／匯流排／renderer 開機（P2c：由 render 任務發起；冪等）──────
// 用家定案：大部份硬件歸 render。boot 入口由 render 的 lcd_out loop 叫一次；
// display 自己嘅 display_start 亦會叫（邊個先都只會做一次）。
static bool s_panel_booted;

esp_err_t nc_display_panel_boot(void)
{
    if (s_panel_booted) {
        return ESP_OK;
    }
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
    // 背光亮度：config 預設 → NVS 持久值（有就覆蓋）；要喺 init 前套。
    {
        const nc_devices_cfg_t *dev = nc_cfg_devices();
        const uint8_t dflt = (dev != NULL && dev->tft.present) ? dev->tft.brightness : 100;
        (void)nc_display_settings_init(dflt);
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
    s_panel_booted = true;
    ESP_LOGI(TAG, "面板通道就緒（%s；boot 由 render／display 任一方發起，冪等）",
             (pcfg.kind == NC_TFT_BUS_I80) ? "I80" : "SPI");
    return ESP_OK;
}

void nc_display_panel_teardown(void)
{
    if (!s_panel_booted) {
        return;
    }
    nc_renderer_uninstall();
    bus_uninstall(s_bus_kind, s_bus_ctx);
    s_bus_ctx = NULL;
    s_panel_booted = false;
}

static esp_err_t display_start(const nc_task_res_view_t *res, int nres)
{
    (void)res;
    (void)nres;

    // 硬件（面板／匯流排／renderer）由 render_task boot；lvgl_task 只查詢狀態。
    if (nc_renderer_view_width() == 0 || nc_renderer_view_height() == 0) {
        ESP_LOGE(TAG, "面板未由 render_task 啟動（view 0×0）→ lvgl_task 唔自己掂硬件");
        return ESP_ERR_INVALID_STATE;
    }

    // ── 旋鈕輸入（ENC；hardware.enc[0]）──
    const nc_hardware_cfg_t *hw = nc_cfg_hardware();
    if (hw != NULL && hw->n_enc > 0) {
        const nc_enc_cfg_t *e = &hw->enc[0];
        nc_enc_drv_cfg_t ec = {
            .a = e->a, .b = e->b, .confirm = e->confirm, .back = e->back,
            .invert = e->invert, .steps = e->steps,
        };
        if (nc_enc_drv_install(&ec) == ESP_OK) {
            s_enc_on = true;
        } else {
            ESP_LOGE(TAG, "旋鈕 install 失敗 → UI 暫時冇實體輸入（可用 /ui/start dev 檔）");
        }
    } else {
        ESP_LOGW(TAG, "hardware.json 冇 ENC 段 → UI 冇旋鈕輸入");
    }

    // ── 顯示管線設定（driver.json:TFT.pipeline；缺＝預設）──
    const nc_devices_cfg_t *dv = nc_cfg_devices();
    uint16_t lines = DISP_LINES_DEFAULT;
    uint8_t slots = DISP_PIPE_SLOTS;
    if (dv != NULL && dv->tft.pipeline.present) {
        if (dv->tft.pipeline.tile_lines >= DISP_LINES_MIN &&
            dv->tft.pipeline.tile_lines <= DISP_LINES_MAX) {
            lines = dv->tft.pipeline.tile_lines;
        } else if (dv->tft.pipeline.tile_lines != 0) {
            ESP_LOGW(TAG, "TFT.pipeline.tile_lines=%u 無效（%u..%u）→ 用 %u",
                     (unsigned)dv->tft.pipeline.tile_lines, (unsigned)DISP_LINES_MIN,
                     (unsigned)DISP_LINES_MAX, (unsigned)DISP_LINES_DEFAULT);
        }
        if (dv->tft.pipeline.slots >= 2 && dv->tft.pipeline.slots <= 6) {
            slots = dv->tft.pipeline.slots;
        }
        if (dv->tft.pipeline.errors > 0) {
            ESP_LOGE(TAG, "TFT.pipeline 有 %u 個解析錯誤（用已解析嘅 stage／預設值）",
                     (unsigned)dv->tft.pipeline.errors);
        }
    }
    // 全頁模式：tile_lines／slots 已經冇作用（保留解析＋錯誤提示，唔再傳落管線）。
    (void)lines;
    (void)slots;

    // ── LVGL ──
    lv_init();
    lv_tick_set_cb(tick_ms);
    const uint16_t w = nc_renderer_view_width();
    const uint16_t h = nc_renderer_view_height();
    s_disp = lv_display_create(w, h);
    if (s_disp == NULL) {
        ESP_LOGE(TAG, "lv_display_create(%ux%u) 失敗", (unsigned)w, (unsigned)h);
        return ESP_ERR_NO_MEM;
    }
    lv_display_set_color_format(s_disp, LV_COLOR_FORMAT_RGB565);
    // 持久整頁 frame（PSRAM，153,600 B）＋ LVGL PARTIAL scratch（internal，較快）。
    const size_t page_bytes = (size_t)w * (size_t)h * 2u;
    s_page_frame = heap_caps_malloc(page_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_page_tx = heap_caps_malloc(page_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_out = s_page_tx;                  // 同一塊：送出＝已 stage 的整頁
#if NC_LVGL_FULL_MODE
    s_scratch_bytes = 0;                // FULL 唔使 scratch（LVGL 直接畫整頁）
    s_scratch = NULL;
#else
    const size_t scratch_lines = NC_LVGL_SCRATCH_LINES;
    s_scratch_bytes = (size_t)w * scratch_lines * 2u;
    // 大條帶（> 40 KB）放 PSRAM；細條帶放 internal DMA（LVGL 寫得快）。
    s_scratch = heap_caps_malloc(s_scratch_bytes,
                                 (s_scratch_bytes > 40960u)
                                     ? (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
                                     : (MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
#endif
    if (s_page_frame == NULL || s_page_tx == NULL ||
        (NC_LVGL_FULL_MODE ? false : (s_scratch == NULL))) {
        ESP_LOGE(TAG, "繪製緩衝配置失敗（frame %u B／tx %u B／scratch %u B）",
                 (unsigned)page_bytes, (unsigned)page_bytes, (unsigned)s_scratch_bytes);
        heap_caps_free(s_page_frame);
        heap_caps_free(s_page_tx);
        heap_caps_free(s_scratch);
        s_page_frame = s_page_tx = s_scratch = NULL;
        return ESP_ERR_NO_MEM;
    }
    memset(s_page_frame, 0, page_bytes);
    memset(s_page_tx, 0, page_bytes);
    s_page_dirty = false;
    s_dirty_x1 = (int32_t)w; s_dirty_y1 = (int32_t)h;
    s_dirty_x2 = -1;         s_dirty_y2 = -1;
    s_force_full_band = true;
#if NC_LVGL_FULL_MODE
    lv_display_set_buffers(s_disp, s_page_frame, NULL, page_bytes,
                           LV_DISPLAY_RENDER_MODE_FULL);
#else
    lv_display_set_buffers(s_disp, s_scratch, NULL, s_scratch_bytes,
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
#endif
    lv_display_set_flush_cb(s_disp, flush_cb);

    // ── stage 鏈（fmt／brightness／gamma…＋overlay；而家跑喺整頁上）──
    build_stage_chain(dv, w, h);
    if (s_page_done == NULL) {
        s_page_done = xSemaphoreCreateBinary();
        if (s_page_done == NULL) {
            ESP_LOGE(TAG, "頁回執 semaphore 建立失敗");
            return ESP_ERR_NO_MEM;
        }
    }
    s_page_puts = s_page_cons = s_page_drops = 0;
    s_page_stage_us = s_page_out_us = 0;
    s_out_frames = 0;
    s_fps_mark_ms = tick_ms();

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
    // 恢復 OSD 偏好（NVS）：要等 LVGL／UI 起好先可以建 top layer。
    if (s_osd_saved != 0 && !s_osd_on) {
        (void)nc_display_osd_toggle();
    }
    s_started = true;
    ESP_LOGI(TAG,
             "顯示就緒：panel %s（%s）%ux%u、LVGL FULL 整頁 2×%u B（PSRAM）、"
             "stage %u：%s（一頁一頁交、等回執）",
             nc_renderer_panel_id(), nc_renderer_panel_src(), (unsigned)w, (unsigned)h,
             (unsigned)page_bytes, (unsigned)s_n_stages, s_stage_desc);
    return ESP_OK;
}

static void display_stop(void)
{
    s_started = false;
    if (s_disp != NULL) {
        lv_deinit();
        s_disp = NULL;
    }
    for (int i = 0; i < 2; i++) {
        if (s_page_buf[i] != NULL) {
            heap_caps_free(s_page_buf[i]);
            s_page_buf[i] = NULL;
        }
    }
    if (s_enc_on) {
        nc_enc_drv_uninstall();
        s_enc_on = false;
    }
    if (s_osd_tl != NULL) {
        lv_obj_delete(s_osd_tl);
        s_osd_tl = NULL;
        s_osd_tl_lbl = NULL;
    }
    if (s_osd_buf[0] != NULL) {
        heap_caps_free(s_osd_buf[0]);
        heap_caps_free(s_osd_buf[1]);
        s_osd_buf[0] = s_osd_buf[1] = NULL;
    }
    s_osd_on = false;
    if (s_page_done != NULL) {
        vSemaphoreDelete(s_page_done);
        s_page_done = NULL;
    }
    s_out_task = NULL;
    nc_display_panel_teardown();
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
        const int64_t it_t0 = esp_timer_get_time();
        const uint32_t now = (uint32_t)esp_timer_get_time() / 1000u;
        // 唔再因為 pipeline 未 drain 而 skip lv_timer_handler()：
        // LVGL 的動畫 timer 同 render 同一個 call，skip 會令動畫計時停頓、
        // 之後一次過跳幾步（用家見到「跳過餘下渲染」）。幼邊框已經大幅減少
        // invalidated 面積，交由 pipeline 背壓吸收。
        const int64_t lv_t0 = esp_timer_get_time();
        s_lv_start_us = (uint32_t)lv_t0;
        lv_timer_handler();
        {
            const uint32_t dt = (uint32_t)(esp_timer_get_time() - lv_t0);
            s_lv_us_last = dt;
            s_lv_us_sum += dt;
            s_lv_us_n++;
        }
        const int64_t tk0 = esp_timer_get_time();
        // PARTIAL 繪完：一頁只送一次（整頁）；有緩衝才更新。
#if !NC_LVGL_FULL_MODE
        if (s_page_dirty && s_out_task != NULL) {
            const int32_t vw = (int32_t)nc_renderer_view_width();
            const int32_t vh = (int32_t)nc_renderer_view_height();
            portENTER_CRITICAL(&s_band_mux);
            s_page_dirty = false;
            const bool force = s_force_full_band;
            s_force_full_band = false;
            int32_t x1 = force ? 0 : s_dirty_x1;
            int32_t y1 = force ? 0 : s_dirty_y1;
            int32_t x2 = force ? (vw - 1) : s_dirty_x2;
            int32_t y2 = force ? (vh - 1) : s_dirty_y2;
            s_dirty_x1 = vw; s_dirty_y1 = vh;
            s_dirty_x2 = -1; s_dirty_y2 = -1;
            portEXIT_CRITICAL(&s_band_mux);
            if (x1 < 0) x1 = 0;
            if (y1 < 0) y1 = 0;
            if (x2 >= vw) x2 = vw - 1;
            if (y2 >= vh) y2 = vh - 1;
            if (x1 > x2 || y1 > y2) { x1 = 0; y1 = 0; x2 = vw - 1; y2 = vh - 1; }
            const int32_t rw = x2 - x1 + 1;
            const int32_t rh = y2 - y1 + 1;
            const size_t src_stride = (size_t)vw * 2u;
            const size_t dst_stride = (size_t)rw * 2u;
            // 簡易預處理：由持久整頁 frame pack 出連續的 dirty 矩形
            for (int32_t row = 0; row < rh; row++) {
                memcpy(s_page_tx + (size_t)row * dst_stride,
                       s_page_frame + (size_t)(y1 + row) * src_stride + (size_t)x1 * 2u,
                       dst_stride);
            }
            const int64_t st0 = esp_timer_get_time();
            nc_disp_frame_t bf = {
                .x = (int16_t)x1, .y = (int16_t)y1, .w = (uint16_t)rw, .h = (uint16_t)rh,
                .stride = (uint16_t)dst_stride, .fmt = NC_DISP_FMT_RGB565_LE,
                .bytes = (uint32_t)(dst_stride * (size_t)rh),
            };
            bool sok = true;
            for (uint8_t i = 0; i < s_n_stages; i++) {
                if (!nc_disp_stage_run(s_stages[i], &bf, s_page_tx)) { sok = false; break; }
            }
            s_page_stage_us = (uint32_t)(esp_timer_get_time() - st0);
            s_job.px = s_page_tx;
            s_job.x = (uint16_t)x1;
            s_job.y = (uint16_t)y1;
            s_job.w = (uint16_t)rw;
            s_job.h = (uint16_t)rh;
            s_job.bytes = (uint32_t)(dst_stride * (size_t)rh);
            s_job.fmt = (uint8_t)nc_renderer_color_format();
            s_job.seq = ++s_job_seq;
            s_job.ready = true;          // 完整：之後嘅內容都唔會再改
            s_page_puts++;
            xTaskNotifyGive(s_out_task);
            const int64_t wt0 = esp_timer_get_time();
            if (xSemaphoreTake(s_page_done, pdMS_TO_TICKS(DISP_PAGE_TIMEOUT_MS)) != pdTRUE) {
                s_page_drops++;
            }
            s_wait_us_last = (uint32_t)(esp_timer_get_time() - wt0);
            s_wait_us_sum += s_wait_us_last;
            s_wait_us_n++;
            if (!sok) { s_flush_fail++; }
        }
#endif  // !NC_LVGL_FULL_MODE
        if (s_ui_spec) {
            nc_ui_tick(now);
        } else {
            nc_ui_demo_tick();
        }
        {
            const uint32_t dt = (uint32_t)(esp_timer_get_time() - tk0);
            s_tick_us_last = dt; s_tick_us_sum += dt; s_tick_n++;
        }
        const int64_t ad0 = esp_timer_get_time();
        if (s_enc_on) {
            int d = nc_enc_drv_take_delta();
            if (d != 0) {
                // 每次旋鈕／注入都留一行：同舊專案 `[CP] enc_delta=±1 pos=N` 對齊，
                // UI 究竟食咗幾多步、而家累計位置係幾多，log 直接答。
                ESP_LOGI(TAG, "ENC delta=%+d pos=%d", d, (int)nc_enc_drv_steps());
            }
            while (d > 0) {
                nc_ui_adjust(1);
                d--;
            }
            while (d < 0) {
                nc_ui_adjust(-1);
                d++;
            }
            if (nc_enc_drv_take_confirm()) {
                nc_ui_confirm();
            }
            if (nc_enc_drv_take_back()) {
                (void)nc_ui_exit();
            }
            const uint8_t lng = nc_enc_drv_poll(now);
            if ((lng & NC_ENC_LONG_BACK) != 0) {
                (void)nc_ui_home();       // 長按返回鍵 = 回 Home
            }
        }
        {
            const uint32_t dt = (uint32_t)(esp_timer_get_time() - ad0);
            s_adj_us_last = dt; s_adj_us_sum += dt; s_adj_n++;
        }
        if (s_osd_soak_left > 0) {
            s_osd_soak_left--;
            s_osd_soak_done++;
            (void)osd_set(!s_osd_on, false);
            if (s_osd_soak_left == 0) {
                ESP_LOGI(TAG, "OSD soak 完成：累計 %u 次切換", (unsigned)s_osd_soak_done);
            }
        }
        if (s_osd_on && s_osd_gen_applied != nc_ui_osd_gen()) {
            osd_text_show(true);
            osd_redraw();
            if (s_disp != NULL) {
                lv_obj_invalidate(lv_screen_active());
            }
        }
        if (s_osd_on && (now - s_osd_last_ms) >= 1000u) {
            s_osd_last_ms = now;
            osd_redraw();
            if (s_disp != NULL) {
                lv_obj_invalidate(lv_screen_active());   // 令 OSD 每秒真係上屏
            }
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
        {
            const uint32_t dt = (uint32_t)(esp_timer_get_time() - it_t0);
            s_it_us_last = dt; s_it_us_sum += dt; s_it_n++;
        }
        nc_task_beat();
    }
}

// 輸出 loop：消費 tile 環 → stage 鏈 → renderer submit（renderer 只認 buffer）。
// ── 輸出步（由 render 任務的 lcd_out loop 叫；2026-12-08 P2b）──────────
// 顯示硬體提交搬去 render：display 只生產整頁緩衝；render 每圈叫呢個 step。
// bind() 記住呼叫者做 notify／回執目標（flush_cb 用）。
void nc_display_out_bind(void)
{
    s_out_task = xTaskGetCurrentTaskHandle();
}

bool nc_display_out_step(uint32_t wait_ms)
{
    if (!s_started) {
        return false;
    }
    (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(wait_ms));
    if (s_bright_pending >= 0) {
        const int b = s_bright_pending;
        s_bright_pending = -1;
        (void)nc_renderer_set_brightness((uint8_t)b);   // render_task 上下文 → 硬件
        s_force_full_band = true;                       // 亮度變 → 整頁重 stage
    }
    nc_disp_job_t job = s_job;       // 接手：ready 之前已填好，讀取係一致嘅
    if (job.px == NULL || !job.ready) {
        return false;
    }
    s_job.ready = false;             // 所有權交回生產者（佢會等回執先重用緩衝）
    uint8_t *px = job.px;
#if NC_LVGL_FULL_MODE
    {
        const int64_t st0 = esp_timer_get_time();
        nc_disp_frame_t bf = {
            .x = 0, .y = 0, .w = job.w, .h = job.h,
            .stride = (uint16_t)(job.w * 2u), .fmt = NC_DISP_FMT_RGB565_LE,
            .bytes = job.bytes,
        };
        for (uint8_t i = 0; i < s_n_stages; i++) {
            if (!nc_disp_stage_run(s_stages[i], &bf, px)) { break; }
        }
        job.fmt = bf.fmt;
        s_page_stage_us = (uint32_t)(esp_timer_get_time() - st0);
    }
#endif
    // stage 鏈已經喺 display loop 對 dirty 帶做完（資料係 panel fmt）→ 呢度只送。
    bool ok = true;
    if (ok) {
        const int64_t t1 = esp_timer_get_time();
        nc_renderer_frame_t rf = {
            .pixels = px, .x = job.x, .y = job.y, .w = job.w, .h = job.h,
            .format = (nc_disp_fmt_t)job.fmt,
        };
        const esp_err_t se = nc_renderer_submit(&rf);
        if (se != ESP_OK) {
            static bool s_once;
            if (!s_once) {
                s_once = true;
                ESP_LOGE(TAG, "submit 失敗 %s：w=%u h=%u fmt=%u（panel fmt=%u）",
                         esp_err_to_name(se), (unsigned)rf.w, (unsigned)rf.h,
                         (unsigned)rf.format, (unsigned)nc_renderer_color_format());
            }
            ok = false;
        }
        s_page_out_us = (uint32_t)(esp_timer_get_time() - t1);
    }
    if (!ok) {
        s_flush_fail++;
        if (s_flush_fail == 1u || (s_flush_fail % 100u) == 0u) {
            ESP_LOGE(TAG, "整頁輸出失敗（fail=%u）", (unsigned)s_flush_fail);
        }
    } else {
        s_page_cons++;
        s_out_frames++;
    }
    xSemaphoreGive(s_page_done);        // 放返呢頁俾 LVGL（有緩衝才更新）

    const uint32_t now = tick_ms();
    if ((now - s_fps_mark_ms) >= 1000u) {
        s_fps = (s_out_frames * 1000u) / (now - s_fps_mark_ms);
        s_out_frames = 0;
        s_fps_mark_ms = now;
    }
    return true;
}

static const nc_task_loop_t s_loops[] = {
    {
        .name = "lvgl_loop",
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
    .name = "lvgl_task",
    .kind = NC_TASK_NORMAL,
    .level = 4,
    .order = 20,
    .claims = s_claims,
    .nclaims = (int)(sizeof(s_claims) / sizeof(s_claims[0])),
    .on_start = display_start,
    .on_stop = display_stop,
    .loops = s_loops,
    .nloops = (int)(sizeof(s_loops) / sizeof(s_loops[0])),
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
    // 全頁模式：pipe 欄位改報頁 mailbox 的計數（tile 環已退役）。
    // 模式時間：**步數 × frame_interval_ms**（冇 pixel 的 build 全部 0）。
    uint32_t m_steps = 0, m_total = 0, m_ms = 0;
    uint32_t m_elapsed_ms = 0, m_total_ms = 0, m_remaining_ms = 0;
    uint32_t m_on_end = 0;
    uint32_t m_state = 0;
    if (nc_px_paint_steps_played != NULL) {
        m_steps = nc_px_paint_steps_played();
        m_total = (nc_px_paint_steps_total != NULL) ? nc_px_paint_steps_total() : 0;
        m_ms = (nc_px_paint_interval_ms != NULL) ? nc_px_paint_interval_ms() : 20u;
        m_elapsed_ms = m_steps * m_ms;
        m_total_ms = m_total * m_ms;
        // 倒數（remaining）：同 TFT 計時卡一樣語義——剩下的步 × interval；
        // steps 到頂就 0（唔會 wrap 返滿圈）。
        const uint32_t left_steps = (m_total > m_steps) ? (m_total - m_steps) : 0u;
        m_remaining_ms = left_steps * m_ms;
        m_on_end = (nc_px_paint_on_end != NULL) ? nc_px_paint_on_end() : 0u;
        m_state = (nc_px_paint_play_state != NULL) ? nc_px_paint_play_state() : 0u;
    }
    const int n = snprintf(
        buf, cap,
        "\"display\":{\"en\":1,\"panel\":\"%s\",\"src\":\"%s\",\"w\":%u,\"h\":%u,"
        "\"rot\":%u,\"madctl\":%u,\"fmt\":%u,\"qspi\":%u,\"fps\":%u,"
        "\"bright\":%u,\"pwm\":%d,\"osd\":%d,\"osd_n\":%u,\"osd_text\":%d,\"osd_gen\":%u,\"osd_h\":%u,"
        "\"osd_soak\":%u,\"osd_soak_left\":%u,"
        "\"draws\":%u,\"px\":%u,\"fail\":%u,\"flush_fail\":%u,"
        "\"input\":{\"en\":%d,\"edges\":%u,\"presses\":%u,\"longs\":%u,\"virt\":%u,\"raw\":%d,\"pos\":%d},"
        "\"mode\":{\"steps\":%u,\"total\":%u,\"ms\":%u,\"elapsed_ms\":%u,\"total_ms\":%u,\"remaining_ms\":%u,\"on_end\":%u,\"state\":%u},"
        "\"pipe\":{\"en\":%d,\"slots\":%u,\"lines\":%u,\"stages\":\"%s\",\"payload\":%u,\"puts\":%u,\"cons\":%u,"
        "\"drops\":%u,\"waits\":%u,\"fill\":%u,\"stage_us\":%u,\"out_us\":%u,\"wait_us\":%u,"
        "\"fail\":%u,"
        "\"job\":{\"seq\":%u,\"x\":%u,\"y\":%u,\"w\":%u,\"h\":%u,\"bytes\":%u,\"ready\":%u}},"
        "\"ui\":{\"spec\":%d,\"src\":\"%s\",\"page\":\"%s\",\"theme\":\"%s\","
        "\"theme_mode\":\"%s\",\"font\":\"%s/%s\",\"pages\":%d,\"nav\":%d,"
        "\"history\":%d,\"widgets\":%d,"
        "\"bind\":%d,\"reloads\":%u,\"errors\":%u,\"events\":%u,"
        "\"selftest_pages\":%u,\"selftest_fails\":%u,\"selftest_left\":%u,"
        "\"selftest_themes\":%u,\"selftest_fonts\":%u,"
        "\"selftest_theme_left\":%u,\"selftest_font_left\":%u,"
        "\"lv_us\":%u,\"lv_avg_us\":%u,\"draw_us\":%u,\"lv_n\":%u,\"flush_n\":%u,\"it_us\":%u,\"adj_us\":%u,\"tick_us\":%u,\"it_avg_us\":%u,\"adj_avg_us\":%u,\"tick_avg_us\":%u,"
        "\"selftest_inputs\":%u,\"selftest_input_fails\":%u,\"selftest_input_left\":%u,"
        "\"selftest_sliders\":%u,\"selftest_slider_fails\":%u,\"selftest_slider_left\":%u}}",
        nc_renderer_panel_id(), nc_renderer_panel_src(),
        (unsigned)nc_renderer_view_width(),
        (unsigned)nc_renderer_view_height(), (unsigned)nc_renderer_rotation(),
        (unsigned)nc_renderer_madctl(), (unsigned)nc_renderer_color_format(),
        nc_renderer_qspi() ? 1u : 0u, (unsigned)s_fps,
        (unsigned)nc_renderer_brightness(), nc_renderer_pwm_backlight() ? 1 : 0,
        nc_display_osd_enabled() ? 1 : 0, (unsigned)nc_display_osd_updates(),
        (s_osd_tl != NULL && !lv_obj_is_hidden(s_osd_tl)) ? 1 : 0,
        (unsigned)nc_display_osd_generation(), (unsigned)s_osd_h,
        (unsigned)s_osd_soak_done, (unsigned)nc_display_osd_soak_left(),
        (unsigned)nc_renderer_draws(), (unsigned)nc_renderer_pixels(),
        (unsigned)nc_renderer_fail(), (unsigned)s_flush_fail,
        s_enc_on ? 1 : 0, (unsigned)nc_enc_drv_edges(), (unsigned)nc_enc_drv_presses(),
        (unsigned)nc_enc_drv_longs(), (unsigned)nc_enc_drv_virtual(),
        nc_enc_drv_raw(), (int)nc_enc_drv_steps(),
        (unsigned)m_steps, (unsigned)m_total, (unsigned)m_ms,
        (unsigned)m_elapsed_ms, (unsigned)m_total_ms, (unsigned)m_remaining_ms,
        (unsigned)m_on_end, (unsigned)m_state,
        1, 2u, (unsigned)nc_renderer_view_height(), s_stage_desc,
        (unsigned)(nc_renderer_view_width() * nc_renderer_view_height() * 2u),
        (unsigned)s_page_puts, (unsigned)s_page_cons, (unsigned)s_page_drops,
        0u, 0u, (unsigned)s_page_stage_us,
        (unsigned)s_page_out_us, (unsigned)s_wait_us_last,
        (unsigned)s_flush_fail,
        (unsigned)s_job.seq, (unsigned)s_job.x, (unsigned)s_job.y,
        (unsigned)s_job.w, (unsigned)s_job.h, (unsigned)s_job.bytes,
        (unsigned)(s_job.ready ? 1 : 0),
        s_ui_spec ? 1 : 0, s_ui_spec ? ust.src : "none",
        s_ui_spec ? ust.page_id : "-", s_ui_spec ? ust.theme : "-",
        s_ui_spec ? ust.theme_mode : "-",
        s_ui_spec ? ust.font_zh : "-", s_ui_spec ? ust.font_icon : "-",
        ust.pages, ust.nav, ust.history,
        ust.widgets, ust.bindings, (unsigned)ust.reloads, (unsigned)ust.errors,
        (unsigned)nc_ui_data_events(), (unsigned)ust.selftest_pages,
        (unsigned)ust.selftest_fails, (unsigned)ust.selftest_left,
        (unsigned)ust.selftest_themes, (unsigned)ust.selftest_fonts,
        (unsigned)ust.selftest_theme_left, (unsigned)ust.selftest_font_left,
        (unsigned)s_lv_us_last,
        (unsigned)((s_lv_us_n != 0) ? (uint32_t)(s_lv_us_sum / s_lv_us_n) : 0u),
        (unsigned)s_draw_us_last,
        (unsigned)s_lv_us_n, (unsigned)s_flush_calls,
        (unsigned)s_it_us_last, (unsigned)s_adj_us_last, (unsigned)s_tick_us_last,
        (unsigned)((s_it_n != 0) ? (uint32_t)(s_it_us_sum / s_it_n) : 0u),
        (unsigned)((s_adj_n != 0) ? (uint32_t)(s_adj_us_sum / s_adj_n) : 0u),
        (unsigned)((s_tick_n != 0) ? (uint32_t)(s_tick_us_sum / s_tick_n) : 0u),
        (unsigned)ust.selftest_inputs, (unsigned)ust.selftest_input_fails,
        (unsigned)ust.selftest_input_left,
        (unsigned)ust.selftest_sliders, (unsigned)ust.selftest_slider_fails,
        (unsigned)ust.selftest_slider_left);
    return (n > 0 && (size_t)n < cap) ? (size_t)n : 0;
}
