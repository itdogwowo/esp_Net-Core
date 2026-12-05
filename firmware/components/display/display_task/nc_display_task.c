// nc_display_task.c — 顯示任務：display_renderer（面板）＋ LVGL（UI 引擎）。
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
#include "nc_disp_pipeline.h"
#include "nc_disp_stage.h"
#include "nc_render_i80.h"
#include "nc_render_spi.h"
#include "nc_renderer.h"
#include "nc_ui_demo.h"
#include "nc_ui_data.h"
#include "nc_ui_spec.h"

static const char *TAG = "display";

#define DISP_LINES      20          // partial buffer 行數（320×20×2 = 12.8 KB；留位給 tile 環）
#define DISP_PIPE_SLOTS 3           // tile 環格數
#define DISP_PIPE_TIMEOUT_MS 200u   // 生產者等空格的 deadline（ms）
#define DISP_PERIOD_MS  5           // LVGL timer handler 節拍

static lv_display_t *s_disp;
static uint8_t      *s_buf1;
static uint8_t      *s_buf2;
static uint32_t      s_flush_fail;
static uint32_t      s_flush_calls;
static uint32_t      s_fps;
static bool          s_started;
static bool          s_ui_spec;
static void         *s_bus_ctx;
static uint8_t       s_bus_kind;   // NC_TFT_BUS_SPI／NC_TFT_BUS_I80

// 緩衝管線（LVGL flush → ring → stage → renderer submit）
static nc_disp_pipeline_t *s_pipe;
static bool          s_pipe_on;
static uint16_t      s_pipe_max_w;
static uint16_t      s_pipe_max_h;
static uint32_t      s_pipe_seq;      // 消費者已處理 seq
static uint32_t      s_pipe_fail;     // stage／submit 失敗次數
static uint32_t      s_out_frames;    // 這一秒輸出格數（計 fps）
static uint32_t      s_fps_mark_ms;
static nc_disp_stage_t  s_stage_fmt;
static nc_disp_stage_t  s_stage_bright;
static nc_disp_stage_t *const s_stages[] = { &s_stage_fmt, &s_stage_bright };

static uint32_t tick_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

