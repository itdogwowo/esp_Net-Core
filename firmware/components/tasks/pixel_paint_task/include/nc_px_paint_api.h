// pixel_paint_task 對外（UI／本機）的最小入口。
//
// 為什麼需要：控制面板的模式卡要能「選了就播」——同 0x3105 MODE_SET 一樣的
// 語義（id + start_delay 倒數），但 UI 不經 NC4 解碼器，直接叫 paint。
// 產品（CP-F 冇 pixel）不會 link 這個 component；display 用 weak 符號，
// 有 pixel 就真的播，冇 pixel 就只顯示（等節點執行）。
#pragma once

#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// 等同 0x3105：排隊在幀邊界切換，delay_ms 之後才生效。
esp_err_t nc_px_paint_request_mode(uint16_t id, uint16_t delay_ms);
// 目前正在播的 mode id（0 = 冇）。
uint16_t nc_px_paint_current_mode(void);
// 等同 0x3106：下一個幀邊界轉黑。
esp_err_t nc_px_paint_stop(void);

// 排隊中的 mode（0xFFFF = 冇）同剩餘毫秒（<0 = 冇）——UI 顯示倒數用。
// 0x3105（指令）同 UI confirm 都經同一條隊，所以兩邊都問得到。
uint16_t nc_px_paint_pending_mode(void);
int32_t  nc_px_paint_pending_ms(void);

// ── 效果步數／時間（2026-12-08）──────────────────────────────────
// 效果一直係用「步（視覺幀）」定義（program 的 end_Time／mode 的 maxF），
// **實際運行時間 = 步數 × frame_interval_ms**（system.json，預設 20 ms）。
// 計時／0x3103 都用這個轉換，唔用 wall-clock（fps 飄／環 drop 都唔會講錯時間）。
uint32_t nc_px_paint_steps_played(void);   // 目前 mode 已播幾步（視覺幀）
uint32_t nc_px_paint_steps_total(void);    // 一個完整循環幾步；0 = 未知／不限
uint16_t nc_px_paint_interval_ms(void);    // frame_interval_ms（預設 20）

// 手動選 mode 播完一圈之後行為（2026-12-08 用家可選）：
// 0=LOOP 無限循環（預設，mp 語義）、1=NEXT 按 registry 次序下一個、2=STOP 停。
// runtime 用 0xF087 PLAY_END_SET 設；registry.json 加 on_end（next／stop）可持久。
uint8_t nc_px_paint_on_end(void);

// 播放狀態（2026-12-08 用家：「停」＝真停、保持最後一格、唔熄燈）：
// 0=PLAYING、1=PAUSED（0x3106 action=0）、2=STOPPED（on_end=stop／熄燈）。
uint8_t nc_px_paint_play_state(void);

// 目前套用 mode 的 white_mix（0..100）——0xF06D 的診斷回覆用（內容歸 effect）。
uint8_t nc_px_paint_white(void);

#ifdef __cplusplus
}
#endif
