// st7789.c — class ST7789（舊項目 `class ST7789(TFT)` 的 C 版）。
//
// 2026-12-09：ST7789 的初始化／regs／MADCTL／variants 全部喺 descriptor
// `ports/_panels/ST7789.json`；呢個 class 暫時只提供身分同將來嘅 code hook
// （pre/post init、read-ID、特殊 rotation）。冇覆寫 = 行為同 generic 完全一樣。
#include "nc_tft_class.h"

const nc_tft_class_t nc_tft_class_ST7789 = {
    .id = "ST7789",
    .pre_init = NULL,
    .post_init = NULL,
    .madctl = NULL,
    .read_id = NULL,
};
