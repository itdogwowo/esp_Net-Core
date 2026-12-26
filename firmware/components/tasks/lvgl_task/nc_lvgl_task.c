// nc_lvgl_task.c — LVGL 任務：UI 引擎 ＋ 頁面生產者（唔碰顯示硬件）。
//
// 任務邊界（2026-12-09 S2）：
//   · on_start：查詢 panel（由 render_task 的 display backend boot）→ LVGL init →
//               建 UI（firmware/components/ui/lvgl/ JSON spec）＋頁 ring。
//   · loop：lv_timer_handler＋UI tick（5 ms 節拍）。
//   · flush：LVGL dirty area → 持久整頁 frame；loop 尾 pack 成 job（整頁或 dirty 矩形）
//            → 放上 s_job_q，交 render_task 的 lcd_out loop。
//   · 本檔**唔會** call nc_tft_submit／spi／i80；硬件全部歸 render。
//
// 緩衝：2 個整頁 job slot（PSRAM，double buffer）。生產者填好、放上 queue 之後
// 所有權歸 render；`nc_display_page_done()` 回報完成才還格。
// 2026-12-26：display-only 嘅 stage 鏈（fmt／brightness／γ／overlay…）搬咗來
// lvgl_task page_send 做（同 pixel lcd_encode 共用 tft/nc_disp_stage_chain）；
// render 收到已 stage job 只 validate＋push。
// pixel path 仍用 render 舊 backend stage。
//
// 唔知 pixel／燈／協議：那些係 render／NC4 的事。
//
// 重要邊界：
//   · LVGL **只可以由呢條 task 郁**（LVGL 唔係 thread-safe）；其他 task 要改 UI 就
//     經 action／queue（M2）。所以呢個 component 唔 export LVGL 物件。
//   · 面板未 boot／config 未 enable → on_start 回 INVALID_STATE，任務唔會開 loop
//     （明示，唔會靜默用半死狀態跑）。
#include <stdio.h>
#include "nc4_espnow.h"
#include <string.h>
#include "sdkconfig.h"

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lvgl.h"
#include "nc_cfg.h"
#include "nc_prio.h"
#include "nc_task.h"
#include "nc_display_out.h"
#include "nc_disp_stage_chain.h"
#include "nc_display_settings.h"
#include "nc_enc_drv.h"
#include "nc_disp_stage.h"
#include "nc_lvgl_tune.h"
#include "nc_tft.h"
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

#define DISP_PAGE_TIMEOUT_MS 200u   // 等 render 回執／等空 slot 的 deadline（ms）
#define DISP_PERIOD_MS  5           // LVGL timer handler 節拍

static lv_display_t *s_disp;
// 2026-12-09（S2a）：PARTIAL 繪 + dirty rect 交頁。
//   s_page_frame = 持久整頁（PSRAM）；LVGL 用 PARTIAL 只畫髒區到 s_scratch，
//   flush_cb 逐條 blit 入 frame；loop 尾把 dirty 矩形 pack 入 job slot 交 render。
static uint8_t      *s_page_frame;   // LVGL PARTIAL 的持久整頁（raw LE）
static int32_t       s_dirty_x1, s_dirty_y1, s_dirty_x2, s_dirty_y2;  // dirty 矩形（screen）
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
static bool          s_started;
static volatile bool s_display_paused;   // player session：display_loop 休息（保留 LVGL state）
static bool          s_ui_spec;
static bool          s_ui_pending;       // 起始頁未 build（延後到 loop 第二個 tick）
static uint8_t       s_ui_delay;         // 已等幾個 tick（讓 LVGL 先配置好繪製緩衝）
// ── 頁 ring（S2，2026-12-09）：lvgl_task 只生產頁面 buffer，render 的 display
//    backend 負責 stage 鏈＋面板 submit。兩個整頁 slot（PSRAM）= double buffer：
//    LVGL 畫下一頁時，render 仍然可以 stage／送上一頁（stage 同 SPI 重疊）。
//
//    所有權：slot 填好、放上 s_job_q 之後歸 render；`nc_display_page_done()`
//    回報完成才還格。生產者永遠唔會改 in-flight job（唔會撕裂）。
static uint8_t      *s_slot_buf[NC_DISP_PAGE_SLOTS];
static nc_disp_job_t s_job[NC_DISP_PAGE_SLOTS];
static volatile bool s_slot_busy[NC_DISP_PAGE_SLOTS];
static volatile uint32_t s_in_flight;
static QueueHandle_t      s_job_q;         // 傳 nc_disp_job_t*（slot descriptor）
static SemaphoreHandle_t  s_job_done;      // 完成通知（drain／FULL 等格用）
static nc_disp_job_t s_job_last;           // 最近一次完成（status 用）
static uint32_t      s_job_seq;
static volatile uint32_t s_prestaged;    // 經 producer stage 嘅頁數
static volatile uint32_t s_page_puts;      // 交頁次數（生產者）
static volatile uint32_t s_page_cons;      // 實際送出頁數（render 回報）
static volatile uint32_t s_page_drops;     // 冇空 slot／queue 滿（背壓，唔算錯）
static volatile uint32_t s_page_stage_us;
static volatile uint32_t s_page_out_us;
// 累計（所有完成頁；status 的 stage_avg_us／out_avg_us／avg_bytes 用）。
static volatile uint64_t s_stage_us_sum;
static volatile uint64_t s_out_us_sum;
static volatile uint64_t s_bytes_sum;
static volatile uint32_t s_pages_done;
// render 節拍 jitter（lcd_only loop 每次 timer tick 回報）：max/avg 用嚟睇 submit 有冇卡住節拍。
static volatile uint32_t s_tick_gap_n;
static volatile uint32_t s_tick_gap_max_us;
static volatile uint64_t s_tick_gap_sum_us;

// 頁大小直方圖（cumulative；status pages 回報；host 取兩次差額）。
// bucket：0 <1 KB、1 <4 KB、2 <16 KB、3 <48 KB、4 <96 KB、5 96–128 KB、6 >=128 KB。
#define NC_DISP_HIST_BUCKETS 7
static uint32_t s_hist_n[NC_DISP_HIST_BUCKETS];
static uint64_t s_hist_bytes[NC_DISP_HIST_BUCKETS];
static uint64_t s_hist_stage_us[NC_DISP_HIST_BUCKETS];
static uint64_t s_hist_out_us[NC_DISP_HIST_BUCKETS];
static portMUX_TYPE s_hist_mux = portMUX_INITIALIZER_UNLOCKED;

