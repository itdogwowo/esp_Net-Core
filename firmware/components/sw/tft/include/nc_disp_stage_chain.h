// nc_disp_stage_chain.h — 單一 display stage 鏈（2026-12-27 由 render backend 抽出）。
//
// 原本 render 的 nc_display_backend.c 有自己一份 stage pool／build_stage_chain；
// display-only 搬去 lvgl_task 之後又重覆一份。呢個 module 係唯一實作：
//   · pixel LCD 的 lcd_encode band path → nc_display_stage_apply() → 呢度
//   · display-only 的 page_send（lvgl_task）→ 呢度
// 統一由 driver.json:TFT.pipeline build；stage pool／overlay 放 PSRAM；mutex 保護。
#ifndef NC_DISP_STAGE_CHAIN_H
#define NC_DISP_STAGE_CHAIN_H

#include <stdbool.h>
#include <stdint.h>

#include "nc_disp_stage.h"

#ifdef __cplusplus
extern "C" {
#endif

// tft init 之後叫；可重入（config reload／display restart）。失敗時 ready=false。
void nc_disp_stage_chain_init(void);
bool nc_disp_stage_chain_ready(void);
const char *nc_disp_stage_chain_desc(void);

// 對 bf 描述嘅 rect 跑完整 stage chain＋overlay（overlay 可 NULL／alpha 0）。
// 成功會更新 bf->fmt 做 panel fmt。payload 係 band buffer；bf 的 stride／bytes 要
// 同 payload 一致（fmt 轉換後 caller 要信 bf->fmt）。
bool nc_disp_stage_chain_apply(nc_disp_frame_t *bf, uint8_t *payload,
                               const uint8_t *ov_src, uint16_t ov_w, uint16_t ov_h,
                               int16_t ov_x, int16_t ov_y,
                               uint8_t ov_fmt, uint8_t ov_alpha);

#ifdef __cplusplus
}
#endif

#endif
