// nc_player_mix.h — 播放器 display session／合成器任務（2026-12-26 新 flow 第一版）。
//
// 新 flow：lvgl_task 只顯示封面／UI；按 play 後由 player_mix_task 接管：
//   begin：pause lvgl_task loop → drain 舊 UI page → render_task 繼續只做 push
//   frame：player_task decode 出 RGB565_BE frame → 經 display page ring 交 render_task
//   end  ：drain → resume lvgl（如有）→ nc_ui_request_reload() 返 UI
//          冇 LVGL 的 TFT+player build 唔會 reload UI（weak stub）。
// 現階段係 fullscreen pass-through（未做 overlay 合成）；player_mix_task 之後就係
// 「合成器」嘅所在：UI layer＋video layer 都入呢度，出 final frame 畀 render_task。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

bool nc_player_mix_begin(void);
bool nc_player_mix_frame(const uint8_t *pixels, uint16_t w, uint16_t h,
                         uint8_t fmt, uint32_t timeout_ms);

// 2026-12-26 async：submit 只係將 frame 交 page ring（唔等 TFT 完成）；wait 等 drain。
// caller 喺 wait 完之前唔可以重用 pixels buffer。一次最多一 frame outstanding。
bool nc_player_mix_submit(const uint8_t *pixels, uint16_t w, uint16_t h,
                          uint8_t fmt, uint32_t timeout_ms);
bool nc_player_mix_wait(uint32_t timeout_ms);
bool nc_player_mix_end(void);

#ifdef __cplusplus
}
#endif
