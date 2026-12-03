// nc_spi_drv.h — SPI 主機驅動：只推位元流，唔知係燈、面板抑或 sensor。
//
// 這一層**只知道硬體**：
//   · 一條 SPI host（SPI2／SPI3）、MOSI／SCLK／CS、時鐘、SPI mode；
//   · 幾個 DMA 槽、每個槽幾多 byte；
//   · 送出去、送完，把緩衝交回。
// 唔知道像素、燈、WS2812、環、任務 —— 那些是上層的事。
//
// 2026-12-03 由 `drv_spi_led` 改名：同 `drv_i80` 一樣，driver 係通用周邊，
// 「用 SPI 推 WS2801／APA102」是**應用層**的決定（見 render_task 的
// nc_pixel_backend_spi.c）。舊名把應用寫進 driver，違反分層。
//
// 使用次序（上層 adapter 負責）：
//   install(cfg) → 拿 slot_buf(i) 填資料 → submit(i, bits) → 可重用
//
// 目前只有 TX（MOSI）。MISO 讀取等真有第二個使用者才加，唔預先留空殼。
//
// 阻塞語義：`submit()` 是**同步**的（spi_device_transmit 回來＝整筆送完），
// 回 true 就代表 DMA 已完成、槽可以即刻重用。同 `nc_i80_drv_*` 的
// submit／slot_done 非同步契約唔同 —— 嗰個要等 DMA 完成回呼。
// 理由：SPI 燈鏈都細（幾百 B），同步送出 < 1 ms；要非同步化時再照 i80 加
// slot_done，唔好現在留一個冇人驗過的「假非同步」。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NC_SPI_DRV_SLOTS_MAX 3

typedef struct {
    int      pin_mosi;
    int      pin_sclk;
    int      pin_cs;        // -1 = 冇 CS
    int      host;          // SPI2_HOST / SPI3_HOST（-1 = 自動）
    uint32_t clock_hz;
    uint32_t slot_bytes;    // 每槽 buffer 大小（= ceil(bits/8)）
    uint8_t  slots;         // 2..NC_SPI_DRV_SLOTS_MAX
    uint8_t  mode;          // SPI mode 0..3（0 = 舊行為；APA102／WS2801 都用 0）
} nc_spi_drv_cfg_t;

esp_err_t nc_spi_drv_install(const nc_spi_drv_cfg_t *cfg);
void      nc_spi_drv_uninstall(void);
bool      nc_spi_drv_ready(void);

int       nc_spi_drv_slots(void);
uint32_t  nc_spi_drv_slot_bytes(void);
uint8_t  *nc_spi_drv_slot_buf(int slot);

// 同步送出 slot 的前 bits 個位（MSB first，spi_device_transmit）。回 true = 送完。
bool      nc_spi_drv_submit(int slot, uint32_t bits);

uint32_t  nc_spi_drv_submitted(void);
uint32_t  nc_spi_drv_fail(void);
uint32_t  nc_spi_drv_clock(void);

#ifdef __cplusplus
}
#endif
