// nc_render_i80.h — I80（LCD_CAM 8080 並口）總線 backend（渲染器用）。
//
// 同 SPI backend 一樣實作 nc_render_bus_ops_t；renderer 唔知係並口。
// 同步語義：cmd 用 esp_lcd tx_param（送完才回）；pixels 分 slot_bytes chunk 入 DMA
// 槽、RAMWR 前導，逐 chunk 等 slot_done（partial flush 25.6 KB → 7 筆 @4 KB）。
//
// ⚠ 需要預設 esp_lcd 版 drv_i80；CONFIG_NETCORE_PIXEL_I80_DIRECT（LED lane 直驅）
//   唔支援面板命令相位（install 會回 NOT_SUPPORTED）。
#pragma once

#include "esp_err.h"
#include "nc_render_bus.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const int8_t *data;     // D0..D(width-1)；腳位來自 hardware.json I80.list[]
    uint8_t    bus_width;   // 8 或 16
    int        wr;          // WR／PCLK
    int        dc;          // D/C（I80 必要）
    int        cs;          // TFT CS；-1 = 無
    uint32_t   pclk_hz;     // 面板 PCLK
    uint32_t   slot_bytes;  // 0 = 預設 4096
    uint8_t    slots;       // 0 = 預設 3（2..3）
} nc_render_i80_cfg_t;

esp_err_t nc_render_bus_i80_install(const nc_render_i80_cfg_t *cfg,
                                    const nc_render_bus_ops_t **ops,
                                    void **ctx);
void nc_render_bus_i80_uninstall(void *ctx);

#ifdef __cplusplus
}
#endif
