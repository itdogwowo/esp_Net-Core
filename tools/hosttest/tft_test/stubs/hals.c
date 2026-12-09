// renderer host test 的 HAL 實作：GPIO 電平／delay 全部記錄落嚟。
#include <string.h>

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "freertos/task.h"

int g_gpio_level[64];
int g_gpio_sets;
uint32_t g_delay_ms_total;
uint32_t g_ledc_duty;
int g_ledc_timer_cfg;
int g_ledc_channel_cfg;

esp_err_t gpio_config(const gpio_config_t *cfg)
{
    (void)cfg;
    return ESP_OK;
}

esp_err_t gpio_set_level(gpio_num_t pin, uint32_t level)
{
    if (pin >= 0 && pin < 64) {
        g_gpio_level[pin] = (int)level;
    }
    g_gpio_sets++;
    return ESP_OK;
}

void vTaskDelay(TickType_t ticks)
{
    g_delay_ms_total += (uint32_t)ticks;
}

esp_err_t ledc_timer_config(const ledc_timer_config_t *cfg)
{
    (void)cfg;
    g_ledc_timer_cfg++;
    return ESP_OK;
}

esp_err_t ledc_channel_config(const ledc_channel_config_t *cfg)
{
    (void)cfg;
    g_ledc_channel_cfg++;
    return ESP_OK;
}

esp_err_t ledc_set_duty(ledc_mode_t mode, ledc_channel_t ch, uint32_t duty)
{
    (void)mode;
    (void)ch;
    g_ledc_duty = duty;
    return ESP_OK;
}

esp_err_t ledc_update_duty(ledc_mode_t mode, ledc_channel_t ch)
{
    (void)mode;
    (void)ch;
    return ESP_OK;
}
