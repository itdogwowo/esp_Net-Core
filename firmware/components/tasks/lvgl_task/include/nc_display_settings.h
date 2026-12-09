// nc_display_settings.h — 顯示相關的「用戶偏好」（會持久化的值）。
//
// 亮度：開機由 driver.json:TFT.brightness 做預設；之後 UI slider／action 改，會經
// nc_state（NVS）持久化，reboot 保留。實際 PWM 由 display_renderer 做。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// display_start 時呼叫：登記 state（NVS namespace display／key bright）、讀回、
// 套去 renderer。default_percent = config 的 TFT.brightness。
esp_err_t nc_display_settings_init(uint8_t default_percent);

// UI action 用：套用亮度；persist=true 就寫 state＋commit（NVS）。
esp_err_t nc_display_brightness_apply(uint8_t percent, bool persist);
uint8_t   nc_display_brightness_get(void);

// OSD overlay（pipeline 第二 layer）：UI 側畫一條狀態 bar，output 時經 overlay stage
// 混合到每 tile。toggle 回傳新狀態；未啟用時 stage no-op（alpha 0）。
bool nc_display_osd_toggle(void);
bool nc_display_osd_toggle_volatile(void);   // soak 用：唔寫 NVS
bool nc_display_osd_enabled(void);
uint32_t nc_display_osd_updates(void);
uint32_t nc_display_osd_generation(void);   // 已套用的 osd.json gen
void nc_display_osd_soak_start(int times);  // 非阻塞開關 soak（每 loop 一次）
uint32_t nc_display_osd_soak_done(void);
uint32_t nc_display_osd_soak_left(void);

#ifdef __cplusplus
}
#endif
