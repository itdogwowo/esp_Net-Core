// nc_disp_stage.h — 顯示 stage／效果器契約＋內建效果庫（同 LED 效果器同一精神）。
//
// 一個 stage = 一個「只食 buffer、處理完交下一層」嘅純函式：
//   · 只收 (frame, payload)；payload = frame->bytes B，in-place 處理；
//   · 唔准 malloc／IO／開 task／改幾何（x/y/w/h）；可以改 f->fmt（格式轉換）；
//   · 回 false = 處理失敗（pipeline 會報錯＋唔會靜默送錯格式）。
//
// 內建效果（全部 host test 過；之後由 config 揀鏈）：
//   fmt           RGB565 LE↔BE（轉完更新 f->fmt）
//   brightness    每通道 LUT 亮度（100 = no-op）
//   gamma         pow 曲線（gamma×100，可配亮度）
//   contrast      對比（100 = 原值）
//   gain          每通道增益（R/G/B %；tint 都用呢個）
//   posterize     色階量化（step 5-bit 單位）
//   invert        RGB565 xor 0xFFFF
//   fill          全 tile 填色（除錯／底色）
//   border        畫面邊框（只有 tile 掂到畫面邊緣先畫）
//   overlay       RGB565 layer alpha 混合（座標係畫面 view space）
//   checksum      逐 byte 加總（驗證 buffer 內容；stats 用）
#pragma once

#include <stdbool.h>
#include <stdint.h>

// 之前住 nc_disp_q.h（tile 環已退役 2026-12-09）；stage 只認 frame 描述。
typedef enum {
    NC_DISP_FMT_RGB565_LE = 0,       // ESP32 native（LVGL buffer）
    NC_DISP_FMT_RGB565_BE = 1,       // SPI 面板（ST7789 等）
} nc_disp_fmt_t;

typedef struct {
    uint16_t x, y;       // 畫面座標（view space；overlay 用）
    uint16_t w, h;       // 區域尺寸
    uint16_t stride;     // bytes per row（= w*2；保留給非緊湊 buffer）
    uint8_t  fmt;        // nc_disp_fmt_t（stage 可以改）
    uint32_t bytes;      // payload 實際 bytes（= w*h*2）
    uint32_t seq;        // 生產者序號（除錯用；0 = 未設）
} nc_disp_frame_t;

#ifdef __cplusplus
extern "C" {
#endif

#define NC_DISP_STAGE_NAME_MAX 16

typedef union {
    struct {
        uint8_t target_fmt;
    } fmt;
    struct {
        uint16_t lut_r[32];
        uint16_t lut_g[64];
        uint16_t lut_b[32];
    } color;
    struct {
        uint16_t color;          // RGB565（stage 會按 f->fmt 排 byte order）
    } fill;
    struct {
        uint16_t color;
        uint16_t screen_w, screen_h;
        uint8_t  width;
    } border;
    struct {
        const uint8_t *src;      // RGB565 layer
        uint16_t w, h;
        int16_t  x, y;           // 畫面 view 座標
        uint8_t  fmt;            // layer 自己的 fmt
        uint8_t  alpha;          // 0..255（255 = 直接覆蓋）
    } overlay;
    struct {
        uint32_t sum;
        uint32_t frames;
    } checksum;
} nc_disp_stage_params_t;

typedef struct nc_disp_stage nc_disp_stage_t;

struct nc_disp_stage {
    char name[NC_DISP_STAGE_NAME_MAX];
    bool (*process)(nc_disp_stage_t *st, nc_disp_frame_t *f, uint8_t *payload);
    nc_disp_stage_params_t p;
};

// ── 初始化（全部會 reset 成指定效果；可以重複用同一個 struct）──
void nc_disp_stage_fmt(nc_disp_stage_t *st, nc_disp_fmt_t target);
void nc_disp_stage_brightness(nc_disp_stage_t *st, uint8_t percent);
void nc_disp_stage_gamma(nc_disp_stage_t *st, uint8_t gamma_x100, uint8_t brightness);
void nc_disp_stage_contrast(nc_disp_stage_t *st, uint8_t percent);
void nc_disp_stage_gain(nc_disp_stage_t *st, uint8_t r_percent, uint8_t g_percent,
                        uint8_t b_percent);
void nc_disp_stage_posterize(nc_disp_stage_t *st, uint8_t step);
void nc_disp_stage_invert(nc_disp_stage_t *st);
void nc_disp_stage_fill(nc_disp_stage_t *st, uint16_t color);
void nc_disp_stage_border(nc_disp_stage_t *st, uint16_t color, uint8_t width,
                          uint16_t screen_w, uint16_t screen_h);
void nc_disp_stage_overlay(nc_disp_stage_t *st, const uint8_t *src, uint16_t w, uint16_t h,
                           int16_t x, int16_t y, nc_disp_fmt_t fmt, uint8_t alpha);
void nc_disp_stage_checksum(nc_disp_stage_t *st);

// 跑一個 stage（pipeline 用；host test 都直接叫）。
bool nc_disp_stage_run(nc_disp_stage_t *st, nc_disp_frame_t *f, uint8_t *payload);

// checksum 結果（其他 stage 回 0）。
uint32_t nc_disp_stage_checksum_value(const nc_disp_stage_t *st);
const char *nc_disp_stage_name(const nc_disp_stage_t *st);

#ifdef __cplusplus
}
#endif
