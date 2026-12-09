// panel_ctrl_gpio.c — 預設面板控制實作：RST GPIO＋背光 GPIO／LEDC PWM。
//
// 呢個檔係 nc_panel_ctrl_ops_t 的「直接 GPIO」版本；board 有 expander／PMIC
// 就自己提供 ops，renderer 完全唔使改。
#include "nc_panel_ctrl.h"

#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_log.h"

#define TAG "panel_ctrl"

typedef struct {
    int      pin_rst;
    int      pin_bl;
    bool     active_high;
    bool     pwm;
    uint8_t  timer;
    uint8_t  channel;
} ctrl_gpio_t;

static void gpio_out_init(int pin, int level)
{
    if (pin < 0) {
        return;
    }
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << pin,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    (void)gpio_config(&io);
    (void)gpio_set_level((gpio_num_t)pin, level ? 1 : 0);
}

static esp_err_t ctrl_reset(void *ctx, bool level)
{
    ctrl_gpio_t *c = (ctrl_gpio_t *)ctx;
    if (c == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (c->pin_rst < 0) {
        return ESP_OK;
    }
    return gpio_set_level((gpio_num_t)c->pin_rst, level ? 1 : 0) == ESP_OK
               ? ESP_OK : ESP_FAIL;
}

static esp_err_t ctrl_backlight(void *ctx, bool on, uint8_t percent)
{
    ctrl_gpio_t *c = (ctrl_gpio_t *)ctx;
    if (c == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (c->pin_bl < 0) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    const uint8_t pct = (!on) ? 0 : (percent > 100u ? 100u : percent);
    if (!c->pwm) {
        const int level = (pct > 0) ? (c->active_high ? 1 : 0)
                                    : (c->active_high ? 0 : 1);
        return gpio_set_level((gpio_num_t)c->pin_bl, level) == ESP_OK
                   ? ESP_OK : ESP_FAIL;
    }
    uint32_t duty = ((uint32_t)pct * 1023u) / 100u;
    if (!c->active_high) {
        duty = 1023u - duty;      // 低有效：反相 duty
    }
    (void)ledc_set_duty(LEDC_LOW_SPEED_MODE, (ledc_channel_t)c->channel, duty);
    (void)ledc_update_duty(LEDC_LOW_SPEED_MODE, (ledc_channel_t)c->channel);
    return ESP_OK;
}

static bool ctrl_pwm_capable(void *ctx)
{
    ctrl_gpio_t *c = (ctrl_gpio_t *)ctx;
    return c != NULL && c->pwm;
}

static void ctrl_destroy(void *ctx)
{
    free(ctx);
}

esp_err_t nc_panel_ctrl_gpio_create(int pin_rst, int pin_bl, bool bl_active_high,
                                    nc_panel_ctrl_ops_t *out)
{
    if (out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    ctrl_gpio_t *c = calloc(1, sizeof(*c));
    if (c == NULL) {
        return ESP_ERR_NO_MEM;
    }
    c->pin_rst = pin_rst;
    c->pin_bl = pin_bl;
    c->active_high = bl_active_high;

    gpio_out_init(pin_rst, 1);     // RST 預設 high
    if (pin_bl >= 0) {
        gpio_out_init(pin_bl, bl_active_high ? 0 : 1);   // 預設熄
        // LEDC PWM：channel／timer 衝突就試下一組，最後 fallback GPIO。
        for (uint8_t t = 0; t < 4 && !c->pwm; t++) {
            ledc_timer_config_t tc = {
                .speed_mode = LEDC_LOW_SPEED_MODE,
                .duty_resolution = LEDC_TIMER_10_BIT,
                .timer_num = (ledc_timer_t)t,
                .freq_hz = 5000,
                .clk_cfg = LEDC_AUTO_CLK,
            };
            if (ledc_timer_config(&tc) != ESP_OK) {
                continue;
            }
            for (uint8_t ch = 0; ch < 4; ch++) {
                ledc_channel_config_t cc = {
                    .gpio_num = pin_bl,
                    .speed_mode = LEDC_LOW_SPEED_MODE,
                    .channel = (ledc_channel_t)ch,
                    .intr_type = LEDC_INTR_DISABLE,
                    .timer_sel = (ledc_timer_t)t,
                    .duty = 0,
                    .hpoint = 0,
                };
                if (ledc_channel_config(&cc) == ESP_OK) {
                    c->pwm = true;
                    c->timer = t;
                    c->channel = ch;
                    break;
                }
            }
        }
        if (c->pwm) {
            ESP_LOGI(TAG, "背光調光：LEDC timer %u／channel %u、5 kHz、10-bit（GPIO %d）",
                     (unsigned)c->timer, (unsigned)c->channel, pin_bl);
        } else {
            ESP_LOGW(TAG, "背光 LEDC 配置失敗 → 只有 GPIO 開／關（亮度 0%%／100%%）");
        }
    }

    out->ctx = c;
    out->reset = ctrl_reset;
    out->backlight = ctrl_backlight;
    out->pwm_capable = ctrl_pwm_capable;
    out->wait_te = NULL;
    out->destroy = ctrl_destroy;
    return ESP_OK;
}
