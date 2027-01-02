// nc_player.h — 播放器 controller（fullscreen v2）。
//
// 2026-12-26 新 flow：player_task 只做 controller（掃 media／pacing／session），
// 唔直接摸 TFT、唔再 stop render_task；read→decode→mix 分三層：
//   player_read_task → player_decode_task → player_mix_submit() → player compositor
//   （nc_player_comp：VIDEO resource；單 resource 時 DIRECT，否則 BLEND）→ page ring → render_task。
//   nc_player_mix_begin() → 通用 UI suspend（display 模式通常冇 LVGL；有就等
//   display_loop ack，冇 LVGL／UI 未起就跳過，唔再固定等 200 ms）＋drain UI pages →
//   nc_player_mix_end() → resume UI + nc_ui_request_reload()。
// 播放中按 back／confirm 由 hw_action 直接 nc_player_stop()（見 nc_hw_action.c）。
// UI 模式（LVGL 下 coexistence）仍未支援。
//
// 2027-01-02：mode JSON video／audio track 的控制權都搬入 player_task：
// player_mode_loop（10 ms）→ nc_player_mode_tick() 訂閱 render_task 發佈的
// nc_mode_media_state，自己決定幾時 nc_player_play_track／nc_player_stop 同
// nc_audio_mode_start／stop。render_task／pixel 只發佈播放意圖，唔再直接控制 player。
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
// 相容舊 caller（LV UI 的 player.play）。只支援 FULLSCREEN；UI 回 ESP_ERR_NOT_SUPPORTED。
// 回傳：ESP_OK 已排隊；ESP_ERR_INVALID_ARG 空／過長；ESP_ERR_INVALID_STATE 未起／
//       忙（未 stop）；ESP_ERR_TIMEOUT queue 滿。URI 唔存在／解碼失敗等會非同步記入
//       status（err）。
esp_err_t nc_player_play_uri(const char *uri, nc_player_mode_t mode);

// ── mode JSON video track（2026-12-31）：直接由檔案路徑播，唔使 pre-scan 媒體庫 ──
// file：/sd/media/demo.avi、JPEG sequence folder、或 .raw（+ .raw.json sidecar）；
//       係真實 FS path（唔係 media:// URI），長度要 < NC_MEDIA_PATH_MAX。
// start_frame：media 檔內 0-based 起始格（source frame）。
// frames_mode：要播幾多個 mode 格；0 = 由 start_frame 播到 EOF（frame_ms 唔用）。
// frame_ms：一個 mode 格嘅毫秒（= System.frame_interval_ms）。frames_mode > 0 時要 > 0。
// 實際格數（player_task 內計）：
//   duration_ms = frames_mode * frame_ms
//   frames = ceil(duration_ms * media_fps / 1000)，再 clamp 到 media 剩餘格數
// start_frame 越界／frames_mode 大過剩餘長度會明確 log＋status err（唔會靜默播錯）。
// status 的 total = 實際會播的 source frame 數（clamped），done = 已播格數（0..total），
// start = 今次 range 的起點（URI playback start=0）。播放完／失敗後 busy=0，err 保留。
// 回傳（同步只做平價參數檢查；probe／range 喺 player task 做，避免喺 caller 做 FS I/O）：
//   ESP_OK              已排隊（路徑／格式／range 之後非同步驗證）
//   ESP_ERR_INVALID_ARG file NULL／空／過長，或 frames_mode>0 但 frame_ms==0
//   ESP_ERR_INVALID_STATE player 未起，或忙緊而未叫過 nc_player_stop()（換場請先 stop）
//   ESP_ERR_TIMEOUT      queue 滿（前一單仲未 pickup）
// 非同步錯誤（log `player: track …` + status.err）：
//   ESP_ERR_NOT_FOUND    路徑唔存在／唔係支援媒體／AVI header 壞
//   ESP_ERR_INVALID_ARG  start_frame 越界（>= frames）或 fps／frames 無效
//   ESP_FAIL             讀取／解碼失敗（同舊 URI 播放一樣）
// 只支援 fullscreen（同現有 player 一樣，冇 mode 參數）；播放中／排隊中可用 nc_player_stop()。
// mode 換場：先 nc_player_stop() 再即刻 play_track() 係合法——新 job 會排隊，等舊 job
// 收工（≤ 一個 frame 邊界）後自動開始，唔會返 ESP_ERR_INVALID_STATE。
esp_err_t nc_player_play_track(const char *file, uint32_t start_frame,
                               uint32_t frames_mode, uint16_t frame_ms);

// 要求停止「當時已 enqueue」嘅 job：running 嘅喺下一個 frame 邊界收工（done=已播格數）；
// 排隊但未開始嘅會跳過（done=0、err=0）。stop 之後再 play_* 嘅新 job 唔受影響，
// 所以 stop → 即刻 play 下一條 track（mode 換場）係安全。唔會清走 status。
esp_err_t nc_player_stop(void);
bool nc_player_busy(void);

// ── mode media prepare barrier（2027-01-02）────────────────────────
// prepare_track：player_task 自己 probe／range／alloc／read_open／mix_begin／
// read0／decode0，做到「release 後只需 submit 第一格」就 park，並回報狀態；
// 唔會出 frame、唔會 pacing。release 後由 player_loop 接手播。
// 狀態：0=none／idle、1=busy、2=ready（已 park）、3=failed、4=released/playing。
// prep_id 由 mode manager 每次 prepare 遞增；舊 prep_id 的 state 查詢回 0。
typedef enum {
    NC_PLAYER_PREP_NONE = 0,
    NC_PLAYER_PREP_BUSY = 1,
    NC_PLAYER_PREP_READY = 2,
    NC_PLAYER_PREP_FAILED = 3,
    NC_PLAYER_PREP_RELEASED = 4,
} nc_player_prep_state_t;

esp_err_t nc_player_prepare_track(const char *file, uint32_t start_frame,
                                  uint32_t frames_mode, uint16_t frame_ms,
                                  uint32_t prep_id);
int nc_player_prepare_state(uint32_t prep_id, int *err);
esp_err_t nc_player_release_prepared(uint32_t prep_id);
esp_err_t nc_player_cancel_prepared(uint32_t prep_id);

// status JSON（無 LF）；回傳寫入長度。欄位：busy／err／done／total／start／w／h／uri／
// stage／jerr。track playback 時 uri 係 caller 傳入嘅檔案路徑。
int nc_player_status_json(char *out, size_t cap);

#ifdef __cplusplus
}
#endif
