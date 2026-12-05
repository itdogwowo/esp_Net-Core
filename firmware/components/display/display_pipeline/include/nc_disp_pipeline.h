// nc_disp_pipeline.h — 顯示緩衝管線（tile 環＋stage 鏈＋背壓）。
//
// 角色：
//   · 生產者（display_task 的 LVGL loop）：begin → 填 header／copy 像素 → commit；
//   · 消費者（display_task 的輸出 loop）：next → run_stages → renderer submit → release。
// 中間只傳 buffer（slot），同 LED 的 nc_pixel_q／pixel_*_task 一樣。
//
// 背壓：環滿時 begin 會等（producer_timeout_ms）；等唔到回 NULL，呼叫端要大聲報錯
// （唔可以靜默丟格 —— 同 LED 2026-12-01 用家定案一致）。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "nc_disp_q.h"
#include "nc_disp_stage.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nc_disp_pipeline nc_disp_pipeline_t;

typedef struct {
    uint16_t max_w;               // tile 最大寬（通常 = 畫面寬）
    uint16_t max_h;               // tile 最大高（= LVGL partial buffer 行數）
    uint8_t  slots;               // 0 = 3（2..NC_DISP_Q_MAX_SLOTS）
    nc_disp_stage_t *const *stages;  // stage 鏈（呼叫端擁有；生命週期 ≥ pipeline）
    uint8_t  n_stages;
    uint32_t producer_timeout_ms; // 0 = 200
} nc_disp_pipeline_cfg_t;

typedef struct {
    uint32_t puts;        // commit 次數
    uint32_t cons;        // 成功交去 renderer 的格數
    uint32_t waits;       // 生產者因為環滿等過幾次
    uint32_t drops;       // begin 失敗（timeout／環滿）
    uint32_t fill;        // 現時 READY 格數
    uint32_t payload_bytes;
    uint32_t slot_bytes;
    uint8_t  slots;
    uint8_t  ext_mem;     // 1 = tile 環喺 PSRAM（internal 唔夠時 fallback）
    uint32_t stage_avg_us;
    uint32_t stage_max_us;
    uint32_t out_avg_us;
    uint32_t out_max_us;
} nc_disp_pipeline_stat_t;

nc_disp_pipeline_t *nc_disp_pipeline_create(const nc_disp_pipeline_cfg_t *cfg);
void                nc_disp_pipeline_destroy(nc_disp_pipeline_t *p);

// 生產者（單一）
nc_disp_frame_t *nc_disp_pipeline_begin(nc_disp_pipeline_t *p, uint32_t timeout_ms);
void             nc_disp_pipeline_commit(nc_disp_pipeline_t *p);
void             nc_disp_pipeline_abort(nc_disp_pipeline_t *p);

// 消費者（單一）
nc_disp_frame_t *nc_disp_pipeline_next(nc_disp_pipeline_t *p, uint32_t after_seq,
                                       uint8_t **payload);
// begin 交返嘅 frame 對應 payload 指標（copy LVGL 像素入去）。
uint8_t *nc_disp_pipeline_payload(nc_disp_pipeline_t *p, const nc_disp_frame_t *f);
void                   nc_disp_pipeline_release(nc_disp_pipeline_t *p, uint32_t seq);

// 跑 stage 鏈（逐 stage 計時）。false = 某 stage 失敗。
bool nc_disp_pipeline_run_stages(nc_disp_pipeline_t *p, nc_disp_frame_t *f, uint8_t *payload);

// 帳面：輸出 loop 量到 renderer submit 用咗幾多 µs。
void nc_disp_pipeline_note_out(nc_disp_pipeline_t *p, uint32_t us);

// 可選：commit 時 notify 消費者 task（唔設就靠 consumer loop 自己 poll）。
void nc_disp_pipeline_set_consumer(nc_disp_pipeline_t *p, TaskHandle_t task);

void nc_disp_pipeline_stats(nc_disp_pipeline_t *p, nc_disp_pipeline_stat_t *out);

#ifdef __cplusplus
}
#endif
