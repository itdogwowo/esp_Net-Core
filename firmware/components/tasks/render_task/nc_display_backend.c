// nc_display_backend.c — render_task 的 display backend（S2：2026-12-09）。
//
// 以前呢段住喺 lvgl_task（`nc_display_out_step()`）：lvgl_task 一邊畫 LVGL、一邊
// 建 stage 鏈、一邊 submit 面板。S2 之後分工係：
//
//   lvgl_task（生產者）  ──job／slot──►  render_task 的 lcd_out loop（本檔）
//     · LVGL 繪製＋UI                      · 面板／匯流排 boot
//     · page buffer（雙 slot）             · stage（2026-12-26：display-only 已搬去
//     · producer stage（nc_disp_pipeline）     lvgl_task page_send；帶 PRESTAGED flag
//     · 亮度請求（pending）                    嘅 job 呢度只 validate＋submit）
//                                          · nc_tft_submit（硬件）
//                                          · pixel path 仍用呢度舊 stage 鏈
//
// 好處：
//   · 同一條「輸出層只佔一個任務」邊界：LVGL 同 pixel 生產者對等；
//   · stage（~12 ms）同 SPI（~12 ms）分屬兩個任務，可以同 LVGL 下一頁重疊；
//   · 日後 RGB／async 只需換 backend，唔使掂 UI／LVGL。
//
// 硬件擁有權：只有 render_task 會 call nc_tft_*／spi／i80（lvgl_task 只讀 view size）。
#include "sdkconfig.h"

#if defined(NC_HAS_LCD) && NC_HAS_LCD

#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "nc_cfg.h"
#include "nc_disp_stage.h"
#include "nc_display_out.h"
#include "nc_display_settings.h"
#include "nc_tft.h"
#include "nc_tft_bus_i80.h"
#include "nc_tft_bus_spi.h"

#include "nc_display_backend.h"

static const char *TAG = "lcd_out";

typedef struct {
    uint8_t               kind;   // NC_TFT_LINK_SPI／NC_TFT_LINK_I80
    nc_tft_bus_spi_cfg_t  spi;
    nc_tft_bus_i80_cfg_t  i80;
    nc_tft_install_cfg_t  rc;
} panel_cfg_t;

static bool        s_booted;
static bool        s_first_frame_shown;   // 第一張正式 frame 完成前，背光保持 OFF
static void       *s_bus_ctx;
static uint8_t     s_bus_kind;

// stage 鏈（由 driver.json:TFT.pipeline 建；overlay 每頁由 job 帶入）
#define DISP_STAGES_MAX (NC_CFG_DISP_STAGES_MAX + 1)
static nc_disp_stage_t  s_stage_pool[DISP_STAGES_MAX];
static nc_disp_stage_t *s_stages[DISP_STAGES_MAX];
static uint8_t          s_n_stages;
static nc_disp_stage_t  s_overlay;
static char             s_stage_desc[96];
static uint16_t         s_view_w, s_view_h;

// ───────────────────────────── 配置 → bus 形狀 ─────────────────────────────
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

    if (out->kind == NC_TFT_LINK_I80) {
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
                             const nc_tft_bus_ops_t **ops, void **ctx)
{
    if (cfg->kind == NC_TFT_LINK_I80) {
        return nc_tft_bus_i80_install(&cfg->i80, ops, ctx);
    }
    return nc_tft_bus_spi_install(&cfg->spi, ops, ctx);
}

static void bus_uninstall(uint8_t kind, void *ctx)
{
    if (ctx == NULL) {
        return;
    }
    if (kind == NC_TFT_LINK_I80) {
        nc_tft_bus_i80_uninstall(ctx);
    } else {
        nc_tft_bus_spi_uninstall(ctx);
    }
}

