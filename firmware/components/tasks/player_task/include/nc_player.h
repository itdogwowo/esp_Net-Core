// nc_player.h — 播放器 producer（fullscreen v1）。
//
// 2026-12-26 新 flow：player_task 只做讀入＋decode，唔直接摸 TFT／唔再 stop render_task。
//   nc_player_mix_begin() → player_mix_task pause lvgl_task（保留 LVGL state）+
//   drain UI pages → 每 frame nc_player_mix_frame() 經 page ring 交 render_task
//   → nc_player_mix_end() → resume LVGL + nc_ui_request_reload()。
// 播放中按 back／confirm 由 hw_action 直接 nc_player_stop()（見 nc_hw_action.c）。
// UI 模式（LVGL 下 coexistence）仍未支援。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NC_PLAYER_MODE_UI = 0,
    NC_PLAYER_MODE_FULLSCREEN = 1,
} nc_player_mode_t;

// 由媒體庫 URI（media://sd/… 或 media://flash/…）開一個 playback job（queue）。
esp_err_t nc_player_play_uri(const char *uri, nc_player_mode_t mode);
esp_err_t nc_player_stop(void);
bool nc_player_busy(void);

// status JSON（無 LF）；回傳寫入長度。
int nc_player_status_json(char *out, size_t cap);

#ifdef __cplusplus
}
#endif
