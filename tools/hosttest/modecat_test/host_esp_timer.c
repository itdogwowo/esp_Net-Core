// host_esp_timer.c — esp_timer shim 實作（見 include/esp_timer.h）。
#include "esp_timer.h"

static int64_t s_us;

int64_t esp_timer_get_time(void)
{
    return s_us;
}

void host_esp_timer_advance(int64_t us)
{
    s_us += us;
}

void host_esp_timer_reset(void)
{
    s_us = 0;
}