static int hist_bucket(uint32_t bytes)
{
    if (bytes < 1024u) return 0;
    if (bytes < 4096u) return 1;
    if (bytes < 16384u) return 2;
    if (bytes < 49152u) return 3;
    if (bytes < 98304u) return 4;
    if (bytes < 131072u) return 5;
    return 6;
}
static uint32_t      s_out_frames;    // 這一秒輸出頁數（計 fps）
static uint32_t      s_fps_mark_ms;
static char          s_stage_desc[96];     // 由 render backend 回報（status／log）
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
    const esp_err_t e = nc_tft_set_brightness(s_bright_saved);
    ESP_LOGI(TAG, "背光亮度：%u%%（%s、%s）", (unsigned)s_bright_saved,
             s_bright_nvs_ready ? "NVS" : "RAM",
             nc_tft_pwm_backlight() ? "PWM" : "GPIO 兩級");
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

// 頁 ring 的小工具（定義喺 OSD globals 之後；呢度先宣告）。
static int  page_claim_slot(void);
#if NC_LVGL_FULL_MODE
static int  page_claim_slot_wait(uint32_t timeout_ms);
#endif
static bool page_send(nc_disp_job_t *j);
static void page_fill_job(nc_disp_job_t *j, int slot,
                          uint16_t x, uint16_t y, uint16_t w, uint16_t h);

