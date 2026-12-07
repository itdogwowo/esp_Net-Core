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

#ifdef __cplusplus
}
#endif
