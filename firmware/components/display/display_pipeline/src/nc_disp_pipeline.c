// nc_disp_pipeline.c — 管線 glue：配置 tile 環、背壓等待、stage 鏈、統計。
#include "nc_disp_pipeline.h"

#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "disp_pipe";

#define PIPE_DEFAULT_SLOTS       3u
#define PIPE_DEFAULT_TIMEOUT_MS  200u

struct nc_disp_pipeline {
    nc_disp_q_t q;
    uint8_t    *region;
    uint32_t    region_bytes;
    uint32_t    slot_bytes;
    uint8_t     slots;
    uint8_t     ext_mem;

    nc_disp_stage_t *const *stages;
    uint8_t     n_stages;
    TaskHandle_t consumer;

    uint32_t    waits;
    uint32_t    drops;
    uint32_t    cons;
    uint32_t    stage_sum_us;
    uint32_t    stage_n;
    uint32_t    stage_max_us;
    uint32_t    out_sum_us;
    uint32_t    out_n;
    uint32_t    out_max_us;
};

static uint32_t payload_for(const nc_disp_pipeline_cfg_t *cfg)
{
    return (uint32_t)cfg->max_w * (uint32_t)cfg->max_h * 2u;
}

nc_disp_pipeline_t *nc_disp_pipeline_create(const nc_disp_pipeline_cfg_t *cfg)
{
    if (cfg == NULL || cfg->max_w == 0 || cfg->max_h == 0) {
        return NULL;
    }
    nc_disp_pipeline_t *p = calloc(1, sizeof(*p));
    if (p == NULL) {
        return NULL;
    }
    p->slots = (cfg->slots == 0) ? PIPE_DEFAULT_SLOTS : cfg->slots;
    if (p->slots < 2) {
        p->slots = 2;
    } else if (p->slots > NC_DISP_Q_MAX_SLOTS) {
        p->slots = NC_DISP_Q_MAX_SLOTS;
    }
    const uint32_t payload = payload_for(cfg);
    p->slot_bytes = nc_disp_q_slot_bytes(payload);
    p->region_bytes = p->slot_bytes * p->slots;

    p->region = heap_caps_malloc(p->region_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (p->region == NULL) {
        p->region = heap_caps_malloc(p->region_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA);
        p->ext_mem = (p->region != NULL) ? 1 : 0;
        if (p->region != NULL) {
            ESP_LOGW(TAG, "tile 環 fallback PSRAM（%u B）", (unsigned)p->region_bytes);
        }
    }
    if (p->region == NULL) {
        ESP_LOGE(TAG, "tile 環配置失敗：%u 格 × %u B", (unsigned)p->slots,
                 (unsigned)p->slot_bytes);
        free(p);
        return NULL;
    }
    nc_disp_q_cfg_t qcfg = {
        .region = p->region,
        .region_bytes = p->region_bytes,
        .payload_bytes = payload,
        .slots = p->slots,
    };
    if (!nc_disp_q_init(&p->q, &qcfg)) {
        heap_caps_free(p->region);
        free(p);
        return NULL;
    }
    p->stages = cfg->stages;
    p->n_stages = cfg->n_stages;
    ESP_LOGI(TAG, "管線就緒：%u 格 × %u B（payload %u B、%s）、%u stage",
             (unsigned)p->slots, (unsigned)p->slot_bytes, (unsigned)payload,
             p->ext_mem ? "PSRAM" : "internal", (unsigned)p->n_stages);
    return p;
}

void nc_disp_pipeline_destroy(nc_disp_pipeline_t *p)
{
    if (p == NULL) {
        return;
    }
    nc_disp_q_deinit(&p->q);
    if (p->region != NULL) {
        heap_caps_free(p->region);
    }
    free(p);
}

nc_disp_frame_t *nc_disp_pipeline_begin(nc_disp_pipeline_t *p, uint32_t timeout_ms)
{
    if (p == NULL) {
        return NULL;
    }
    const uint32_t tmo = timeout_ms ? timeout_ms : PIPE_DEFAULT_TIMEOUT_MS;
    const int64_t t0 = esp_timer_get_time();
    for (;;) {
        nc_disp_frame_t *f = nc_disp_q_begin(&p->q);
        if (f != NULL) {
            return f;
        }
        p->waits++;
        if ((esp_timer_get_time() - t0) / 1000 >= (int64_t)tmo) {
            p->drops++;
            return NULL;
        }
        vTaskDelay(1);
    }
}

void nc_disp_pipeline_commit(nc_disp_pipeline_t *p)
{
    if (p == NULL) {
        return;
    }
    nc_disp_q_commit(&p->q);
    if (p->consumer != NULL) {
        xTaskNotifyGive(p->consumer);
    }
}

void nc_disp_pipeline_abort(nc_disp_pipeline_t *p)
{
    if (p != NULL) {
        nc_disp_q_abort(&p->q);
    }
}

nc_disp_frame_t *nc_disp_pipeline_next(nc_disp_pipeline_t *p, uint32_t after_seq,
                                       uint8_t **payload)
{
    if (p == NULL) {
        return NULL;
    }
    return nc_disp_q_next(&p->q, after_seq, payload);
}

uint8_t *nc_disp_pipeline_payload(nc_disp_pipeline_t *p, const nc_disp_frame_t *f)
{
    return (p != NULL) ? nc_disp_q_payload(&p->q, f) : NULL;
}

void nc_disp_pipeline_release(nc_disp_pipeline_t *p, uint32_t seq)
{
    if (p == NULL) {
        return;
    }
    nc_disp_q_release(&p->q, seq);
    p->cons++;
}

bool nc_disp_pipeline_run_stages(nc_disp_pipeline_t *p, nc_disp_frame_t *f, uint8_t *payload)
{
    if (p == NULL || f == NULL || payload == NULL) {
        return false;
    }
    const int64_t t0 = esp_timer_get_time();
    for (uint8_t i = 0; i < p->n_stages; i++) {
        nc_disp_stage_t *st = p->stages[i];
        if (st == NULL) {
            continue;
        }
        if (!nc_disp_stage_run(st, f, payload)) {
            ESP_LOGE(TAG, "stage %s 失敗（seq %u）", st->name ? st->name : "?",
                     (unsigned)f->seq);
            return false;
        }
    }
    const uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
    p->stage_sum_us += us;
    p->stage_n++;
    if (us > p->stage_max_us) {
        p->stage_max_us = us;
    }
    return true;
}

void nc_disp_pipeline_note_out(nc_disp_pipeline_t *p, uint32_t us)
{
    if (p == NULL) {
        return;
    }
    p->out_sum_us += us;
    p->out_n++;
    if (us > p->out_max_us) {
        p->out_max_us = us;
    }
}

void nc_disp_pipeline_set_consumer(nc_disp_pipeline_t *p, TaskHandle_t task)
{
    if (p != NULL) {
        p->consumer = task;
    }
}

void nc_disp_pipeline_stats(nc_disp_pipeline_t *p, nc_disp_pipeline_stat_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (p == NULL) {
        return;
    }
    nc_disp_q_stat_t qs;
    nc_disp_q_stats(&p->q, &qs);
    out->puts = qs.puts;
    out->drops = p->drops;
    out->waits = p->waits;
    out->fill = qs.fill;
    out->cons = p->cons;
    out->payload_bytes = nc_disp_q_payload_bytes(&p->q);
    out->slot_bytes = p->slot_bytes;
    out->slots = p->slots;
    out->ext_mem = p->ext_mem;
    out->stage_avg_us = (p->stage_n > 0) ? (p->stage_sum_us / p->stage_n) : 0;
    out->stage_max_us = p->stage_max_us;
    out->out_avg_us = (p->out_n > 0) ? (p->out_sum_us / p->out_n) : 0;
    out->out_max_us = p->out_max_us;
}