// LVGL partial mode：draw buf 已按 area 重排（stride = area 寬），所以可以線性 copy。
// PARTIAL 模式：LVGL 只畫 invalidated 區域到 s_scratch，flush 逐段 blit 入
// 持久整頁 frame；真正 pack／stage／送頁由 loop（生產）＋render backend（輸出）做。
static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
#if NC_LVGL_FULL_MODE
    // FULL：LVGL 已經畫好整頁（px_map = LVGL 的單一 draw buffer）。
    // 交出去前一定要 copy 入 job slot：render 讀上一頁時，LVGL 可能已經畫下一頁。
    if (s_ui_pending) {
        // 起始頁未 build：呢個係 LVGL 預設空 screen 的首次 render，只用嚟
        // 配置 draw buffer；唔好送落屏（否則 boot 黑幀後閃一頁白）。
        lv_display_flush_ready(disp);
        return;
    }
    const int32_t vw = (int32_t)nc_tft_view_width();
    const int32_t vh = (int32_t)nc_tft_view_height();
    s_flush_calls++;
    if (px_map != NULL && vw > 0 && vh > 0 && s_slot_buf[0] != NULL) {
        const size_t bytes = (size_t)vw * (size_t)vh * 2u;
        const int si = page_claim_slot_wait(DISP_PAGE_TIMEOUT_MS);
        if (si >= 0) {
            memcpy(s_slot_buf[si], px_map, bytes);
            page_fill_job(&s_job[si], si, 0, 0, (uint16_t)vw, (uint16_t)vh);
            (void)page_send(&s_job[si]);
        } else {
            s_page_drops++;
        }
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
    const int32_t fw = (int32_t)nc_tft_view_width();
    // blit：scratch（stride = w*2）→ frame（stride = fw*2）
    for (int32_t row = 0; row < h; row++) {
        const int32_t y = area->y1 + row;
        if (y < 0 || y >= (int32_t)nc_tft_view_height()) {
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

// ── OSD（設計資料 firmware/components/ui/lvgl/osd.json）：top layer 文字＋pipeline overlay bars ──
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

// ── 頁 ring（生產者）：claim／fill／send／drain ────────────────────────────
static int page_claim_slot(void)
{
    for (int i = 0; i < (int)NC_DISP_PAGE_SLOTS; i++) {
        if (!s_slot_busy[i]) {
            s_slot_busy[i] = true;
            s_in_flight++;
            return i;
        }
    }
    return -1;
}

#if NC_LVGL_FULL_MODE
static int page_claim_slot_wait(uint32_t timeout_ms)
{
    const uint32_t t0 = tick_ms();
    for (;;) {
        const int si = page_claim_slot();
        if (si >= 0) {
            return si;
        }
        const uint32_t el = tick_ms() - t0;
        if (el >= timeout_ms || s_job_done == NULL) {
            return -1;
        }
        (void)xSemaphoreTake(s_job_done, pdMS_TO_TICKS(timeout_ms - el));
    }
}
#endif  // NC_LVGL_FULL_MODE

// 等所有 in-flight 頁完成（OSD buffer 要換／釋放之前一定要叫）。
static bool page_drain(uint32_t timeout_ms)
{
    const uint32_t t0 = tick_ms();
    while (s_in_flight > 0) {
        const uint32_t el = tick_ms() - t0;
        if (el >= timeout_ms || s_job_done == NULL) {
            return false;
        }
        (void)xSemaphoreTake(s_job_done, pdMS_TO_TICKS(timeout_ms - el));
    }
    return true;
}

static void page_fill_job(nc_disp_job_t *j, int slot,
                          uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
    memset(j, 0, sizeof(*j));
    j->slot = (uint8_t)slot;
    j->px = s_slot_buf[slot];
    j->x = x;
    j->y = y;
    j->w = w;
    j->h = h;
    j->bytes = (uint32_t)w * (uint32_t)h * 2u;
    j->fmt = NC_DISP_FMT_RGB565_LE;
    j->seq = ++s_job_seq;
    if (s_osd_on && s_osd_buf[0] != NULL && s_osd_nbars > 0) {
        j->ov_src = s_osd_buf[s_osd_active];
        j->ov_w = s_osd_w;
        j->ov_h = s_osd_h;
        j->ov_x = s_osd_x;
        j->ov_y = s_osd_y;
        j->ov_fmt = NC_DISP_FMT_RGB565_LE;
        j->ov_alpha = 200;              // 同舊 overlay stage 一樣
    }
}

static bool page_send(nc_disp_job_t *j)
{
    if (!s_started || s_job_q == NULL) {
        s_slot_busy[j->slot] = false;
        if (s_in_flight > 0) {
            s_in_flight--;
        }
        return false;
    }
#if !CONFIG_NETCORE_PIXEL
    // 2026-12-27：唯一 stage engine 喺 tft/nc_disp_stage_chain（pixel lcd_encode 共用）。
    // Display-only 嘅頁喺 producer 做 stage；render 只 validate＋push。
    if (!nc_disp_stage_chain_ready()) {
        ESP_LOGE(TAG, "stage chain 未 ready（seq=%u）", (unsigned)j->seq);
        s_slot_busy[j->slot] = false;
        if (s_in_flight > 0) {
            s_in_flight--;
        }
        s_page_drops++;
        return false;
    }
    {
        const int64_t st0 = esp_timer_get_time();
        nc_disp_frame_t bf = {
            .x = j->x, .y = j->y, .w = j->w, .h = j->h,
            .stride = (uint16_t)(j->w * 2u),
            .fmt = j->fmt, .bytes = j->bytes, .seq = j->seq,
        };
        const bool sok = nc_disp_stage_chain_apply(&bf, j->px,
                                                    j->ov_src, j->ov_w, j->ov_h,
                                                    j->ov_x, j->ov_y,
                                                    j->ov_fmt, j->ov_alpha);
        j->prep_us += (uint32_t)(esp_timer_get_time() - st0);
        if (sok) {
            j->fmt = bf.fmt;
            s_prestaged++;
        } else {
            ESP_LOGE(TAG, "producer stage 失敗（seq=%u %ux%u fmt=%u）",
                     (unsigned)j->seq, (unsigned)j->w, (unsigned)j->h,
                     (unsigned)j->fmt);
            s_slot_busy[j->slot] = false;
            if (s_in_flight > 0) {
                s_in_flight--;
            }
            s_page_drops++;
            return false;
        }
    }
#endif
    if (xQueueSend(s_job_q, &j, 0) != pdTRUE) {
        // queue 深度 = slot 數，正常唔會滿；滿 = 生產者／render 同步出錯，明示。
        s_slot_busy[j->slot] = false;
        if (s_in_flight > 0) {
            s_in_flight--;
        }
        s_page_drops++;
        return false;
    }
    s_page_puts++;
    return true;
}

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
        // OSD buffer 可能仍被 in-flight 頁引用（render 正喺 stage）→ 等完成先郁。
        (void)page_drain(DISP_PAGE_TIMEOUT_MS);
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
    // OSD 狀態列（320×18×2 = 11.5 KB ×2）係**資源**，唔係 DMA buffer：
    // 佢由 render task 的 process_overlay() 用 CPU 逐像素 blend 入 band buffer，
    // 全程冇 DMA 讀過呢塊記憶體 → 應該擺 PSRAM（2026-12-13 用家定調：
    // PSRAM 本來就係用嚟放資源；internal 留返俾 DMA 同 stack）。
    // 兩塊合共 23 KB，係目前 internal 最大嘅「擺錯位」項目。
    s_osd_buf[0] = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_osd_buf[1] = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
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
        return (int)nc_tft_brightness();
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
                            (unsigned)nc_tft_brightness());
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
    // 換 OSD buffer 之前等 render 交返引用（每秒最多一次；唔會阻住動畫）。
    (void)page_drain(DISP_PAGE_TIMEOUT_MS);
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
        // overlay 由 render backend 每頁自 job 讀（ov_src／ov_x／ov_alpha）。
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
        (void)page_drain(DISP_PAGE_TIMEOUT_MS);   // 唔好 free 一個仲喺 render 手上嘅 buffer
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

// 起始頁（nc_ui_load）：刻意等 display_loop 跑起才做。
// 原因見 display_start 的說明：重頁（pixel_controller ~24 KB）要等 loop task 全部
// 建立之後才有人食得住；喺 on_start 建頁會令 lcd_encode／lvgl_loop 起唔到。
static void ui_build_page(void)
{
    if (nc_ui_load() > 0) {
        s_ui_spec = true;
        nc_ui_stat_t st;
        nc_ui_stat(&st);
        ESP_LOGI(TAG, "UI：JSON spec page=%s src=%s %d widgets／%d bindings／%d nav",
                 st.page_id, st.src, st.widgets, st.bindings, st.nav);
    } else {
        ESP_LOGE(TAG, "UI：JSON spec 載入失敗 → fallback demo 頁（firmware/components/ui/lvgl/ 熱載入停用）");
        nc_ui_demo_build();
    }
    // 恢復 OSD 偏好（NVS）：要等 LVGL／UI 起好先可以建 top layer。
    if (s_osd_saved != 0 && !s_osd_on) {
        (void)nc_display_osd_toggle();
    }
}

static esp_err_t display_start(const nc_task_res_view_t *res, int nres)
{
    (void)res;
    (void)nres;

    // 硬件（面板／匯流排／renderer）由 render_task boot；lvgl_task 只查詢狀態。
    if (nc_tft_view_width() == 0 || nc_tft_view_height() == 0) {
        ESP_LOGE(TAG, "面板未由 render_task 啟動（view 0×0）→ lvgl_task 唔自己掂硬件");
        return ESP_ERR_INVALID_STATE;
    }

    // ── 旋鈕輸入（ENC；hardware.enc[0]）──
    // 2026-12-20 起 trigger_task 係 hardware owner：佢安裝 drv_enc 並經 nctx
    // 0x1401 → hw_action；lvgl_task 只 consume 經緩衝回來嘅 take_ui_* events。
    const nc_hardware_cfg_t *hw = nc_cfg_hardware();
    if (hw != NULL && hw->n_enc > 0) {
        ESP_LOGI(TAG, "ENC 由 trigger_task 管理（nctx → 0x1401 → hw_action）");
    } else {
        ESP_LOGW(TAG, "hardware.json 冇 ENC 段 → UI 冇旋鈕輸入");
    }

    // stage 鏈／pipeline 由 render 的 display backend 建；呢度只大聲報 config 解析錯誤。
    const nc_devices_cfg_t *dv = nc_cfg_devices();
    if (dv != NULL && dv->tft.pipeline.present && dv->tft.pipeline.errors > 0) {
        ESP_LOGE(TAG, "TFT.pipeline 有 %u 個解析錯誤（backend 用已解析 stage／預設值）",
                 (unsigned)dv->tft.pipeline.errors);
    }

    // ── LVGL ──
    lv_init();
    lv_tick_set_cb(tick_ms);
    const uint16_t w = nc_tft_view_width();
    const uint16_t h = nc_tft_view_height();
    s_view_w = w;
    s_view_h = h;
    s_disp = lv_display_create(w, h);
    if (s_disp == NULL) {
        ESP_LOGE(TAG, "lv_display_create(%ux%u) 失敗", (unsigned)w, (unsigned)h);
        return ESP_ERR_NO_MEM;
    }
    lv_display_set_color_format(s_disp, LV_COLOR_FORMAT_RGB565);
    // 持久整頁 frame（PARTIAL 的合成底，PSRAM）＋ LVGL PARTIAL scratch（internal）＋
    // 2 個 job slot（整頁 PSRAM）：stage／送去 render 時，LVGL 可以畫下一頁。
    const size_t page_bytes = (size_t)w * (size_t)h * 2u;
    s_page_frame = heap_caps_malloc(page_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#if NC_LVGL_FULL_MODE
    s_scratch_bytes = 0;                // FULL 唔使 scratch（LVGL 直接畫整頁）
    s_scratch = NULL;
#else
    const size_t scratch_lines = NC_LVGL_SCRATCH_LINES;
    s_scratch_bytes = (size_t)w * scratch_lines * 2u;
    // scratch 係 LVGL 嘅**繪製目標**：每一筆 draw 都寫入呢塊記憶體，所以速度最緊要
    // → 放 internal DMA（2026-12-13 用家定調：以流暢度優先）。
    // 代價係 320×12×2 = 7.7 KB internal；我哋靠另外三樣換返嚟：
    //   LCD band 16 KB→8 KB（4 KB×2，仍然雙緩衝）、OSD 23 KB→PSRAM、scratch 以外唔再削。
    // 實測搬返 internal 之後 h_int 仍然有 ~14.8 KB（壞之前係 5.9 KB），寫檔／OTA 安全。
    s_scratch = heap_caps_malloc(s_scratch_bytes,
                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);   // A/B 實驗：PSRAM
#endif
    bool alloc_ok = (s_page_frame != NULL) &&
                    (NC_LVGL_FULL_MODE ? true : (s_scratch != NULL));
    for (int i = 0; alloc_ok && i < (int)NC_DISP_PAGE_SLOTS; i++) {
        if (s_slot_buf[i] == NULL) {
            s_slot_buf[i] = heap_caps_malloc(page_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        }
        if (s_slot_buf[i] == NULL) {
            alloc_ok = false;
        }
    }
    if (!alloc_ok) {
        ESP_LOGE(TAG, "繪製緩衝配置失敗（frame %u B／%u×slot %u B／scratch %u B）",
                 (unsigned)page_bytes, (unsigned)NC_DISP_PAGE_SLOTS,
                 (unsigned)page_bytes, (unsigned)s_scratch_bytes);
        heap_caps_free(s_page_frame);
        s_page_frame = NULL;
        heap_caps_free(s_scratch);
        s_scratch = NULL;
        return ESP_ERR_NO_MEM;
    }
    memset(s_page_frame, 0, page_bytes);
    for (int i = 0; i < (int)NC_DISP_PAGE_SLOTS; i++) {
        memset(s_slot_buf[i], 0, page_bytes);
    }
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
    // LVGL 第一個 lv_timer_handler() 會 render 預設空 screen（default theme 係
    // 白色），用嚟配置 draw buffer；下面會 discard 呢個 frame。為免任何路徑
    // 意外送出白底，screen 一建立就先明確設成黑底（build_page 之後會按 page
    // 的 root.style.bg 覆寫）。
    if (lv_screen_active() != NULL) {
        lv_obj_set_style_bg_color(lv_screen_active(), lv_color_hex(0x000000), 0);
        lv_obj_set_style_bg_opa(lv_screen_active(), LV_OPA_COVER, 0);
    }

    // 頁 ring（第一次開機建立；重啟時重用，避免同 render 的 lcd_out 搶所有權）。
    if (s_job_q == NULL) {
        s_job_q = xQueueCreate(NC_DISP_PAGE_SLOTS, sizeof(nc_disp_job_t *));
    }
    if (s_job_done == NULL) {
        s_job_done = xSemaphoreCreateBinary();
    }
    if (s_job_q == NULL || s_job_done == NULL) {
        ESP_LOGE(TAG, "頁 queue／回執 semaphore 建立失敗");
        return ESP_ERR_NO_MEM;
    }
    (void)page_drain(DISP_PAGE_TIMEOUT_MS);
    xQueueReset(s_job_q);
    for (int i = 0; i < (int)NC_DISP_PAGE_SLOTS; i++) {
        s_slot_busy[i] = false;
        memset(&s_job[i], 0, sizeof(s_job[i]));
    }
    s_in_flight = 0;
    memset(&s_job_last, 0, sizeof(s_job_last));
    s_page_puts = s_page_cons = s_page_drops = 0;
    s_prestaged = 0;
    s_page_stage_us = s_page_out_us = 0;
    s_stage_us_sum = s_out_us_sum = s_bytes_sum = 0;
    s_pages_done = 0;
    portENTER_CRITICAL(&s_hist_mux);
    memset(s_hist_n, 0, sizeof(s_hist_n));
    memset(s_hist_bytes, 0, sizeof(s_hist_bytes));
    memset(s_hist_stage_us, 0, sizeof(s_hist_stage_us));
    memset(s_hist_out_us, 0, sizeof(s_hist_out_us));
    portEXIT_CRITICAL(&s_hist_mux);
    s_out_frames = 0;
    s_fps_mark_ms = tick_ms();

    // UI：設計層（firmware/components/ui/lvgl/ JSON spec）優先；失敗就 fallback 內建 demo 頁（明示，唔靜默）。
    //
    // 分兩步，次序係關鍵（2026-12-10 用家指正「runtime 跳得過去、開機唔得」）：
    //   ① nc_ui_init()：LVGL／字型／theme／registry 掃描 —— 留在 on_start。
    //      佢嘅臨時 buffer 喺 on_start 返回前已釋放，唔會同之後的 loop task 爭。
    //   ② nc_ui_load()：真正建起始頁 —— 延後到 loop 第一次 tick。
    //      pixel_controller 這類重頁要 ~24 KB；如果喺 on_start 建，之後的 lcd_encode
    //      （stack 4 KB）／lvgl_loop（stack 6 KB）就起唔到 → 開機黑屏。
    //      runtime 跳去同一頁冇事，正正因為嗰陣 loop task 已經存在。
    const bool ui_ready = nc_ui_init();
    if (!ui_ready) {
        ESP_LOGE(TAG, "UI：JSON spec 載入失敗 → fallback demo 頁（firmware/components/ui/lvgl/ 熱載入停用）");
        nc_ui_demo_build();
    }
    s_ui_pending = ui_ready;
    s_started = true;
#if !CONFIG_NETCORE_PIXEL
    // 生產者 side stage：shared chain 已由 render backend boot（tft init 後）init；
    // 呢度只確保 ready（idempotent）＋更新 status desc。
    if (!nc_disp_stage_chain_ready()) {
        nc_disp_stage_chain_init();
    }
    if (nc_disp_stage_chain_ready()) {
        nc_display_note_stages(nc_disp_stage_chain_desc());
    } else {
        ESP_LOGE(TAG, "stage chain 未 ready → display 會 drop page（唔再 fallback）");
    }
#endif
    ESP_LOGI(TAG,
             "顯示就緒：panel %s（%s）%ux%u、%u 個整頁 job slot（各 %u B，PSRAM）、"
             "%s、stage：%s（一頁一頁交、render 負責輸出）",
             nc_tft_panel_id(), nc_tft_panel_src(), (unsigned)w, (unsigned)h,
             (unsigned)NC_DISP_PAGE_SLOTS, (unsigned)page_bytes,
             (NC_LVGL_FULL_MODE ? "LVGL FULL" : "LVGL PARTIAL"), s_stage_desc);
    return ESP_OK;
}

static void display_stop(void)
{
    s_started = false;
    if (s_disp != NULL) {
        lv_deinit();
        s_disp = NULL;
    }
    // Encoder hardware 由 trigger_task 擁有；UI stop 唔 uninstall 佢。
    s_enc_on = false;
    if (s_osd_tl != NULL) {
        lv_obj_delete(s_osd_tl);
        s_osd_tl = NULL;
        s_osd_tl_lbl = NULL;
    }
    // 唔好 free 一個仲喺 render 手上嘅 buffer（page ring 有 in-flight job）。
    const bool drained = page_drain(DISP_PAGE_TIMEOUT_MS);
    if (!drained) {
        ESP_LOGW(TAG, "停止時仲有 %u 頁喺 render（唔 free job slot／OSD，重啟會重用）",
                 (unsigned)s_in_flight);
    } else {
        for (int i = 0; i < (int)NC_DISP_PAGE_SLOTS; i++) {
            if (s_slot_buf[i] != NULL) {
                heap_caps_free(s_slot_buf[i]);
                s_slot_buf[i] = NULL;
            }
        }
        if (s_osd_buf[0] != NULL) {
            heap_caps_free(s_osd_buf[0]);
            heap_caps_free(s_osd_buf[1]);
            s_osd_buf[0] = s_osd_buf[1] = NULL;
        }
    }
    s_osd_on = false;
    heap_caps_free(s_page_frame);
    s_page_frame = NULL;
    heap_caps_free(s_scratch);
    s_scratch = NULL;
    // 唔 delete s_job_q／s_job_done：render 的 lcd_out loop 可能仍然等緊（UAF）。
    // 佢們只係一次性數百 B，重啟會重用。
}
static void display_loop(void *arg)
{
    (void)arg;
    uint32_t next = 0;
    uint32_t prev_now = 0;
    bool have_prev_now = false;
    while (!nc_task_exit_requested()) {
        if (!s_started) {
            vTaskDelay(pdMS_TO_TICKS(100));
            nc_task_beat();
            continue;
        }
        if (s_display_paused) {
            // player fullscreen / 合成期間：停止 lv_timer_handler、page 生產、UI 輸入。
            // LVGL state 保留；resume 後 caller 會 nc_ui_request_reload()。
            vTaskDelay(pdMS_TO_TICKS(10));
            have_prev_now = false;
            nc_task_beat();
            continue;
        }
        if (s_ui_pending) {
            // 第一個 tick 先讓 LVGL 用空畫面跑一次：draw buffer／scratch 這類
            // 「第一次 render 才配置」的記憶體就位，第二個 tick 才建起始頁。
            // 否則建頁同 LVGL 首次配置撞在同一個 tick，重頁（pixel_controller）就會
            // 令 heap 見底（2026-12-10 實測 h_int 191 B、檔案操作全失敗）。
            // 注意：呢個空 screen 只係用嚟配置，唔可以送落屏（下面會 discard），
            // 否則 boot 黑色首幀之後會閃一頁 LVGL 預設白畫面。
            if (++s_ui_delay >= 2) {
                s_ui_pending = false;
                ui_build_page();
            }
        }
        const int64_t it_t0 = esp_timer_get_time();
        // 先除 1000 再 cast：之前寫 `(uint32_t)esp_timer_get_time() / 1000u`
        // 係先截 32-bit µs（每 4294.967 s 歸零）再除 → now 每 71.58 分鐘跳返 0，
        // 而 next 仲係 ~4,294,967 → (int32_t)(next-now) 變成 ~4,294,967 正數
        // → vTaskDelay(4,294,967 ms) 再永遠重複：LVGL 開機約 1h11m 後凍結、
        // lv_n／draws／fps 全部唔郁（2026-12-21 以 GDB 在板捉到
        // xTicksToDelay=4294887、next=4297282、now≈2395 證實）。
        // tick_ms() 係 `(uint32_t)(esp_timer_get_time() / 1000)`（先 64-bit 除）。
        const uint32_t now = tick_ms();
        // 保險 1（wrap 對時）：now 係 uint32 毫秒，49.7 日 wrap 一次。見到
        // now 向後跳（(int32_t) 差值 < 0）就將 next 同 now 一齊重設，唔讓
        // 舊 next 撞上已 wrap 嘅 now 造成超大差值。
        if (have_prev_now && (int32_t)(now - prev_now) < 0) {
            ESP_LOGW(TAG, "display：now wrap／向後跳（%u → %u）→ next 一齊重設",
                     (unsigned)prev_now, (unsigned)now);
            next = now;
        }
        prev_now = now;
        have_prev_now = true;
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
        // PARTIAL 繪完：pack dirty 矩形入 slot，交 render；唔等完成（double buffer）。
        // 兩個 slot 都喺 render 手 → 保留 dirty，下圈併入更大矩形（背壓，唔掉頁）。
#if !NC_LVGL_FULL_MODE
        if (s_page_dirty && s_started && s_ui_pending) {
            // 起始頁未 build：呢一幀只係 LVGL 預設空 screen 的首次 render
            // （用嚟配置 draw buffer）。千萬唔好交落屏；清 dirty，保留
            // s_force_full_band（build_page 後第一張正式頁會 full flush）。
            portENTER_CRITICAL(&s_band_mux);
            s_page_dirty = false;
            s_dirty_x1 = (int32_t)nc_tft_view_width();
            s_dirty_y1 = (int32_t)nc_tft_view_height();
            s_dirty_x2 = -1; s_dirty_y2 = -1;
            portEXIT_CRITICAL(&s_band_mux);
        } else if (s_page_dirty && s_started) {
            const int32_t vw = (int32_t)nc_tft_view_width();
            const int32_t vh = (int32_t)nc_tft_view_height();
            const int si = page_claim_slot();
            if (si >= 0) {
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
                uint8_t *dst = s_slot_buf[si];
                for (int32_t row = 0; row < rh; row++) {
                    memcpy(dst + (size_t)row * dst_stride,
                           s_page_frame + (size_t)(y1 + row) * src_stride + (size_t)x1 * 2u,
                           dst_stride);
                }
                page_fill_job(&s_job[si], si, (uint16_t)x1, (uint16_t)y1,
                              (uint16_t)rw, (uint16_t)rh);
                (void)page_send(&s_job[si]);
            }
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
        s_enc_on = nc_enc_drv_ready();
        if (s_enc_on) {
            int d = nc_enc_drv_take_ui_delta();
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
            if (nc_enc_drv_take_home()) {
                (void)nc_ui_home();       // 長按返回鍵 = 回 Home（經 nctx 0x1401）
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
        int32_t due = (int32_t)(next - now);
        // 保險 2（absurd wait clamp）：正常一個 period 最多等 DISP_PERIOD_MS；
        // 凡 due 超過一個 period（時間跳、wrap 對唔上、next 怪值）都唔准
        // vTaskDelay 幾百萬 ms → 放棄 catch-up，下圈由 now 重新對時。
        if (due > (int32_t)DISP_PERIOD_MS) {
            ESP_LOGW(TAG, "display：不正常 due=%ld ms → 重設 next（now=%u）",
                     (long)due, (unsigned)now);
            next = now;
            due = 0;
        }
        if (due > 0) {
            vTaskDelay(pdMS_TO_TICKS(due));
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

// ── 試作：synthetic full-page stress（lab 0xF0A1 用）──────────────────
// 唔經 LVGL rebuild，直接由現有 page slots 送 N 張 320×240 全頁，量 render pipeline。
// 目的：UI scroll 工作負載太輕（LVGL rebuild 本身係瓶頸），睇唔到拆分效益。
size_t nc_display_bench_json(int count, char *out, size_t cap)
{
    if (out == NULL || cap == 0) {
        return 0;
    }
    if (!s_started || count <= 0 || count > 4000) {
        return (size_t)snprintf(out, cap, "{\"ok\":0,\"err\":\"not_started_or_count\"}");
    }
    const uint16_t vw = nc_tft_view_width();
    const uint16_t vh = nc_tft_view_height();
    const uint32_t bytes = (uint32_t)vw * (uint32_t)vh * 2u;
    uint8_t *src = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (src == NULL) {
        return (size_t)snprintf(out, cap, "{\"ok\":0,\"err\":\"nomem\"}");
    }
    uint16_t *px16 = (uint16_t *)src;
    for (uint32_t i = 0; i < bytes / 2u; i++) {
        px16[i] = (uint16_t)((i & 1u) ? 0xF800u : 0x001Fu);   // 紅／藍幼條
    }
    const uint32_t p0 = s_pages_done;
    const uint64_t st0 = s_stage_us_sum;
    const uint64_t ou0 = s_out_us_sum;
    const uint32_t drop0 = s_page_drops;
    const uint32_t fail0 = s_flush_fail;
    const int64_t t0 = esp_timer_get_time();
    int sent = 0;
    for (int i = 0; i < count; i++) {
        int si = -1;
        for (int tries = 0; tries < 300; tries++) {
            si = page_claim_slot();
            if (si >= 0) break;
            if (s_job_done != NULL) {
                (void)xSemaphoreTake(s_job_done, pdMS_TO_TICKS(100));
            } else {
                vTaskDelay(pdMS_TO_TICKS(1));
            }
        }
        if (si < 0) break;
        memcpy(s_slot_buf[si], src, bytes);
        page_fill_job(&s_job[si], si, 0, 0, vw, vh);
        if (!page_send(&s_job[si])) break;
        sent++;
    }
    const int64_t t_enq = esp_timer_get_time();
    (void)page_drain(3000);
    const int64_t t_end = esp_timer_get_time();
    heap_caps_free(src);
    const uint32_t done = s_pages_done - p0;
    const uint32_t drops = s_page_drops - drop0;
    const uint32_t fails = s_flush_fail - fail0;
    const uint64_t wall_us = (uint64_t)(t_end - t0);
    const uint64_t enq_us = (uint64_t)(t_enq - t0);
    const uint32_t st_avg = done ? (uint32_t)((s_stage_us_sum - st0) / done) : 0u;
    const uint32_t ou_avg = done ? (uint32_t)((s_out_us_sum - ou0) / done) : 0u;
    const int n = snprintf(out, cap,
        "{\"ok\":%d,\"requested\":%d,\"sent\":%d,\"done\":%u,\"drops\":%u,\"fail\":%u,"
        "\"wall_us\":%llu,\"enqueue_us\":%llu,\"pages_per_s\":%.1f,"
        "\"stage_avg_us\":%u,\"out_avg_us\":%u}",
        (sent == count && done == (uint32_t)sent && drops == 0 && fails == 0) ? 1 : 0,
        count, sent, (unsigned)done, (unsigned)drops, (unsigned)fails,
        (unsigned long long)wall_us, (unsigned long long)enq_us,
        wall_us ? (double)done * 1000000.0 / (double)wall_us : 0.0,
        (unsigned)st_avg, (unsigned)ou_avg);
    return (n > 0 && (size_t)n < cap) ? (size_t)n : 0;
}

// ── 生產者 ↔ render 的頁交接（S2）────────────────────────────────────────
// queue 傳 slot descriptor 指標；完成回執由 nc_display_page_done() 還格。
bool nc_display_page_take(nc_disp_job_t *out, uint32_t wait_ms)
{
    if (out == NULL || !s_started || s_job_q == NULL) {
        // 未開／已停：唔好令 render 的 lcd_out loop 空轉（佢每圈就叫一次）。
        vTaskDelay(pdMS_TO_TICKS(wait_ms > 0 ? wait_ms : 1));
        return false;
    }
    nc_disp_job_t *p = NULL;
    if (xQueueReceive(s_job_q, &p, pdMS_TO_TICKS(wait_ms)) != pdTRUE || p == NULL) {
        return false;
    }
    *out = *p;
    return true;
}

void nc_display_page_done(const nc_disp_job_t *job, bool ok,
                          uint32_t stage_us, uint32_t out_us)
{
    if (job == NULL || job->slot >= NC_DISP_PAGE_SLOTS) {
        return;
    }
    s_page_stage_us = stage_us;
    s_page_out_us = out_us;
    s_stage_us_sum += stage_us;
    s_out_us_sum += out_us;
    s_bytes_sum += job->bytes;
    s_pages_done++;
    {
        const int b = hist_bucket(job->bytes);
        portENTER_CRITICAL(&s_hist_mux);
        s_hist_n[b]++;
        s_hist_bytes[b] += job->bytes;
        s_hist_stage_us[b] += stage_us;
        s_hist_out_us[b] += out_us;
        portEXIT_CRITICAL(&s_hist_mux);
    }
    s_job_last = *job;
    if (ok) {
        s_page_cons++;
        s_out_frames++;
    } else {
        s_flush_fail++;
        if (s_flush_fail == 1u || (s_flush_fail % 100u) == 0u) {
            ESP_LOGE(TAG, "頁輸出失敗（fail=%u、seq=%u）", (unsigned)s_flush_fail,
                     (unsigned)job->seq);
        }
    }
    s_slot_busy[job->slot] = false;
    if (s_in_flight > 0) {
        s_in_flight--;
    }
    const uint32_t now = tick_ms();
    if ((now - s_fps_mark_ms) >= 1000u) {
        s_fps = (s_out_frames * 1000u) / (now - s_fps_mark_ms);
        s_out_frames = 0;
        s_fps_mark_ms = now;
    }
    if (s_job_done != NULL) {
        xSemaphoreGive(s_job_done);
    }
}

// ── 外部（player）frame：共用 page ring／queue，但 px 由 caller 持有（no copy）──
bool nc_display_external_submit(const uint8_t *px, uint16_t x, uint16_t y,
                                uint16_t w, uint16_t h, uint8_t fmt,
                                uint32_t timeout_ms)
{
    if (!s_started || s_job_q == NULL || px == NULL || w == 0 || h == 0) {
        return false;
    }
    if ((uint32_t)x + w > nc_tft_view_width() || (uint32_t)y + h > nc_tft_view_height()) {
        return false;
    }
    const uint32_t t0 = tick_ms();
    int si = -1;
    for (;;) {
        si = page_claim_slot();
        if (si >= 0) break;
        const uint32_t el = tick_ms() - t0;
        if (el >= timeout_ms || s_job_done == NULL) {
            return false;
        }
        (void)xSemaphoreTake(s_job_done, pdMS_TO_TICKS(timeout_ms - el));
    }
    nc_disp_job_t *j = &s_job[si];
    memset(j, 0, sizeof(*j));
    j->slot = (uint8_t)si;
    j->px = (uint8_t *)px;
    j->x = x; j->y = y; j->w = w; j->h = h;
    j->bytes = (uint32_t)w * (uint32_t)h * 2u;
    j->fmt = fmt;
    j->seq = ++s_job_seq;
    if (!page_send(j)) {
        return false;
    }
    return true;
}

bool nc_display_external_drain(uint32_t timeout_ms)
{
    return page_drain(timeout_ms);
}

void nc_display_pause(bool on)
{
    s_display_paused = on;
}

void nc_display_note_tick_gap(uint32_t gap_us)
{
    s_tick_gap_n++;
    s_tick_gap_sum_us += gap_us;
    if (gap_us > s_tick_gap_max_us) {
        s_tick_gap_max_us = gap_us;
    }
}

void nc_display_note_stages(const char *desc)
{
    if (desc == NULL) {
        desc = "";
    }
    snprintf(s_stage_desc, sizeof(s_stage_desc), "%s", desc);
}

int nc_display_take_brightness(void)
{
    const int b = s_bright_pending;
    if (b >= 0) {
        s_bright_pending = -1;
    }
    return b;
}

static const nc_task_loop_t s_loops[] = {
    {
        .name = "lvgl_loop",
        .fn = display_loop,
        // 2026-12-27：media page＋producer stage 之後 hwm 跌到 1460 B（4 度）；加 1 KB 保安全。
        .stack = 9216,
        .prio = 5,             // 唔搶解碼（8）／生產者（7）；反應夠快
        .core = NC_TASK_CORE_ANY,   // 由 tasks.json affinity 決定（同 pixel 一樣）
        .layer = 6,
        .period_ms = 0,        // loop 自己控節拍（LVGL 要穩定 5 ms）
        .watchdog = true,      // 系統級 TWDT：5s 冇 nc_task_beat() → panic/reboot
    },
};

static const nc_task_claim_t s_claims[] = {
    { .id = "display:tft", .exclusive = true },
};

static const nc_task_t s_task = {
    .name = "lvgl_task",
    .is_task = true,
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
    return nc_tft_draws();
}

uint32_t nc_display_pixels(void)
{
    return nc_tft_pixels();
}

// status 區塊（main.c 以 weak symbol 呼叫；OFF 的建置冇呢個 component）。
// 回傳完整 `"display":{...}` 字串（每個 status_put_* 自己寫 key）。
// `status pages`：頁大小直方圖（cumulative）。host 取兩次差額＝該窗口的
// 每種大小的頁數／bytes／stage／out 平均值。
size_t nc_display_pages_json(char *buf, size_t cap)
{
    if (buf == NULL || cap == 0) {
        return 0;
    }
    static const char *const names[NC_DISP_HIST_BUCKETS] = {
        "lt1k", "lt4k", "lt16k", "lt48k", "lt96k", "lt128k", "ge128k",
    };
    uint32_t n[NC_DISP_HIST_BUCKETS];
    uint64_t bytes[NC_DISP_HIST_BUCKETS];
    uint64_t stage[NC_DISP_HIST_BUCKETS];
    uint64_t out[NC_DISP_HIST_BUCKETS];
    portENTER_CRITICAL(&s_hist_mux);
    memcpy(n, s_hist_n, sizeof(n));
    memcpy(bytes, s_hist_bytes, sizeof(bytes));
    memcpy(stage, s_hist_stage_us, sizeof(stage));
    memcpy(out, s_hist_out_us, sizeof(out));
    portEXIT_CRITICAL(&s_hist_mux);
    int w = snprintf(buf, cap, "\"pages\":{");
    for (int i = 0; i < NC_DISP_HIST_BUCKETS; i++) {
        if (w < 0 || (size_t)w >= cap) {
            return 0;
        }
        const int k = snprintf(buf + w, cap - (size_t)w,
                               "%s\"%s\":[%lu,%llu,%llu,%llu]",
                               (i > 0) ? "," : "", names[i],
                               (unsigned long)n[i],
                               (unsigned long long)bytes[i],
                               (unsigned long long)stage[i],
                               (unsigned long long)out[i]);
        if (k < 0 || (size_t)k >= cap - (size_t)w) {
            return 0;
        }
        w += k;
    }
    if (w < 0 || (size_t)w >= cap) {
        return 0;
    }
    const int k = snprintf(buf + w, cap - (size_t)w, "}");
    return (k > 0 && (size_t)k < cap - (size_t)w) ? (size_t)(w + k) : 0;
}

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
    const uint32_t pages_done = s_pages_done;
    const uint32_t stage_avg_us = pages_done
        ? (uint32_t)(s_stage_us_sum / pages_done) : 0u;
    const uint32_t out_avg_us = pages_done
        ? (uint32_t)(s_out_us_sum / pages_done) : 0u;
    const uint32_t avg_bytes = pages_done
        ? (uint32_t)(s_bytes_sum / pages_done) : 0u;
    const uint32_t tick_gap_n = s_tick_gap_n;
    const uint32_t tick_gap_max_us = s_tick_gap_max_us;
    const uint32_t tick_gap_avg_us = tick_gap_n
        ? (uint32_t)(s_tick_gap_sum_us / tick_gap_n) : 0u;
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
        // input.src = 解碼來源（pcnt／sw）；cnt = PCNT 累計 count（sw 回 -1）；
        // phases = 實際生效倍率（sw 回 0）。edges 係「已 consume 的 count 總量」。
        "\"input\":{\"en\":%d,\"src\":\"%s\",\"cnt\":%d,\"phases\":%u,"
        "\"edges\":%u,\"rpos\":%u,\"rneg\":%u,\"presses\":%u,\"longs\":%u,\"virt\":%u,\"raw\":%d,\"pos\":%d},"
        "\"mode\":{\"steps\":%u,\"total\":%u,\"ms\":%u,\"elapsed_ms\":%u,\"total_ms\":%u,\"remaining_ms\":%u,\"on_end\":%u,\"state\":%u},"
        "\"pipe\":{\"en\":%d,\"slots\":%u,\"lines\":%u,\"stages\":\"%s\",\"payload\":%u,\"puts\":%u,\"cons\":%u,"
        "\"pages_done\":%u,\"drops\":%u,\"waits\":%u,\"fill\":%u,"
        "\"stage_us\":%u,\"out_us\":%u,\"stage_avg_us\":%u,\"out_avg_us\":%u,\"avg_bytes\":%u,"
        "\"wait_us\":%u,\"fail\":%u,"
        "\"tick_n\":%u,\"tick_gap_max_us\":%u,\"tick_gap_avg_us\":%u,\"prestaged\":%u,"
        "\"job\":{\"seq\":%u,\"x\":%u,\"y\":%u,\"w\":%u,\"h\":%u,\"bytes\":%u,\"ready\":%u}},"
        "\"ui\":{\"spec\":%d,\"src\":\"%s\",\"page\":\"%s\",\"theme\":\"%s\","
        "\"theme_mode\":\"%s\",\"font\":\"%s/%s\",\"pages\":%d,\"nav\":%d,"
        "\"history\":%d,\"scroll_y\":%d,\"focus\":%d,\"editing\":%d,\"focus_id\":\"%s\",\"widgets\":%d,"
        "\"espnow\":{\"ready\":%d,\"stage\":%d,\"err\":%d,\"enabled\":%d,\"ch\":%d,\"enc\":%d,\"peers\":%d,\"bound\":%d,\"target\":%u},"
        "\"bind\":%d,\"reloads\":%u,\"errors\":%u,\"events\":%u,"
        "\"selftest_pages\":%u,\"selftest_fails\":%u,\"selftest_left\":%u,"
        "\"selftest_themes\":%u,\"selftest_fonts\":%u,"
        "\"selftest_theme_left\":%u,\"selftest_font_left\":%u,"
        "\"lv_us\":%u,\"lv_avg_us\":%u,\"draw_us\":%u,\"lv_n\":%u,\"flush_n\":%u,\"it_us\":%u,\"adj_us\":%u,\"tick_us\":%u,\"it_avg_us\":%u,\"adj_avg_us\":%u,\"tick_avg_us\":%u,"
        "\"selftest_inputs\":%u,\"selftest_input_fails\":%u,\"selftest_input_left\":%u,"
        "\"selftest_sliders\":%u,\"selftest_slider_fails\":%u,\"selftest_slider_left\":%u}}",
        nc_tft_panel_id(), nc_tft_panel_src(),
        (unsigned)nc_tft_view_width(),
        (unsigned)nc_tft_view_height(), (unsigned)nc_tft_rotation(),
        (unsigned)nc_tft_madctl(), (unsigned)nc_tft_color_format(),
        nc_tft_qspi() ? 1u : 0u, (unsigned)s_fps,
        (unsigned)nc_tft_brightness(), nc_tft_pwm_backlight() ? 1 : 0,
        nc_display_osd_enabled() ? 1 : 0, (unsigned)nc_display_osd_updates(),
        (s_osd_tl != NULL && !lv_obj_is_hidden(s_osd_tl)) ? 1 : 0,
        (unsigned)nc_display_osd_generation(), (unsigned)s_osd_h,
        (unsigned)s_osd_soak_done, (unsigned)nc_display_osd_soak_left(),
        (unsigned)nc_tft_draws(), (unsigned)nc_tft_pixels(),
        (unsigned)nc_tft_fail(), (unsigned)s_flush_fail,
        s_enc_on ? 1 : 0,
        s_enc_on ? (nc_enc_drv_hw() ? "pcnt" : "sw") : "off",
        nc_enc_drv_counts(), (unsigned)nc_enc_drv_phases(),
        (unsigned)nc_enc_drv_edges(), (unsigned)nc_enc_drv_raw_pos(), (unsigned)nc_enc_drv_raw_neg(),
        (unsigned)nc_enc_drv_presses(), (unsigned)nc_enc_drv_longs(), (unsigned)nc_enc_drv_virtual(),
        nc_enc_drv_raw(), (int)nc_enc_drv_steps(),
        (unsigned)m_steps, (unsigned)m_total, (unsigned)m_ms,
        (unsigned)m_elapsed_ms, (unsigned)m_total_ms, (unsigned)m_remaining_ms,
        (unsigned)m_on_end, (unsigned)m_state,
        1, (unsigned)NC_DISP_PAGE_SLOTS, (unsigned)nc_tft_view_height(), s_stage_desc,
        (unsigned)(nc_tft_view_width() * nc_tft_view_height() * 2u),
        (unsigned)s_page_puts, (unsigned)s_page_cons, (unsigned)pages_done,
        (unsigned)s_page_drops, 0u, (unsigned)s_in_flight,
        (unsigned)s_page_stage_us, (unsigned)s_page_out_us,
        (unsigned)stage_avg_us, (unsigned)out_avg_us, (unsigned)avg_bytes,
        0u,
        (unsigned)s_flush_fail,
        (unsigned)tick_gap_n, (unsigned)tick_gap_max_us, (unsigned)tick_gap_avg_us,
        (unsigned)s_prestaged,
        (unsigned)s_job_last.seq, (unsigned)s_job_last.x, (unsigned)s_job_last.y,
        (unsigned)s_job_last.w, (unsigned)s_job_last.h, (unsigned)s_job_last.bytes,
        (unsigned)(s_in_flight > 0 ? 1u : 0u),
        s_ui_spec ? 1 : 0, s_ui_spec ? ust.src : "none",
        s_ui_spec ? ust.page_id : "-", s_ui_spec ? ust.theme : "-",
        s_ui_spec ? ust.theme_mode : "-",
        s_ui_spec ? ust.font_zh : "-", s_ui_spec ? ust.font_icon : "-",
        ust.pages, ust.nav, ust.history, nc_ui_scroll_y(),
        ust.focus, ust.editing ? 1 : 0, ust.focus_id,
        ust.widgets,
        nc4_espnow_ready() ? 1 : 0, nc4_espnow_stage(), nc4_espnow_last_error(),
        nc4_espnow_enabled() ? 1 : 0, nc4_espnow_channel(),
        nc4_espnow_encrypt_on() ? 1 : 0, nc4_espnow_peer_count(),
        nc4_espnow_bound_count(), (unsigned)nc4_espnow_target(),
        ust.bindings, (unsigned)ust.reloads, (unsigned)ust.errors,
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
