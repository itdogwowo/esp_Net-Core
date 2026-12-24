// nc_player.h — 播放器 producer（功能驗證版）。
//
// player_task 只做讀入＋decode；唔 own TFT。現階段 fullscreen 模式：
//   disable lvgl_task → 等 200ms → stop render_task（唯一 writer）→
//   nc_tft_submit(full frame) → start render_task → lvgl_task enable →
//   nc_ui_request_reload() 重繪 UI。
// UI 模式（LVGL 下 coexistence）下一步；呢版會回 ESP_ERR_NOT_SUPPORTED。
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
