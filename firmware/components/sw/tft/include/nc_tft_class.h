// nc_tft_class.h — 面板型號 class（舊項目 TFT.py 的 `class ST7789(TFT)` 等）。
//
// 2026-12-09（TFT 通用化 S1.5）：型號唔再只係一份 JSON；每個型號可以有自己嘅
// class（名稱同舊項目一致），只覆寫需要 code 的行為。冇 class 嘅型號用 generic
// descriptor 路徑（純 JSON），所以「加 JSON 就加型號」仍然成立。
//
// 本層係**純軟件**（放 sw/tft），唔直接摸 GPIO／SPI；硬件交 tft_bus_spi／
// tft_bus_i80（舊 SpiBusAdapter／I80BusAdapter）同 driver/。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nc_tft_class {
    const char *id;                 // 同舊項目 class 名："ST7789"／"ST7796"…

    // 可選 hook：descriptor init sequence 之前／之後。
    // `tft` 係 nc_tft 的內部 instance（opaque）；`panel` 係 nc_panel_t。
    esp_err_t (*pre_init)(void *tft, const void *panel);
    esp_err_t (*post_init)(void *tft, const void *panel);

    // 可選：rotation／color_order → MADCTL。NULL = 用 descriptor 的 madctl_rot。
    uint8_t (*madctl)(const void *panel, uint8_t rotation, bool bgr);

    // 可選：read-ID probe（R3；未有硬件時唔會用）。
    esp_err_t (*read_id)(void *tft, uint32_t *id_out);
} nc_tft_class_t;

// 由 id（大小寫不敏感）找 class；冇就 NULL（用 generic descriptor 路徑）。
const nc_tft_class_t *nc_tft_class_find(const char *id);
uint8_t               nc_tft_class_count(void);
const nc_tft_class_t *nc_tft_class_at(uint8_t index);

// 每個型號一個 class（檔名同 class 名對齊：st7789.c／st7796.c）。
extern const nc_tft_class_t nc_tft_class_ST7789;
extern const nc_tft_class_t nc_tft_class_ST7796;

#ifdef __cplusplus
}
#endif
