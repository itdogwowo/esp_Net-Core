// nc_tft_bus.h — 渲染器 ↔ 總線 backend 的契約。
//
// 渲染器（nc_tft.c）只識「送一條命令」「送 RAMWR＋像素」兩種動作；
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
    NC_TFT_LINK_SPI = 0,   // nc_spi_bus（1/2/4/8 線自動）
    NC_TFT_LINK_I80 = 1,   // nc_i80_drv（R2）
    NC_TFT_LINK_RGB = 2,   // P4 等（R3）
    NC_TFT_LINK_DSI = 3,
} nc_tft_bus_kind_t;

// 總線能力（2026-12-09 契約 v2）：
//   命令型（SPI／I80）：WINDOW_CMD——renderer 要 CASET／RASET／RAMWR；
//   framebuffer 型（RGB／DSI）：FRAMEBUF——set_window 只記 rect（或者 no-op），
//   write_pixels 直接 blit 入 frame buffer，present() 等 vsync。
#define NC_TFT_BUS_CAP_WINDOW_CMD (1u << 0)
#define NC_TFT_BUS_CAP_FRAMEBUF   (1u << 1)
#define NC_TFT_BUS_CAP_ASYNC      (1u << 2)   // write_pixels 可以非同步（token）
#define NC_TFT_BUS_CAP_TE         (1u << 3)   // 有 TE／vsync 可等

// window 語義資料（由 panel descriptor 提供；backend 只負責送）。
// 命令型：caset／raset 命令＋xy_bytes＋offset；framebuffer 型：只用 x/y/w/h。
typedef struct {
    uint8_t  caset;
    uint8_t  raset;
    uint8_t  ramwr;
    uint8_t  xy_bytes;       // 1 = 8-bit 座標；2 = 16-bit
    uint16_t x_off;
    uint16_t y_off;
} nc_tft_window_t;

typedef struct {
    const char *name;                 // "spi"/"i80"（log／status 用）
    nc_tft_bus_kind_t kind;
    uint32_t caps;                    // NC_TFT_BUS_CAP_*
    void *ctx;

    esp_err_t (*cmd)(void *ctx, uint8_t cmd, const uint8_t *param, size_t n);
    // 命令型：送 CASET／RASET（唔送 RAMWR——RAMWR 由 write_pixels 帶）。
    // framebuffer 型：記住要 blit 的 rect（唔送命令）。可以 NULL（舊 backend／mock）。
    esp_err_t (*set_window)(void *ctx, const nc_tft_window_t *win,
                            int x, int y, int w, int h);
    esp_err_t (*write_pixels)(void *ctx, uint8_t ramwr_cmd, const void *buf, size_t bytes);
    // framebuffer 型：把已寫入 frame buffer 的 rect 推上屏／等 vsync。可 NULL。
    esp_err_t (*present)(void *ctx);
    // 非同步 backend：等最後一筆 write_pixels／present 完成。可 NULL（同步）。
    esp_err_t (*wait_idle)(void *ctx);
    // 串流 frame（可選）：begin（acquire bus＋RAMWR）→ chunk（每次 DMA）→ end。
    // 有實作時 render 可以用 chunk ring，唔使一次性連續大 buffer。可 NULL（退回 write_pixels）。
    esp_err_t (*frame_begin)(void *ctx, uint8_t ramwr_cmd);
    esp_err_t (*frame_chunk)(void *ctx, const void *buf, size_t bytes, bool last);
    esp_err_t (*frame_end)(void *ctx);
    uint8_t   (*lanes)(void *ctx);    // data line 數（1/2/4/8；I80 = 8/16）
    bool      (*has_dc)(void *ctx);   // 4-wire SPI 用 DC；QSPI／I80 用 WR 相位
} nc_tft_bus_ops_t;

static inline bool nc_tft_bus_has(const nc_tft_bus_ops_t *ops, uint32_t cap)
{
    return ops != NULL && (ops->caps & cap) != 0;
}

#ifdef __cplusplus
}
#endif
