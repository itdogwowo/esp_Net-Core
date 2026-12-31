// nc_mode_media.h — mode JSON 靜態媒體 track 的播出協調（2026-12-31）。
//
// 範圍：只做「幾時開始 video／audio track」同 stop；pixel .bin 由 paint 直接寫環。
// 時間基準係 mode 格數：delay_frames 以 mode step 計；frames／frame_ms 交給 backend
// 換成媒體自己的 frame／sample。冇 hardware backend 時以弱連結跳過（有大聲 log）。
#pragma once

#include <stdint.h>

#include "nc_px_layer.h"

#ifdef __cplusplus
extern "C" {
#endif

// mode 真正開始（paint apply／restart 成功）。mode pointer 要活到 stop。
void nc_mode_media_start(const nc_px_mode_t *mode, uint16_t frame_ms);

// 每個 content tick 叫；step = content 已觀察到的 mode step（0-based）。
void nc_mode_media_tick(uint32_t step);

// 換場／停／pause／fallback：立即停所有進行中的 video／audio。
void nc_mode_media_stop(void);

#ifdef __cplusplus
}
#endif
