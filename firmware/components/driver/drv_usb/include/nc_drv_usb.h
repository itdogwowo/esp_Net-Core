// USB CDC raw 寫入（production）：lab 量測指令唔再直接碰 TinyUSB。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// itf：0 = CDC_ACM_0、1 = CDC_ACM_1（只喺 CONFIG_TINYUSB_CDC_COUNT >= 2 有意義）
size_t nc_usb_cdc_write(uint8_t itf, const uint8_t *data, size_t len);
bool   nc_usb_cdc_flush(uint8_t itf, uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif
