// nc_tft_drv.h — 顯示面板驅動（panel-agnostic）：初始化序列＋視窗＋送像素。
//
// 這一層只知道「一塊 TFT 面板」同它的初始化資料：
//   · 用 hardware 層的哪條 SPI bus（由 bus index 引用）、CS／DC／RST／背光腳；
//   · profile（ST7789 等）＝純資料表；驅動本身唔識具體型號；
//   · 送一張 RGB565 **big-endian** 圖到 (x,y,w,h) 視窗。
//
// 唔知道 LVGL／UI／畫面內容 —— 那些是 ui_port 的事。
// 唔知道 SPI 點運作 —— 那些是 drv_spi（nc_spi_bus）的事。
//
// 自動行為（唔使 config 揀 mode）：
//   · SPI bus 1 條 data＋有 DC → 傳統 4-wire SPI（cmd/param/data 用 DC 分相位）
//   · SPI bus 2/4/8 條 data 冇 DC → QSPI/OPI 面板協議（nc_spi_bus 自動處理 opcode）
//   · MADCTL 由 rotation／color_order 算出，driver 只送一次（UI 層唔准再送，
//     否則會 double-rotate —— 舊專案踩過）。
//
// 顏色：輸入 buffer 係 RGB565 **big-endian**（ST7789 要 BE）；
//       LVGL 的 native 小端 buffer 要在 ui_port 的 flush 前 swap。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "nc_spi_bus.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NC_TFT_COLOR_RGB = 0,
    NC_TFT_COLOR_BGR = 1,
} nc_tft_color_order_t;

typedef struct {
    // SPI 匯流排硬體（由 hardware 層的 SPI.list[index] 填；腳位永遠只在 hardware 層）。
    // 1/2/4/8 條 data 由 spi.n_data 決定 → 線寬／協議自動切換。
    nc_spi_bus_cfg_t spi;
    int       cs;           // -1 = 由 bus 自己（唔建議）
    int       dc;           // -1 = QSPI（冇 DC）
    int       rst;          // -1 = 冇硬體 reset（只送軟 reset）
    int       bl;           // -1 = 冇背光控制
    uint16_t  width;        // 面板 raw 闊（直向，例 240）
    uint16_t  height;       // 面板 raw 高（直向，例 320）
    uint8_t   rotation;     // 0／90／180／270（90／270＝橫屏；UI 座標＝轉後尺寸）
    uint8_t   color_order;  // nc_tft_color_order_t
    uint8_t   invert;       // 1 = 送 0x21（inversion on）
    uint8_t   init_variant; // profile 的初始化深度（ST7789：0–3）
    // 0 = 由 driver 按 rotation/color_order 算 MADCTL；
    // 非 0 = 直接用這個值（例外用途；用咗就唔好再由 UI 送）。
    uint8_t   madctl_override;
    const char *profile;    // "ST7789"；NULL = 預設 ST7789
} nc_tft_drv_cfg_t;

esp_err_t nc_tft_drv_install(const nc_tft_drv_cfg_t *cfg);
void      nc_tft_drv_uninstall(void);
bool      nc_tft_drv_ready(void);

// 硬體 reset → init 序列 → set_window(全屏)。可以重複呼叫（重新初始化）。
esp_err_t nc_tft_init(void);
esp_err_t nc_tft_backlight(bool on);

// 設定視窗（UI 座標；rotation 90/270 時闊高已經係轉後）。
esp_err_t nc_tft_set_window(int x0, int y0, int x1, int y1);
// 送 RGB565 big-endian 圖到視窗（內部會 set_window）。
esp_err_t nc_tft_draw_bitmap(int x, int y, int w, int h, const void *rgb565_be);

// 直接送「RAMWR＋像素」而唔重設視窗（LVGL partial flush 已 set_window 時用）。
esp_err_t nc_tft_write_pixels(const void *rgb565_be, size_t bytes);

// 例外：直接送 MADCTL（正常唔應該用；用咗要自己保證 UI 層冇再送）。
esp_err_t nc_tft_set_madctl(uint8_t madctl);

uint16_t  nc_tft_raw_width(void);
uint16_t  nc_tft_raw_height(void);
uint16_t  nc_tft_view_width(void);    // rotation 後（UI 用）
uint16_t  nc_tft_view_height(void);
uint8_t   nc_tft_rotation(void);
uint8_t   nc_tft_madctl(void);
const char *nc_tft_profile_name(void);
int       nc_tft_bus_index(void);
bool      nc_tft_qspi(void);

uint32_t  nc_tft_draws(void);
uint32_t  nc_tft_pixels(void);
uint32_t  nc_tft_fail(void);
const char *nc_tft_last_err(void);

#ifdef __cplusplus
}
#endif
