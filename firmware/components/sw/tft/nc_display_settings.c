// nc_display_settings.c — 顯示偏好（亮度）＋ NVS persistence，住 tft 層。
//
// 點解住 tft 而唔住 lvgl_task：亮度係面板／render 的事，TFT-only／player-only
// build 冇 lvgl_task 都要用到；OSD 偏好仍然住 lvgl_task（見 nc_display_settings.h）。
#include "nc_display_settings.h"

#include <stdint.h>

#include "esp_err.h"
#include "esp_log.h"
#include "nc_state.h"
#include "nc_tft.h"

static const char *TAG = "display";

static volatile int s_bright_pending = -1;   // >=0：等 render_task 套用
static bool         s_bright_nvs_ready;
static uint8_t      s_bright_saved = 100;
static nc_state_t  *s_bright_nvs;

// lvgl_task 有 strong 定義（整頁重 stage）；TFT-only／player-only 就 no-op。
__attribute__((weak)) void nc_display_brightness_changed(void)
{
}

esp_err_t nc_display_settings_init(uint8_t default_percent)
{
    if (default_percent > 100u) {
        default_percent = 100u;
    }
    s_bright_saved = default_percent;
    s_bright_nvs = nc_state_add(&(nc_state_desc_t){
        .name = "disp.bright",
        .persist = NC_ST_PERSIST_NVS,
        .writer = NC_ST_BY_USER,
        .value = &s_bright_saved,
        .size = sizeof(s_bright_saved),
        .nvs_ns = "display",
        .nvs_key = "bright",
    });
    if (s_bright_nvs != NULL) {
        const esp_err_t le = nc_state_load_one(s_bright_nvs);
        if (le != ESP_OK) {
            ESP_LOGW(TAG, "亮度持久值讀取失敗（%s）→ 用 config 預設 %u%%",
                     esp_err_to_name(le), (unsigned)default_percent);
        }
        s_bright_nvs_ready = true;
    } else {
        ESP_LOGE(TAG, "亮度持久化登記失敗 → 只用 RAM（reboot 會回 config 預設）");
    }
    const esp_err_t e = nc_tft_set_brightness(s_bright_saved);
    ESP_LOGI(TAG, "背光亮度：%u%%（%s、%s）", (unsigned)s_bright_saved,
             s_bright_nvs_ready ? "NVS" : "RAM",
             nc_tft_pwm_backlight() ? "PWM" : "GPIO 兩級");
    return e;
}

esp_err_t nc_display_brightness_apply(uint8_t percent, bool persist)
{
    if (percent > 100u) {
        percent = 100u;
    }
    nc_display_brightness_changed();     // lvgl_task（如有）會 set s_force_full_band
    s_bright_pending = (int)percent;     // 硬件由 render_task 套用
    if (s_bright_nvs_ready) {
        s_bright_saved = percent;
        (void)nc_state_set(s_bright_nvs, &s_bright_saved, NC_ST_BY_USER);
        if (persist) {
            const esp_err_t ce = nc_state_commit();
            if (ce != ESP_OK) {
                ESP_LOGE(TAG, "亮度寫 NVS 失敗：%s", esp_err_to_name(ce));
                return ce;
            }
        }
    }
    return ESP_OK;
}

uint8_t nc_display_brightness_get(void)
{
    return s_bright_saved;              // 快取；實際 PWM 由 render_task 更新
}

int nc_display_take_brightness(void)
{
    const int b = s_bright_pending;
    if (b >= 0) {
        s_bright_pending = -1;
    }
    return b;
}
