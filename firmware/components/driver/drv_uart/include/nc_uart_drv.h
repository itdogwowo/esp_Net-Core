// UART 迴路驅動器（只有一組實例：測試用的 TX/RX 迴路）。
//
// 這一層只做「一條 UART 匯流排怎樣收、怎樣發」：
//   · 安裝 driver、設參數、設腳位
//   · read：阻塞到第一個 byte 到，之後把環裡現有的一次搬走（唔等填滿）
//   · write：整幀寫入 driver 的 TX 環
//
// **唔知道** NC4、唔知道路由、唔知道 SD 佔用腳位（那些由組裝層 main.c 決定）。
// 對照舊專案 `slave/driver/uart_drv.py`。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int port;          // UART_NUM_0/1/2
    int tx_pin;
    int rx_pin;
    uint32_t baud;
    int rx_ring;       // driver RX 環大小
    int tx_ring;       // driver TX 環大小
    int en_pin;        // RS485 DE/RE；-1 = 純 UART
    uint16_t en_settle_ms;
    bool loopback;     // 測試用：UART 內部 TX→RX loopback（驗 RX／回音）
    // 單線半雙工：TX 用 open-drain（只拉低、idle 靠外部 pull-up 拉高）。
    // `rx_pin == tx_pin` 就係「一支腳一線」的單線模式（IDF 會用 GPIO matrix
    // 同時 route TX 出／RX 入；本驅動會幫那支腳開 internal pull-up 做基本 idle）。
    bool open_drain;
    // 反相（2026-11-30）：AO3400 N-MOSFET 單線驅動（G=TX、D=RX=bus、pull-up）
    // 會把 TX 反相 → invert_tx=1；bus 上是標準 UART → invert_rx 通常 0。
    bool invert_tx;
    bool invert_rx;
} nc_uart_drv_cfg_t;

// 安裝（idempotent：已安裝就回 ESP_OK）。
esp_err_t nc_uart_drv_install(const nc_uart_drv_cfg_t *cfg, uint32_t baud);

// 已安裝？（未安裝時 read 回 0、write 回 -1，呼叫端可以照跑）
bool nc_uart_drv_ready(void);
int  nc_uart_drv_port(void);
uint32_t nc_uart_drv_baud(void);

// 給 nc4_bus_cfg_t.read 用：回 bytes、-1 = 錯誤。
int nc_uart_drv_read(void *arg, uint8_t *buf, size_t cap);

// 給 nc4_link / 測試用：回寫入 bytes、-1 = 未安裝。
int nc_uart_drv_write(const uint8_t *frame, size_t len);

// 給 nc4_bus_cfg_t.send 用（整幀語義）。
esp_err_t nc_uart_drv_send(void *arg, const uint8_t *frame, size_t len);

#ifdef __cplusplus
}
#endif
