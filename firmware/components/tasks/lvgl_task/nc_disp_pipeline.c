// nc_disp_pipeline.c — display-only 生產者 stage 鏈（2026-12-26 由 render 搬出）。
// 邏輯同 nc_display_backend.c 嘅 stage build／apply 一樣；render 收到
// NC_DISP_JOB_PRESTAGED flag 就唔再跑 stage。Pixel path 仍沿用 backend 舊 stage。
#include "sdkconfig.h"

#include "nc_disp_pipeline.h"

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "nc_cfg.h"
#include "nc_disp_stage.h"
#include "nc_tft.h"

static const char *TAG = "disp_pipe";

#define PIPE_STAGES_MAX (NC_CFG_DISP_STAGES_MAX + 1)
// PSRAM（2026-12-26）：stage pool 同 backend 個 pool 重覆；擺 static BSS 會硬食
// ~3 KB internal heap（boot heap 4619→1559）→ 改 PSRAM heap。
static nc_disp_stage_t *s_stage_pool;
static nc_disp_stage_t *s_stages[PIPE_STAGES_MAX];
static uint8_t          s_n_stages;
static nc_disp_stage_t *s_overlay;
static char             s_desc[96];
static bool             s_ready;
static SemaphoreHandle_t s_lock;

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

static void desc_add(uint8_t kind)
{
    size_t used = strlen(s_desc);
    if (used > 0 && used + 1 < sizeof(s_desc)) {
        s_desc[used++] = ',';
        s_desc[used] = '\0';
    }
    const char *nm = stage_kind_name(kind);
    const size_t room = sizeof(s_desc) - used - 1;
    if (room > 0) {
        strncat(s_desc, nm, room);
    }
}

static void build_chain(const nc_devices_cfg_t *dv, uint16_t sw, uint16_t sh)
{
    s_n_stages = 0;
    s_desc[0] = '\0';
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
        snprintf(s_desc, sizeof(s_desc), "fmt,brightness,overlay");
        nc_disp_stage_overlay(s_overlay, NULL, 0, 0, 0, 0, NC_DISP_FMT_RGB565_LE, 0);
        return;
    }

    const uint8_t want = dv->tft.pipeline.n_stages;
    for (uint8_t i = 0; i < want && s_n_stages < NC_CFG_DISP_STAGES_MAX; i++) {
        const nc_cfg_disp_stage_t *c = &dv->tft.pipeline.stages[i];
        nc_disp_stage_t *st = &s_stage_pool[s_n_stages];
        switch (c->kind) {
        case NC_DISP_STAGE_FMT: nc_disp_stage_fmt(st, panel_fmt); break;
        case NC_DISP_STAGE_BRIGHTNESS: nc_disp_stage_brightness(st, c->a); break;
        case NC_DISP_STAGE_GAMMA: nc_disp_stage_gamma(st, c->a, c->b); break;
        case NC_DISP_STAGE_CONTRAST: nc_disp_stage_contrast(st, c->a); break;
        case NC_DISP_STAGE_GAIN: nc_disp_stage_gain(st, c->a, c->b, c->c); break;
        case NC_DISP_STAGE_POSTERIZE: nc_disp_stage_posterize(st, c->a); break;
        case NC_DISP_STAGE_INVERT: nc_disp_stage_invert(st); break;
        case NC_DISP_STAGE_FILL: nc_disp_stage_fill(st, c->color); break;
        case NC_DISP_STAGE_BORDER: nc_disp_stage_border(st, c->color, c->a, sw, sh); break;
        case NC_DISP_STAGE_CHECKSUM: nc_disp_stage_checksum(st); break;
        default: continue;
        }
        desc_add(c->kind);
        s_stages[s_n_stages++] = st;
    }
    if (s_n_stages == 0) {
        ESP_LOGE(TAG, "TFT.pipeline stage 全部無效 → 用預設");
        nc_disp_stage_fmt(&s_stage_pool[0], panel_fmt);
        s_stages[0] = &s_stage_pool[0];
        nc_disp_stage_brightness(&s_stage_pool[1], 100);
        s_stages[1] = &s_stage_pool[1];
        s_n_stages = 2;
        snprintf(s_desc, sizeof(s_desc), "fmt,brightness");
    }
    nc_disp_stage_overlay(s_overlay, NULL, 0, 0, 0, 0, NC_DISP_FMT_RGB565_LE, 0);
    snprintf(s_desc + strlen(s_desc), sizeof(s_desc) - strlen(s_desc), ",overlay");
}

void nc_disp_pipeline_init(void)
{
    if (s_lock == NULL) {
        s_lock = xSemaphoreCreateMutex();
    }
    if (s_stage_pool == NULL) {
        s_stage_pool = heap_caps_calloc(PIPE_STAGES_MAX, sizeof(*s_stage_pool),
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (s_overlay == NULL) {
        s_overlay = heap_caps_calloc(1, sizeof(*s_overlay),
                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    const uint16_t sw = nc_tft_view_width();
    const uint16_t sh = nc_tft_view_height();
    if (s_lock == NULL || s_stage_pool == NULL || s_overlay == NULL ||
        sw == 0 || sh == 0) {
        s_ready = false;
        ESP_LOGW(TAG, "pipeline init 失敗（lock=%p pool=%p view=%ux%u）",
                 (void *)s_lock, (void *)s_stage_pool, (unsigned)sw, (unsigned)sh);
        return;
    }
    build_chain(nc_cfg_devices(), sw, sh);
    s_ready = true;
    ESP_LOGI(TAG, "producer stage chain：%u stages（%s）", (unsigned)s_n_stages, s_desc);
}

bool nc_disp_pipeline_ready(void)
{
    return s_ready && s_n_stages > 0 && s_lock != NULL && s_stage_pool != NULL && s_overlay != NULL;
}

const char *nc_disp_pipeline_desc(void)
{
    return s_desc;
}

bool nc_disp_pipeline_apply(nc_disp_job_t *job)
{
    if (job == NULL || job->px == NULL || job->w == 0 || job->h == 0 ||
        job->bytes != (uint32_t)job->w * (uint32_t)job->h * 2u) {
        return false;
    }
    if (xSemaphoreTake(s_lock, portMAX_DELAY) != pdTRUE) {
        return false;
    }
    nc_disp_frame_t bf = {
        .x = job->x,
        .y = job->y,
        .w = job->w,
        .h = job->h,
        .stride = (uint16_t)(job->w * 2u),
        .fmt = job->fmt,
        .bytes = job->bytes,
        .seq = job->seq,
    };
    bool ok = true;
    for (uint8_t i = 0; i < s_n_stages; i++) {
        if (!nc_disp_stage_run(s_stages[i], &bf, job->px)) {
            ok = false;
            break;
        }
    }
    if (ok) {
        nc_disp_stage_overlay(s_overlay, job->ov_src, job->ov_w, job->ov_h,
                              job->ov_x, job->ov_y, (nc_disp_fmt_t)job->ov_fmt,
                              job->ov_alpha);
        ok = nc_disp_stage_run(s_overlay, &bf, job->px);
    }
    if (ok) {
        job->fmt = bf.fmt;
    }
    xSemaphoreGive(s_lock);
    return ok;
}

