// nc_render_bus.h — 渲染器 ↔ 總線 backend 的契約。
//
// 渲染器（nc_renderer.c）只識「送一條命令」「送 RAMWR＋像素」兩種動作；
// 總線細節（SPI 4-wire／QSPI／I80／RGB／DSI）由各自 backend 實作。
//
// backend 責任：
//   · cmd()          ：一個 panel command 相位（cmd＋可選 params）；
//                       SPI：1-lane＋DC 用 DC 分相位；QSPI 用 0x02 opcode＋addr。
//   · write_pixels() ：RAMWR 前導＋像素資料，占一次完整 transaction（CS 保持到完）。
//   · lanes()/has_dc()：俾 renderer 同 descriptor 交叉核對（唔啱就大聲拒絕，避免用錯協議）。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NC_RENDER_BUS_SPI = 0,   // nc_spi_bus（1/2/4/8 線自動）
    NC_RENDER_BUS_I80 = 1,   // nc_i80_drv（R2）
    NC_RENDER_BUS_RGB = 2,   // P4 等（R3）
    NC_RENDER_BUS_DSI = 3,
} nc_render_bus_kind_t;

typedef struct {
    const char *name;                 // "spi"/"i80"（log／status 用）
    nc_render_bus_kind_t kind;
    void *ctx;

    esp_err_t (*cmd)(void *ctx, uint8_t cmd, const uint8_t *param, size_t n);
    esp_err_t (*write_pixels)(void *ctx, uint8_t ramwr_cmd, const void *buf, size_t bytes);
    uint8_t   (*lanes)(void *ctx);    // data line 數（1/2/4/8；I80 = 8/16）
    bool      (*has_dc)(void *ctx);   // 4-wire SPI 用 DC；QSPI／I80 用 WR 相位
} nc_render_bus_ops_t;

#ifdef __cplusplus
}
#endif
