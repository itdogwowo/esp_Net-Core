// nc_disp_pipeline.h — display-only 生產者 side stage 鏈（2026-12-26 由 render 搬出）。
//
// 目的：render_task 只做 validation＋push；UI page／player frame 喺交 page ring 之前
// 已經由生產者（lvgl_task page_send，執行 context 可以係 lvgl_loop 或 player_mix_task）
// 跑完 driver.json:TFT.pipeline 嘅 fmt／brightness／...＋OSD overlay。
// pixel build 仍用 render 舊 backend stage（lvgl_task page_send 會 guard 唔 pre-stage）。
#pragma once

#include <stdbool.h>

#include "nc_display_out.h"

#ifdef __cplusplus
extern "C" {
#endif

// build stage chain（config／panel fmt 由 nc_cfg＋nc_tft 讀）。可重入（display restart）。
void nc_disp_pipeline_init(void);
bool nc_disp_pipeline_ready(void);
const char *nc_disp_pipeline_desc(void);

// 對 job 嘅 rect（job->x/y/w/h；payload=job->px）跑 stage 鏈＋job overlay；
// 成功會更新 job->fmt 做 panel format（通常 RGB565_BE）。呼叫者要設 prep_us／flag。
bool nc_disp_pipeline_apply(nc_disp_job_t *job);

#ifdef __cplusplus
}
#endif
