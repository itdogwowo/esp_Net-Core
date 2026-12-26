// nc_display_backend.h — render_task 的顯示 backend（S2，2026-12-09）。
//
// 邊界（用家 2026-12-09 定案）：
//   · `lvgl_task` 只生產「一頁 buffer」（NC 排版用嘅 job），唔碰硬件；
//   · 2026-12-26：display-only 嘅 stage 鏈搬去生產者（lvgl_task page_send）做；
//     帶 NC_DISP_JOB_PRESTAGED flag 嘅 job 喺 backend 只 validate＋submit。
//     pixel path／舊 caller 冇 flag → 仍然行 backend 舊 stage 鏈（保留）。
//   · 面板 boot／背光／submit 仍然喺 render_task 呢個 backend；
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
// 第一張正式 frame 已成功 submit → 開背光（PWM）。每個 boot 只會開一次。
void nc_display_backend_first_frame_done(uint32_t seq);

// display-only 流水線（試作）：stage（CPU copy／format／overlay）同 submit（阻塞 SPI DMA）
// 拆開，lcd_dispatch 做 stage → ready queue → lcd_out loop 做 submit＋done。
// 兩者之間只傳 descriptor；page slot 仍然由 page_done 歸還，buffer 唔會提前重用。
typedef struct {
    nc_disp_job_t job;
    uint8_t       fmt;       // stage 後 format（panel format）
    uint32_t      stage_us;
} nc_disp_stage_out_t;

// 等 job → stage；成功交到 out 回 true。冇 job／validation fail 回 false。
// validation fail 會即刻 page_done(false)（同 NC_DISPLAY_BACKEND_STEP 舊行為）。
bool nc_display_backend_stage(uint32_t wait_ms, nc_disp_stage_out_t *out);
// 做 TFT submit（阻塞）；回 true = 成功，*out_us = wall time。
bool nc_display_backend_submit(const nc_disp_stage_out_t *in, uint32_t *out_us);

// 對一個 band（或整頁）跑 stage 鏈＋job 帶入的 OSD overlay。
// payload 係 band buffer；bf 描述 band rect；完成後 bf->fmt 會係 panel format。
bool nc_display_stage_apply(nc_disp_frame_t *bf, const nc_disp_job_t *job,
                            uint8_t *payload);

#ifdef __cplusplus
}
#endif
