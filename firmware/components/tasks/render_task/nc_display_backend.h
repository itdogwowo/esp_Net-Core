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
#include <stdint.h>

#include "esp_err.h"
#include "nc_disp_stage.h"
#include "nc_display_out.h"

#ifdef __cplusplus
extern "C" {
#endif

// 面板／匯流排／tft install＋init（冪等；render 的 on_start 首先叫）。
esp_err_t nc_display_backend_boot(void);
// 收硬件（同 boot 對稱；render 的 on_stop 叫）。
void nc_display_backend_teardown(void);
// 等一頁 → stage 鏈 → tft submit → 回執。回 true = 處理咗一頁。
// （display-only build 的過渡路徑；pixel build 由 lcd_encode／lcd_out 分工。）
bool nc_display_backend_step(uint32_t wait_ms);

// 對一個 band（或整頁）跑 stage 鏈＋job 帶入的 OSD overlay。
// payload 係 band buffer；bf 描述 band rect；完成後 bf->fmt 會係 panel format。
bool nc_display_stage_apply(nc_disp_frame_t *bf, const nc_disp_job_t *job,
                            uint8_t *payload);

#ifdef __cplusplus
}
#endif
