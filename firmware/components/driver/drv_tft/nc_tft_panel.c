// nc_tft_panel.c — 面板 profile 資料表。
//
// 來源：舊專案 `mp_Net-Core/slave/lib/hw/TFT.py`（真機驗證過的初始化序列）。
// 2026-12-05 只搬 ST7789（本板面板）；其他型號（ST7735／ST7796／GC9A01／ILI9341）
// 等有硬件再逐張搬 —— 表係資料，加型號唔使改驅動。
//
// ST7789 variant 說明（沿用舊專案的「由簡入繁」分級）：
//   variant 0 極簡：SLPOUT→MADCTL→COLMOD→INV→DISPON（本板用這個）
//   variant 1 基本電源：+ B2/B7/BB/C0/C2/C3/C4/C6/D0
//   variant 2 完整時序：v1 的電壓改成 panel timing 版本 + B0
//   variant 3 完整校色：v2 + E0/E1 gamma
// 驅動會由 1 逐級疊加到 init_variant（v2 表只放改動值）。
#include "nc_tft_panel.h"

#include <string.h>

// ── variant 1：基本電源 ──
static const nc_tft_cmd_t s_st7789_v1[] = {
    { 0xB2, 5, { 0x0C, 0x0C, 0x00, 0x33, 0x33 }, 0 },
    { 0xB7, 1, { 0x35 }, 0 },
    { 0xBB, 1, { 0x1A }, 0 },   // VCOM（面板廠 tune；本板用預設 0x1A）
    { 0xC0, 1, { 0x2C }, 0 },
    { 0xC2, 1, { 0x01 }, 0 },
    { 0xC3, 1, { 0x12 }, 0 },
    { 0xC4, 1, { 0x20 }, 0 },
    { 0xC6, 1, { 0x0F }, 0 },
    { 0xD0, 2, { 0xA4, 0xA1 }, 0 },
};

// ── variant 2：完整時序（覆蓋 v1 的電壓值）＋ Panel Timing ──
static const nc_tft_cmd_t s_st7789_v2[] = {
    { 0xB7, 1, { 0x75 }, 0 },
    { 0xC0, 1, { 0x80 }, 0 },
    { 0xC2, 2, { 0x01, 0xFF }, 0 },
    { 0xC3, 1, { 0x13 }, 0 },
    { 0xB0, 2, { 0x00, 0xE8 }, 0 },
};

// ── variant 3：完整校色 gamma ──
static const nc_tft_cmd_t s_st7789_v3[] = {
    { 0xE0, 14, { 0xD0, 0x0D, 0x14, 0x0D, 0x0D, 0x09, 0x38, 0x44,
                  0x4E, 0x3A, 0x17, 0x18, 0x2F, 0x30 }, 0 },
    { 0xE1, 14, { 0xD0, 0x09, 0x0F, 0x08, 0x07, 0x14, 0x37, 0x44,
                  0x4D, 0x38, 0x15, 0x16, 0x2C, 0x2E }, 0 },
};

const nc_tft_profile_t nc_tft_profile_st7789 = {
    .name = "ST7789",
    .width = 240,
    .height = 320,
    .colmod_565 = 0x55,
    .colmod_888 = 0x66,
    .madctl_rot = { 0x00, 0x60, 0xC0, 0xA0 },
    .bgr_bit = 0x08,
    .variant = {
        NULL,
        s_st7789_v1,
        s_st7789_v2,
        s_st7789_v3,
    },
    .n_variant = {
        0,
        sizeof(s_st7789_v1) / sizeof(s_st7789_v1[0]),
        sizeof(s_st7789_v2) / sizeof(s_st7789_v2[0]),
        sizeof(s_st7789_v3) / sizeof(s_st7789_v3[0]),
    },
};

const nc_tft_profile_t *nc_tft_profile_find(const char *name)
{
    if (name == NULL || name[0] == '\0') {
        return &nc_tft_profile_st7789;
    }
    if (strcmp(name, "ST7789") == 0 || strcmp(name, "st7789") == 0) {
        return &nc_tft_profile_st7789;
    }
    return NULL;
}
