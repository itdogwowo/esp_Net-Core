// st7796.c — class ST7796（舊項目 `class ST7796(TFT)` 的 C 版）。
//
// 初始化／regs／MADCTL／variants 喺 descriptor `ports/_panels/ST7796.json`
// （I80 8-bit 8080）；class 只提供身分同將來嘅 code hook。
#include "nc_tft_class.h"

const nc_tft_class_t nc_tft_class_ST7796 = {
    .id = "ST7796",
    .pre_init = NULL,
    .post_init = NULL,
    .madctl = NULL,
    .read_id = NULL,
};
