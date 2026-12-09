// nc_spi_bus.h — 通用 SPI／Dual／Quad／Octal 匯流排＋device（**唔綁 LCD／任何應用**）。
//
// 這一層只知道硬體：
//   · 一條 host（SPI2／SPI3）、SCLK＋1/2/4/8 條 data、可選 MISO／WP／HD；
//   · 每個 device 一條 CS、可選 DC、時鐘、SPI mode、queue 深度；
//   · 兩個操作：command（cmd＋params）同 frame（RAMWR＋像素資料）。
//
// 唔知道像素、面板、LVGL、WS2812 —— 那些是上層（tft／render 後端）的事。
//
// 「線寬／協議自動切換」規則（2026-12-05 定案，唔使喺 config 揀 mode）：
//   bus data 線 = 1、device 有 DC  → 傳統 4-wire SPI：cmd 時 DC=0、params/data DC=1
//   bus data 線 = 1、device 冇 DC  → 純串流（燈鏈／sensor）
//   bus data 線 = 2/4/8、冇 DC    → QSPI/OPI 面板協議（Waveshare RM67162／SH8601 類）：
//                                    command：opcode 0x02＋addr = cmd<<8（單線）＋params（單線）
//                                    frame  ：opcode 0x32＋addr = ramwr<<8（單線）＋像素（多線）
//   bus data 線 >=2、有 DC        → 以 DC 為準，data 多線（少見但保留）
//
// 使用次序（tft 等上層負責）：
//   nc_spi_bus_install(&bus_cfg, &bus) → nc_spi_dev_add(bus, &dev_cfg, &dev)
//   → nc_spi_dev_cmd(dev, cmd, params, nparams)    （視窗／初始化命令）
//   → nc_spi_dev_frame(dev, 0x2C, pixels, bytes)   （RAMWR＋整幀／局部資料）
//
// 同步語義（M1）：`..._cmd()`／`..._frame()` 回來＝整筆送完（CS 已放）。
// 非同步 DMA 版本（flush 同 render 重疊）係 M1b，契約會另加，唔會偷偷改語義。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NC_SPI_LANES_MAX 8
#define NC_SPI_BUS_MAX   2
#define NC_SPI_DEV_MAX   4

typedef struct {
    int      host;                   // SPI2_HOST／SPI3_HOST；-1 = 自動（SPI2）
    int      sck;                    // SCLK（必填）
    int      data[NC_SPI_LANES_MAX]; // data[0]=MOSI；1/2/4/8 條 → 線寬；-1 = 未用
    uint8_t  n_data;                 // 有效 data 線數（1／2／4／8）
    int      miso;                   // 1-lane 全雙工用；-1 = 無
    int      quadwp;                 // -1 = 由 data[2] 推
    int      quadhd;                 // -1 = 由 data[3] 推
    uint32_t clock_hz;               // bus 預設時鐘（device 可以覆蓋）
    uint8_t  mode;                   // SPI mode 0..3
    uint32_t max_transfer;           // 0 = 32768（IDF 單筆上限）
} nc_spi_bus_cfg_t;

typedef struct nc_spi_bus_s nc_spi_bus_t;

typedef struct {
    int      cs;                     // -1 = 冇 CS（唔建議：半雙工共享 bus 會撞）
    int      dc;                     // -1 = 冇 DC（QSPI 協議）
    uint32_t clock_hz;               // 0 = 跟 bus
    uint8_t  mode;                   // 0..3
    uint8_t  queue_depth;            // 2..8；0 = 2
} nc_spi_dev_cfg_t;

typedef struct nc_spi_dev_s nc_spi_dev_t;

// ── bus ──
esp_err_t     nc_spi_bus_install(const nc_spi_bus_cfg_t *cfg, nc_spi_bus_t **out);
void          nc_spi_bus_uninstall(nc_spi_bus_t *bus);
bool          nc_spi_bus_ready(const nc_spi_bus_t *bus);
uint8_t       nc_spi_bus_lanes(const nc_spi_bus_t *bus);
uint32_t      nc_spi_bus_clock(const nc_spi_bus_t *bus);
int           nc_spi_bus_count(void);
nc_spi_bus_t *nc_spi_bus_at(int index);

// ── device ──
esp_err_t     nc_spi_dev_add(nc_spi_bus_t *bus, const nc_spi_dev_cfg_t *cfg,
                             nc_spi_dev_t **out);
void          nc_spi_dev_remove(nc_spi_dev_t *dev);
bool          nc_spi_dev_qspi(const nc_spi_dev_t *dev);
int           nc_spi_dev_cs(const nc_spi_dev_t *dev);
int           nc_spi_dev_dc(const nc_spi_dev_t *dev);

// command（cmd＋可選 params）：1-lane 用 DC 分相位；QSPI 用 0x02 寫命令＋addr。
// 完成＝整段送完、CS 已放。
esp_err_t     nc_spi_dev_cmd(nc_spi_dev_t *dev, uint32_t cmd,
                             const void *params, size_t nparams);

// frame（RAMWR＋像素資料）：1-lane 用 DC 分相位；QSPI 用 0x32＋addr 前導再送多線資料。
// 完成＝整幀送完、CS 已放（同步）。data 要 DMA-capable 或 driver 會臨時搬。
esp_err_t     nc_spi_dev_frame(nc_spi_dev_t *dev, uint32_t ramwr_cmd,
                               const void *data, size_t len);

// 原始位元流（MSB-first）：燈鏈／sensor 用；CS 每筆自動拉低／放開、唔用 DC。
esp_err_t     nc_spi_dev_raw_tx(nc_spi_dev_t *dev, const void *buf, size_t bits);

// 串流 frame：begin（acquire bus＋RAMWR）→ chunk（逐塊 DMA，最後一塊放 CS）→ end。
// 用途：LCD band/chunk 編碼器；唔需要 caller 有連續大 buffer。CS 喺 begin..end 保持。
// buf 要 DMA-capable（internal）；external buffer 會行 PSRAM 直 DMA（有 underflow 風險）。
esp_err_t     nc_spi_dev_frame_begin(nc_spi_dev_t *dev, uint32_t ramwr_cmd);
esp_err_t     nc_spi_dev_frame_chunk(nc_spi_dev_t *dev, const void *buf,
                                     size_t len, bool last);
esp_err_t     nc_spi_dev_frame_end(nc_spi_dev_t *dev);

// 帳面（status 用）
uint32_t      nc_spi_dev_submitted(const nc_spi_dev_t *dev);
uint32_t      nc_spi_dev_fail(const nc_spi_dev_t *dev);

#ifdef __cplusplus
}
#endif
