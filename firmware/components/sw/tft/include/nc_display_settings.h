// nc_display_settings.h — 顯示相關的「用戶偏好」（會持久化的值）。
//
// 亮度：開機由 driver.json:TFT.brightness 做預設；之後 UI slider／action 改，會經
// nc_state（NVS）持久化，reboot 保留。實際 PWM 由 tft 做；亮度偏好住 tft 層
// （TFT-only 冇 LVGL 都用得）。
//
// OSD overlay（pipeline 第二 layer）：UI 側畫一條狀態 bar，output 時經 overlay stage
// 混合到每 tile。OSD 偏好／實作仍然住 lvgl_task（UI 嘅 top layer 係 LVGL object）；
// 以下 OSD API 由 lvgl_task 提供，TFT-only build 唔會 call。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// display_start／render boot 時呼叫：登記 state（NVS namespace display／key bright）、
// 讀回、套去 tft renderer。default_percent = config 的 TFT.brightness。
esp_err_t nc_display_settings_init(uint8_t default_percent);

// UI action 用：套用亮度；persist=true 就寫 state＋commit（NVS）。
esp_err_t nc_display_brightness_apply(uint8_t percent, bool persist);
uint8_t   nc_display_brightness_get(void);

// render 每步用：取走 producer 排的亮度請求（-1 = 冇）。
int       nc_display_take_brightness(void);

// tft（nc_display_settings.c）的 weak no-op；lvgl_task 有 strong 定義：
// 亮度改變時叫 lvgl_task 整頁重 stage（舊 s_force_full_band 行為）。
void      nc_display_brightness_changed(void);

// OSD overlay：UI 側畫一條狀態 bar，output 時經 overlay stage 混合到每 tile。
// toggle 回傳新狀態；未啟用時 stage no-op（alpha 0）。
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