// ───────────────────────────── stage 鏈 ─────────────────────────────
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
static void build_stage_chain(const nc_devices_cfg_t *dv, uint16_t sw, uint16_t sh)
{
    s_n_stages = 0;
    s_stage_desc[0] = '\0';
    s_view_w = sw;
    s_view_h = sh;
    const nc_disp_fmt_t panel_fmt = (nc_disp_fmt_t)nc_tft_color_format();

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
        nc_disp_stage_overlay(&s_overlay, NULL, 0, 0, 0, 0, NC_DISP_FMT_RGB565_LE, 0);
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
    // overlay 永遠喺鏈尾（alpha 0 = no-op）；每頁由 job 帶入 OSD layer。
    nc_disp_stage_overlay(&s_overlay, NULL, 0, 0, 0, 0, NC_DISP_FMT_RGB565_LE, 0);
    snprintf(s_stage_desc + strlen(s_stage_desc),
             sizeof(s_stage_desc) - strlen(s_stage_desc), ",overlay");
}

// ───────────────────────────── boot／step ─────────────────────────────
esp_err_t nc_display_backend_boot(void)
{
    if (s_booted) {
        return ESP_OK;
    }
    panel_cfg_t pcfg;
    esp_err_t e = panel_cfg_from_config(&pcfg);
    if (e != ESP_OK) {
        return e;
    }
    const nc_tft_bus_ops_t *bus = NULL;
    void *bus_ctx = NULL;
    e = bus_install(&pcfg, &bus, &bus_ctx);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "%s backend install 失敗：%s",
                 pcfg.kind == NC_TFT_LINK_I80 ? "I80" : "SPI", esp_err_to_name(e));
        return e;
    }
    pcfg.rc.bus = bus;
    e = nc_tft_install(&pcfg.rc);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "渲染器 install 失敗：%s", esp_err_to_name(e));
        bus_uninstall(pcfg.kind, bus_ctx);
        return e;
    }
    // 背光亮度：config 預設 → NVS 持久值（有就覆蓋）；要喺 init 前套。
    // 亮度偏好（NVS）仍然由 lvgl_task 管；呢度只係喺 render 上下文叫佢初始化硬件。
    {
        const nc_devices_cfg_t *dev = nc_cfg_devices();
        const uint8_t dflt = (dev != NULL && dev->tft.present) ? dev->tft.brightness : 100;
        (void)nc_display_settings_init(dflt);
    }
    e = nc_tft_init();
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "面板 init／黑色首幀失敗：%s（%s）", esp_err_to_name(e),
                 nc_tft_last_err());
        nc_tft_uninstall();
        bus_uninstall(pcfg.kind, bus_ctx);
        return e;
    }
    // 用家定案（2026-12-20）：PWM／背光要等第一張正式 UI frame 準備好先開，
    // 唔可以 init 完就開住背光等 UI。nc_tft_init 寫完黑幀後仍然保持 OFF；
    // lcd_out loop 第一頁成功 submit 後才會 call first_frame_done()。
    s_first_frame_shown = false;
    s_bus_ctx = bus_ctx;
    s_bus_kind = pcfg.kind;
    s_booted = true;
    build_stage_chain(nc_cfg_devices(), nc_tft_view_width(), nc_tft_view_height());
    nc_display_note_stages(s_stage_desc);      // status 由生產者印
    ESP_LOGI(TAG, "面板通道就緒（%s；stage %u：%s；boot 由 render 發起）",
             (pcfg.kind == NC_TFT_LINK_I80) ? "I80" : "SPI",
             (unsigned)s_n_stages, s_stage_desc);
    return ESP_OK;
}

void nc_display_backend_teardown(void)
{
    if (!s_booted) {
        return;
    }
    nc_tft_uninstall();
    bus_uninstall(s_bus_kind, s_bus_ctx);
    s_bus_ctx = NULL;
    s_booted = false;
    s_first_frame_shown = false;
}

bool nc_display_stage_apply(nc_disp_frame_t *bf, const nc_disp_job_t *job,
                            uint8_t *payload)
{
    if (bf == NULL || job == NULL || payload == NULL) {
        return false;
    }
    bool ok = true;
    for (uint8_t i = 0; i < s_n_stages; i++) {
        if (!nc_disp_stage_run(s_stages[i], bf, payload)) {
            ok = false;
            break;
        }
    }
    if (ok) {
        // OSD overlay：每頁由 job 帶入（band 只會掃到自己範圍）。
        nc_disp_stage_overlay(&s_overlay, job->ov_src, job->ov_w, job->ov_h,
                              job->ov_x, job->ov_y, (nc_disp_fmt_t)job->ov_fmt,
                              job->ov_alpha);
        ok = nc_disp_stage_run(&s_overlay, bf, payload);
    }
    return ok;
}

