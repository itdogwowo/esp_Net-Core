// nc_renderer_panel.h — panel descriptor（JSON）→ struct（內部標頭）。
//
// 呢一層係純資料解析：只依賴 cJSON／string，冇 IDF／GPIO／SPI，
// 所以 host test 可以直接編佢驗 descriptor。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NC_PANEL_ID_MAX        24
#define NC_PANEL_DESC_MAX      64
#define NC_PANEL_INIT_MAX      40
#define NC_PANEL_VARIANT_MAX   24
#define NC_PANEL_PARAM_MAX     16
#define NC_PANEL_NAME_MAX      12
#define NC_PANEL_REG_MAX       16

typedef enum {
    NC_PANEL_TRANSPORT_SPI = 0,
    NC_PANEL_TRANSPORT_I80 = 1,
    NC_PANEL_TRANSPORT_RGB = 2,
    NC_PANEL_TRANSPORT_DSI = 3,
} nc_panel_transport_t;

typedef enum {
    NC_PANEL_FMT_RGB565_LE = 0,
    NC_PANEL_FMT_RGB565_BE = 1,
    NC_PANEL_FMT_RGB888    = 2,
} nc_panel_fmt_t;

typedef enum {
    NC_PANEL_OP_CMD = 0,     // 送 cmd（＋可選 params）
    NC_PANEL_OP_VARIANT,     // 展開 variants[init_variant]
    NC_PANEL_OP_INV,         // 按 invert 送 inv_on／inv_off
    NC_PANEL_OP_DELAY,       // 純延時
} nc_panel_op_t;

typedef enum {
    NC_PANEL_ARG_RAW = 0,    // data 由 descriptor 直接給
    NC_PANEL_ARG_MADCTL,     // 值由 rotation／color_order 計
    NC_PANEL_ARG_COLMOD,     // 值由 color_format 選 colmod_565／888
} nc_panel_arg_t;

typedef struct {
    uint8_t  cmd;
    uint8_t  len;
    uint8_t  data[NC_PANEL_PARAM_MAX];
    uint16_t delay_ms;
} nc_panel_cmd_t;

typedef struct {
    uint8_t  op;      // nc_panel_op_t
    uint8_t  arg;     // nc_panel_arg_t（OP_CMD 有意義）
    nc_panel_cmd_t c;
} nc_panel_init_t;

typedef struct {
    char     id[NC_PANEL_ID_MAX];
    char     desc[NC_PANEL_DESC_MAX];

    // transport
    uint8_t  transport;       // nc_panel_transport_t
    uint8_t  lanes;
    bool     dc;
    uint8_t  qspi_cmd_op;
    uint8_t  qspi_write_op;

    // 模式設定（默認值；renderer cfg 可以 override）
    uint16_t width;
    uint16_t height;
    uint16_t x_off;
    uint16_t y_off;
    uint8_t  rotation;
    uint8_t  color_order;     // 0=RGB 1=BGR
    uint8_t  invert;
    uint8_t  color_format;    // nc_panel_fmt_t
    uint8_t  init_variant;    // 0..3
    uint8_t  backlight_active;

    // MADCTL／COLMOD 對照
    uint8_t  madctl_rot[4];   // rotation 0/90/180/270 的 MADCTL 基底
    uint8_t  bgr_bit;
    uint8_t  colmod_565;
    uint8_t  colmod_888;

    // 顯示指令 regs
    uint8_t  reg_slpout;
    uint8_t  reg_madctl;
    uint8_t  reg_colmod;
    uint8_t  reg_caset;
    uint8_t  reg_raset;
    uint8_t  reg_ramwr;
    uint8_t  reg_inv_on;
    uint8_t  reg_inv_off;
    uint8_t  reg_dispon;
    uint8_t  xy_bytes;

    // 初始化序列＋變體
    nc_panel_init_t init[NC_PANEL_INIT_MAX];
    uint8_t  n_init;
    nc_panel_cmd_t  variants[4][NC_PANEL_VARIANT_MAX];
    uint8_t  n_variant[4];
} nc_panel_t;

// JSON → struct。成功 true；失敗 false 並填 err（可為 NULL）。
bool nc_panel_parse(const char *json, size_t len, nc_panel_t *out,
                    char *err, size_t errcap);

const char *nc_panel_transport_name(uint8_t t);

#ifdef __cplusplus
}
#endif
