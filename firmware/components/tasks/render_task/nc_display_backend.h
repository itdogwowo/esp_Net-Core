// nc_display_backend.h — render_task 的顯示 backend（S2，2026-12-09）。
//
// 邊界（用家 2026-12-09 定案）：
//   · `lvgl_task` 只生產「一頁 buffer」（NC 排版用嘅 job），唔碰硬件；
//   · 面板 boot／stage 鏈／背光／submit 全部喺 render_task 呢個 backend；
//   · 對 pixel（LED）backend 對等：一個輸出層、多個 backend。
//
// 呢個 header 只供 render_task 內部用；lvgl_task 只會見到 nc_display_out.h 的生產者 API。
#pragma once

#include <stdbool.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// 面板／匯流排／tft install＋init（冪等；render 的 on_start 首先叫）。
esp_err_t nc_display_backend_boot(void);
// 收硬件（同 boot 對稱；render 的 on_stop 叫）。
void nc_display_backend_teardown(void);
// 等一頁 → stage 鏈 → tft submit → 回執。回 true = 處理咗一頁。
bool nc_display_backend_step(uint32_t wait_ms);

#ifdef __cplusplus
}
#endif
