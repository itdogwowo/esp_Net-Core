// nc_player.h — 播放器 controller（fullscreen v2）。
//
// 2026-12-26 新 flow：player_task 只做 controller（掃 media／pacing／session），
// 唔直接摸 TFT、唔再 stop render_task；read→decode→mix 分三層：
//   player_read_task → player_decode_task → player_mix_frame() → page ring → render_task。
//   nc_player_mix_begin() → pause lvgl_task（保留 state）+ drain UI pages →
//   nc_player_mix_end() → resume LVGL + nc_ui_request_reload()。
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