bool nc_display_backend_stage(uint32_t wait_ms, nc_disp_stage_out_t *out)
{
    if (out == NULL) {
        return false;
    }
    if (!s_booted) {
        vTaskDelay(pdMS_TO_TICKS(wait_ms > 0 ? wait_ms : 1));
        return false;
    }
    const int bright = nc_display_take_brightness();
    if (bright >= 0) {
        (void)nc_tft_set_brightness((uint8_t)bright);
    }

    nc_disp_job_t job;
    if (!nc_display_page_take(&job, wait_ms)) {
        return false;
    }
    if (job.px == NULL || job.w == 0 || job.h == 0 ||
        job.bytes != (uint32_t)job.w * (uint32_t)job.h * 2u) {
        ESP_LOGE(TAG, "job 幾何唔一致（%ux%u、%u B、seq=%u）",
                 (unsigned)job.w, (unsigned)job.h, (unsigned)job.bytes,
                 (unsigned)job.seq);
        nc_display_page_done(&job, false, 0, 0);
        return false;
    }

    // 2026-12-26：display-only 生產者已經做咗 stage（flag）→ render 只 validate＋forward。
    // Pixel path／舊 callers 冇 flag → 照舊行下面 stage 鏈。
    if (job.flags & NC_DISP_JOB_PRESTAGED) {
        *out = (nc_disp_stage_out_t){
            .job = job,
            .fmt = job.fmt,
            .stage_us = job.prep_us,
        };
        return true;
    }

    const int64_t st0 = esp_timer_get_time();
    nc_disp_frame_t bf = {
        .x = job.x,
        .y = job.y,
        .w = job.w,
        .h = job.h,
        .stride = (uint16_t)(job.w * 2u),
        .fmt = job.fmt,
        .bytes = job.bytes,
        .seq = job.seq,
    };
    bool ok = true;
    for (uint8_t i = 0; i < s_n_stages; i++) {
        if (!nc_disp_stage_run(s_stages[i], &bf, job.px)) {
            ok = false;
            break;
        }
    }
    if (ok) {
        nc_disp_stage_overlay(&s_overlay, job.ov_src, job.ov_w, job.ov_h,
                              job.ov_x, job.ov_y, (nc_disp_fmt_t)job.ov_fmt,
                              job.ov_alpha);
        ok = nc_disp_stage_run(&s_overlay, &bf, job.px);
    }
    if (!ok) {
        nc_display_page_done(&job, false, (uint32_t)(esp_timer_get_time() - st0), 0);
        return false;
    }
    *out = (nc_disp_stage_out_t){
        .job = job,
        .fmt = bf.fmt,
        .stage_us = (uint32_t)(esp_timer_get_time() - st0),
    };
    return true;
}

bool nc_display_backend_submit(const nc_disp_stage_out_t *in, uint32_t *out_us)
{
    if (in == NULL) {
        return false;
    }
    const int64_t tx0 = esp_timer_get_time();
    const nc_tft_frame_t rf = {
        .pixels = in->job.px,
        .x = in->job.x,
        .y = in->job.y,
        .w = in->job.w,
        .h = in->job.h,
        .format = in->fmt,
    };
    const esp_err_t se = nc_tft_submit(&rf);
    if (out_us != NULL) {
        *out_us = (uint32_t)(esp_timer_get_time() - tx0);
    }
    if (se != ESP_OK) {
        static bool s_once;
        if (!s_once) {
            s_once = true;
            ESP_LOGE(TAG, "submit 失敗 %s：w=%u h=%u fmt=%u（panel fmt=%u）",
                     esp_err_to_name(se), (unsigned)rf.w, (unsigned)rf.h,
                     (unsigned)rf.format, (unsigned)nc_tft_color_format());
        }
        return false;
    }
    return true;
}

