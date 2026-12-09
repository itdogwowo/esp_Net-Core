// nc_display_out.h — 顯示輸出步（由 **render 任務** 的 lcd_out loop 驅動；P2b）。
//
// 任務邊界（2026-12-08 用家定案）：display 只負責「一頁一頁」生產緩衝；硬件提交
// （stage 鏈 → renderer → panel）歸 render（LCD 走專用通道）。display 仍然擁有
// 頁 mailbox 同 stage 鏈，呢兩個函式係唯一入口。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// 面板通道開機（P2c）：由 render 任務的 lcd_out loop 發起（冪等）；display 自己
// 的 on_start 亦會叫，邊個先都只做一次。teardown 兩邊都可以叫。
esp_err_t nc_display_panel_boot(void);
void nc_display_panel_teardown(void);

// render 的 lcd_out loop 開頭叫一次：記住自己做 notify／回執目標（flush_cb 用）。
void nc_display_out_bind(void);

// 等一頁（最多 wait_ms）→ 跑 stage 鏈 → renderer submit → 回執。
// 回 true = 處理咗一頁；false = 未就緒／等唔到頁。
bool nc_display_out_step(uint32_t wait_ms);

#ifdef __cplusplus
}
#endif
