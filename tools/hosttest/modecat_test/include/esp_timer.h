// 測試用 esp_timer.h shim：模式目錄只用 esp_timer_get_time() 做落盤節流。
// 時間由測試推（host_esp_timer_advance），唔用真時鐘——測試要可重現。
#pragma once

#include <stdint.h>

int64_t esp_timer_get_time(void);
// 測試專用：把假時鐘推前 us 微秒（唔屬於 firmware API）。
void host_esp_timer_advance(int64_t us);
void host_esp_timer_reset(void);