bool nc_display_backend_step(uint32_t wait_ms)
{
    if (!s_booted) {
        vTaskDelay(pdMS_TO_TICKS(wait_ms > 0 ? wait_ms : 1));
        return false;
    }
    // 亮度請求（生產者排、render 上下文套用——硬件只可以由呢個任務掂）。
    const int bright = nc_display_take_brightness();
    if (bright >= 0) {
        (void)nc_tft_set_brightness((uint8_t)bright);
    }

    nc_disp_job_t job;
    if (!nc_display_page_take(&job, wait_ms)) {
        return false;
    }
    if (job.px == NULL || job.w == 0 || job.h == 0 ||
        job.bytes != (uint32_t)job.w * (uint32_t)job.h * 2u) {
        ESP_LOGE(TAG, "job 幾何唔一致（%ux%u、%u B、seq=%u）",
                 (unsigned)job.w, (unsigned)job.h, (unsigned)job.bytes,
                 (unsigned)job.seq);
        nc_display_page_done(&job, false, 0, 0);
        return true;
    }

    const int64_t st0 = esp_timer_get_time();
    nc_disp_frame_t bf = {
        .x = job.x,
        .y = job.y,
        .w = job.w,
        .h = job.h,
        .stride = (uint16_t)(job.w * 2u),
        .fmt = job.fmt,
        .bytes = job.bytes,
        .seq = job.seq,
    };
    bool ok = true;
    uint32_t stage_us;
    if (job.flags & NC_DISP_JOB_PRESTAGED) {
        // producer 已 stage（display-only serial mode）；render 只 submit。
        bf.fmt = job.fmt;
        stage_us = job.prep_us;
    } else {
        for (uint8_t i = 0; i < s_n_stages; i++) {
            if (!nc_disp_stage_run(s_stages[i], &bf, job.px)) {
                ok = false;
                break;
            }
        }
        if (ok) {
            // OSD overlay：每頁由 job 帶入（唔使跨任務共用 stage 參數）。
            nc_disp_stage_overlay(&s_overlay, job.ov_src, job.ov_w, job.ov_h,
                                  job.ov_x, job.ov_y, (nc_disp_fmt_t)job.ov_fmt,
                                  job.ov_alpha);
            ok = nc_disp_stage_run(&s_overlay, &bf, job.px);
        }
        stage_us = (uint32_t)(esp_timer_get_time() - st0);
    }

    const int64_t tx0 = esp_timer_get_time();
    if (ok) {
        const nc_tft_frame_t rf = {
            .pixels = job.px,
            .x = job.x,
            .y = job.y,
            .w = job.w,
            .h = job.h,
            .format = bf.fmt,
        };
        const esp_err_t se = nc_tft_submit(&rf);
        if (se != ESP_OK) {
            static bool s_once;
            if (!s_once) {
                s_once = true;
                ESP_LOGE(TAG, "submit 失敗 %s：w=%u h=%u fmt=%u（panel fmt=%u）",
                         esp_err_to_name(se), (unsigned)rf.w, (unsigned)rf.h,
                         (unsigned)rf.format, (unsigned)nc_tft_color_format());
            }
            ok = false;
        }
    }
    const uint32_t out_us = (uint32_t)(esp_timer_get_time() - tx0);
    nc_display_page_done(&job, ok, stage_us, out_us);
    if (ok) {
        nc_display_backend_first_frame_done(job.seq);
    }
    return true;
}

void nc_display_backend_first_frame_done(uint32_t seq)
{
    if (!s_booted || s_first_frame_shown) {
        return;
    }
    s_first_frame_shown = true;
    const esp_err_t e = nc_tft_backlight(true);
    if (e == ESP_ERR_NOT_SUPPORTED) {
        ESP_LOGI(TAG, "第一張正式 frame 完成（seq=%u）；面板無背光 control", (unsigned)seq);
        return;
    }
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "第一張正式 frame 完成（seq=%u），但開背光失敗：%s",
                 (unsigned)seq, esp_err_to_name(e));
        return;
    }
    ESP_LOGI(TAG, "第一張正式 frame 完成（seq=%u）→ 開背光", (unsigned)seq);
}

#endif  // NC_HAS_LCD
