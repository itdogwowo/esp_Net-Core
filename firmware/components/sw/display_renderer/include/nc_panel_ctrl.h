// nc_panel_ctrl.h — 面板控制腳抽象（RST／背光／TE）。
//
// 2026-12-09（TFT 通用化 S1）：renderer 唔再直接摸 GPIO／LEDC。
// 控制腳由 ops 提供：預設實作係 GPIO＋LEDC（panel_ctrl_gpio.c）；
// 其他板可以換 I2C expander（XL9555）、PMIC（AXP）等，只要實作同一組 ops。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void *ctx;

    // 拉 RST 電平（1 = high）。冇 RST 腳就回 ESP_OK no-op。
    esp_err_t (*reset)(void *ctx, bool level);

    // 背光開關＋亮度（0–100）。on=false 時一定要全熄。
    esp_err_t (*backlight)(void *ctx, bool on, uint8_t percent);

    // 是否支援真 PWM 調光（唔支援就 0/100 兩級）。
    bool (*pwm_capable)(void *ctx);

    // 可選：等 TE／vsync；冇就 NULL。
    esp_err_t (*wait_te)(void *ctx, uint32_t timeout_ms);

    // 由 renderer 擁有時呼叫（NULL = 唔使 free）。
    void (*destroy)(void *ctx);
} nc_panel_ctrl_ops_t;

// 預設 GPIO＋LEDC 實作：pin_rst／pin_bl < 0 = 冇；bl_active_high 由 panel
// descriptor 的 backlight_active 話事。
esp_err_t nc_panel_ctrl_gpio_create(int pin_rst, int pin_bl, bool bl_active_high,
                                    nc_panel_ctrl_ops_t *out);

#ifdef __cplusplus
}
#endif