// LVGL partial mode：draw buf 已按 area 重排（stride = area 寬），所以可以線性 copy。
static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    const int32_t w = lv_area_get_width(area);
    const int32_t h = lv_area_get_height(area);
    if (w <= 0 || h <= 0) {
        lv_display_flush_ready(disp);
        return;
    }
    const uint32_t bytes = (uint32_t)w * (uint32_t)h * 2u;
    s_flush_calls++;

    if (s_pipe_on) {
        if (w > s_pipe_max_w || h > s_pipe_max_h) {
            s_pipe_fail++;
            ESP_LOGE(TAG, "flush tile %ldx%ld 超出環上限 %ux%u", (long)w, (long)h,
                     (unsigned)s_pipe_max_w, (unsigned)s_pipe_max_h);
            lv_display_flush_ready(disp);
            return;
        }
        nc_disp_frame_t *f = nc_disp_pipeline_begin(s_pipe, DISP_PIPE_TIMEOUT_MS);
        if (f == NULL) {
            s_pipe_fail++;
            if (s_pipe_fail == 1 || (s_pipe_fail % 100u) == 0) {
                ESP_LOGE(TAG, "顯示環滿：tile copy 等唔到空格（fail=%u）",
                         (unsigned)s_pipe_fail);
            }
            lv_display_flush_ready(disp);
            return;
        }
        uint8_t *dst = nc_disp_pipeline_payload(s_pipe, f);
        f->ts_us = (uint32_t)esp_timer_get_time();
        f->x = (uint16_t)area->x1;
        f->y = (uint16_t)area->y1;
        f->w = (uint16_t)w;
        f->h = (uint16_t)h;
        f->stride = (uint16_t)(w * 2);
        f->fmt = NC_DISP_FMT_RGB565_LE;
        f->bytes = bytes;
        if (dst == NULL) {
            nc_disp_pipeline_abort(s_pipe);
            s_pipe_fail++;
        } else {
            memcpy(dst, px_map, bytes);     // 只 copy，唔出 panel
            nc_disp_pipeline_commit(s_pipe);
        }
        lv_display_flush_ready(disp);
        return;
    }

    // 冇環（配置失敗）→ 明示 fallback：同一 stage 鏈喺 LVGL buffer 上跑完同步送。
    nc_disp_frame_t f;
    memset(&f, 0, sizeof(f));
    f.x = (uint16_t)area->x1;
    f.y = (uint16_t)area->y1;
    f.w = (uint16_t)w;
    f.h = (uint16_t)h;
    f.stride = (uint16_t)(w * 2);
    f.fmt = NC_DISP_FMT_RGB565_LE;
    f.bytes = bytes;
    bool ok = true;
    for (size_t i = 0; i < sizeof(s_stages) / sizeof(s_stages[0]); i++) {
        if (!nc_disp_stage_run(s_stages[i], &f, px_map)) {
            ok = false;
            break;
        }
    }
    if (ok) {
        nc_renderer_frame_t rf = {
            .pixels = px_map, .x = f.x, .y = f.y, .w = f.w, .h = f.h, .format = f.fmt,
        };
        if (nc_renderer_submit(&rf) != ESP_OK) {
            s_flush_fail++;
        }
    } else {
        s_flush_fail++;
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

    // ── 顯示緩衝管線（tile ring → stage → renderer）──
    nc_disp_stage_fmt(&s_stage_fmt, (nc_disp_fmt_t)nc_renderer_color_format());
    nc_disp_stage_brightness(&s_stage_bright, 100);   // 100% = no-op；之後由 config 改
    nc_disp_pipeline_cfg_t pipe_cfg = {
        .max_w = w,
        .max_h = DISP_LINES,
        .slots = DISP_PIPE_SLOTS,
        .stages = s_stages,
        .n_stages = (uint8_t)(sizeof(s_stages) / sizeof(s_stages[0])),
        .producer_timeout_ms = DISP_PIPE_TIMEOUT_MS,
    };
    s_pipe = nc_disp_pipeline_create(&pipe_cfg);
    if (s_pipe == NULL) {
        ESP_LOGE(TAG, "緩衝管線建立失敗 → fallback 同步直送（status pipe.en=0；明示）");
        s_pipe_on = false;
        s_pipe_fail++;
    } else {
        s_pipe_on = true;
        s_pipe_max_w = w;
        s_pipe_max_h = DISP_LINES;
        s_pipe_seq = 0;
        s_pipe_fail = 0;
        s_out_frames = 0;
        s_fps_mark_ms = tick_ms();
    }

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
    ESP_LOGI(TAG,
             "顯示就緒：panel %s（%s）%ux%u、LVGL partial %u 行／%u B、"
             "緩衝管線 %s（%u 格、stage %u）",
             nc_renderer_panel_id(), nc_renderer_panel_src(), (unsigned)w, (unsigned)h,
             (unsigned)DISP_LINES, (unsigned)buf_bytes, s_pipe_on ? "on" : "off",
             (unsigned)DISP_PIPE_SLOTS, (unsigned)(sizeof(s_stages) / sizeof(s_stages[0])));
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
    if (s_pipe != NULL) {
        nc_disp_pipeline_destroy(s_pipe);
        s_pipe = NULL;
    }
    s_pipe_on = false;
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

// 輸出 loop：消費 tile 環 → stage 鏈 → renderer submit（renderer 只認 buffer）。
static void display_out_loop(void *arg)
{
    (void)arg;
    if (s_pipe != NULL) {
        nc_disp_pipeline_set_consumer(s_pipe, xTaskGetCurrentTaskHandle());
    }
    while (!nc_task_exit_requested()) {
        if (!s_started || !s_pipe_on || s_pipe == NULL) {
            vTaskDelay(pdMS_TO_TICKS(10));
            nc_task_beat();
            continue;
        }
        uint8_t *px = NULL;
        nc_disp_frame_t *f = nc_disp_pipeline_next(s_pipe, s_pipe_seq, &px);
        if (f == NULL) {
            // commit 會 notify；冇通知就 5 ms 後再 check（啟動初期／漏通知安全網）
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(5));
            nc_task_beat();
            continue;
        }
        const int64_t t0 = esp_timer_get_time();
        bool ok = nc_disp_pipeline_run_stages(s_pipe, f, px);
        if (ok) {
            nc_renderer_frame_t rf = {
                .pixels = px, .x = f->x, .y = f->y, .w = f->w, .h = f->h,
                .format = f->fmt,
            };
            if (nc_renderer_submit(&rf) != ESP_OK) {
                s_flush_fail++;
                ok = false;
            }
        }
        if (!ok) {
            s_pipe_fail++;
            if (s_pipe_fail == 1 || (s_pipe_fail % 100u) == 0) {
                ESP_LOGE(TAG, "輸出 stage／submit 失敗（fail=%u）", (unsigned)s_pipe_fail);
            }
        }
        nc_disp_pipeline_note_out(s_pipe, (uint32_t)(esp_timer_get_time() - t0));
        nc_disp_pipeline_release(s_pipe, f->seq);
        s_pipe_seq = f->seq;
        s_out_frames++;

        const uint32_t now = tick_ms();
        if ((now - s_fps_mark_ms) >= 1000u) {
            s_fps = (s_out_frames * 1000u) / (now - s_fps_mark_ms);
            s_out_frames = 0;
            s_fps_mark_ms = now;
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
    {
        .name = "display_out",
        .fn = display_out_loop,
        .stack = 4096,
        .prio = 6,             // 比 UI loop 高少少：buffer 到手就快啲送去 panel
        .core = NC_TASK_CORE_ANY,
        .layer = 6,
        .period_ms = 0,        // 阻塞等 notify（有 5 ms 安全網）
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
    nc_disp_pipeline_stat_t pst;
    memset(&pst, 0, sizeof(pst));
    if (s_pipe != NULL) {
        nc_disp_pipeline_stats(s_pipe, &pst);
    }
    const int n = snprintf(
        buf, cap,
        "\"display\":{\"en\":1,\"panel\":\"%s\",\"src\":\"%s\",\"w\":%u,\"h\":%u,"
        "\"rot\":%u,\"madctl\":%u,\"fmt\":%u,\"qspi\":%u,\"fps\":%u,"
        "\"draws\":%u,\"px\":%u,\"fail\":%u,\"flush_fail\":%u,"
        "\"pipe\":{\"en\":%d,\"slots\":%u,\"payload\":%u,\"puts\":%u,\"cons\":%u,"
        "\"drops\":%u,\"waits\":%u,\"fill\":%u,\"stage_us\":%u,\"out_us\":%u,"
        "\"fail\":%u},"
        "\"ui\":{\"spec\":%d,\"src\":\"%s\",\"page\":\"%s\",\"widgets\":%d,"
        "\"bind\":%d,\"reloads\":%u,\"errors\":%u,\"events\":%u}}",
        nc_renderer_panel_id(), nc_renderer_panel_src(),
        (unsigned)nc_renderer_view_width(),
        (unsigned)nc_renderer_view_height(), (unsigned)nc_renderer_rotation(),
        (unsigned)nc_renderer_madctl(), (unsigned)nc_renderer_color_format(),
        nc_renderer_qspi() ? 1u : 0u, (unsigned)s_fps,
        (unsigned)nc_renderer_draws(), (unsigned)nc_renderer_pixels(),
        (unsigned)nc_renderer_fail(), (unsigned)s_flush_fail,
        s_pipe_on ? 1 : 0, (unsigned)pst.slots, (unsigned)pst.payload_bytes,
        (unsigned)pst.puts, (unsigned)pst.cons, (unsigned)pst.drops,
        (unsigned)pst.waits, (unsigned)pst.fill, (unsigned)pst.stage_avg_us,
        (unsigned)pst.out_avg_us, (unsigned)s_pipe_fail,
        s_ui_spec ? 1 : 0, s_ui_spec ? ust.src : "none",
        s_ui_spec ? ust.page_id : "-",
        ust.widgets, ust.bindings, (unsigned)ust.reloads, (unsigned)ust.errors,
        (unsigned)nc_ui_data_events());
    return (n > 0 && (size_t)n < cap) ? (size_t)n : 0;
}
