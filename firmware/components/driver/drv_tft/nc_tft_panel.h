// nc_tft_panel.h — 面板 profile 表（內部標頭；驅動用，唔對外）。
//
// profile 係**純資料**：初始化序列、MADCTL 對照、COLMOD 值、支援尺寸。
// 換面板＝加一張表＋一個名，唔使改驅動邏輯。
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t cmd;
    uint8_t len;          // 參數 byte 數（0 = 冇參數）
    uint8_t data[16];
    uint16_t delay_ms;    // 送完之後等幾 ms
} nc_tft_cmd_t;

typedef struct {
    const char *name;
    uint16_t width;       // raw 闊（直向）
    uint16_t height;      // raw 高（直向）
    uint8_t colmod_565;   // 0x55 = RGB565
    uint8_t colmod_888;   // 0x66 = RGB888（暫未用）
    // rotation 0/90/180/270 對應的 MADCTL 基底（唔含 BGR bit）
    uint8_t madctl_rot[4];
    uint8_t bgr_bit;      // BGR 時 OR 落 MADCTL
    // 各 init 深度（variant 0–3）的額外命令；NULL = 冇
    const nc_tft_cmd_t *variant[4];
    size_t n_variant[4];
} nc_tft_profile_t;

extern const nc_tft_profile_t nc_tft_profile_st7789;

const nc_tft_profile_t *nc_tft_profile_find(const char *name);

#ifdef __cplusplus
}
#endif
