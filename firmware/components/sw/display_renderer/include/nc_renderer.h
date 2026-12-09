// nc_renderer.h — 顯示渲染器（所有總線共用）。
//
// 用家定案（2026-12-06）：「型號差異只有初始化指令、顯示指令、設定模式，可以用文件表達；
// 所有總線都應該透過渲染器來顯示。」
//
// 架構：
//   LVGL／UI／JPEG… → nc_renderer_draw_bitmap()（native RGB565）
//        → 讀 panel descriptor（ports/_panels/<ID>.json，pack 入 firmware；FAT 可覆蓋）
//        → set_window（descriptor regs.caset/raset + offset）
//        → backend write_pixels（SPI/QSPI/I80…）
//
// 渲染器唔識 pixel／LED／NC4；唔直接寫 register（交 backend）。
// 腳位仍然只在 wiring.json；descriptor 冇腳位。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "nc_panel_ctrl.h"
#include "nc_render_bus.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NC_RENDER_FMT_RGB565_LE = 0,   // ESP32 native（LVGL buffer）
    NC_RENDER_FMT_RGB565_BE = 1,   // ST7789 等 SPI 面板
    NC_RENDER_FMT_RGB888    = 2,   // 暫未支援繪製
} nc_render_fmt_t;

typedef struct {
    const char                  *panel_id;   // descriptor id（driver.json TFT.profile）
    const nc_render_bus_ops_t   *bus;        // backend（由 nc_render_bus_spi_install 等建立）
    const nc_panel_ctrl_ops_t   *ctrl;       // 控制腳（RST／背光／TE）；NULL = 預設 GPIO/LEDC
    int                          pin_rst;    // ctrl==NULL 時用（renderer 創預設 ctrl）
    int                          pin_bl;     // 同上
    // 模式 override：-1 = 用 descriptor 預設（board 可改 rotation 等）
    int8_t                       rotation;
    int8_t                       color_order; // 0=RGB 1=BGR
    int8_t                       invert;
    int8_t                       init_variant;
} nc_renderer_cfg_t;

esp_err_t nc_renderer_install(const nc_renderer_cfg_t *cfg);
void      nc_renderer_uninstall(void);
bool      nc_renderer_ready(void);

// RST → init sequence（含 variants／inversion）→ 全屏 window。可重複呼叫。
esp_err_t nc_renderer_init(void);
esp_err_t nc_renderer_backlight(bool on);
// 背光亮度（0–100）。有 LEDC PWM 就真調光；冇就 0/100 兩級（明示 fallback）。
esp_err_t nc_renderer_set_brightness(uint8_t percent);
uint8_t   nc_renderer_brightness(void);
bool      nc_renderer_pwm_backlight(void);

// 渲染器只認「一塊已經處理好嘅 buffer」：rect＋format＋像素指標。
// format 一定要等於 panel descriptor 要求（stage 負責轉）；唔配就拒絕（唔會靜默轉）。
typedef struct {
    const void *pixels;
    uint16_t    x, y, w, h;
    uint8_t     format;      // nc_render_fmt_t
} nc_renderer_frame_t;

esp_err_t nc_renderer_submit(const nc_renderer_frame_t *frame);

// 分開版：set_window（view 座標，renderer 加 offset）＋寫像素（RAMWR＋資料）。
esp_err_t nc_renderer_set_window(int x0, int y0, int x1, int y1);
esp_err_t nc_renderer_write_pixels(const void *pixels, size_t bytes);

// 尺寸／模式
uint16_t  nc_renderer_raw_width(void);
uint16_t  nc_renderer_raw_height(void);
uint16_t  nc_renderer_view_width(void);
uint16_t  nc_renderer_view_height(void);
uint8_t   nc_renderer_rotation(void);
uint8_t   nc_renderer_madctl(void);
uint8_t   nc_renderer_color_format(void);
bool      nc_renderer_qspi(void);
const char *nc_renderer_panel_id(void);
const char *nc_renderer_panel_src(void);   // "fat"／"embed"

// 帳面
uint32_t  nc_renderer_draws(void);
uint32_t  nc_renderer_pixels(void);
uint32_t  nc_renderer_fail(void);
const char *nc_renderer_last_err(void);

#ifdef __cplusplus
}
#endif
