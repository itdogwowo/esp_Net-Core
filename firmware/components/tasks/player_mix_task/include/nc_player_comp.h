// nc_player_comp.h — player compositor 核心（純 C；唔依賴 IDF／LVGL，host 可直接測）。
//
// 角色（2027-01-02 用家定案）：player 合成器係顯示資源的最終合成者。
//   · LVGL 係獨立 renderer（自己嘅合成器）：佢合成好嘅 UI 頁交呢度做 UI resource；
//   · player video 交 VIDEO resource；player 自己 render 的 pixel 輸出可用 PIXEL；
//   · pixel 系列只管理 state／告知 player 要執行乜（係 player 用家），唔直接交
//     compositor resource；
//   · 其他 overlay 交 EXTRA resource。
// 每個 producer 要先「申請輸入通道」（channel），再把資源（layer）放上通道；
// 冇申請通道＝合成器完全見唔到呢個 producer（例如 fullscreen video 時 LVGL 冇
// 申請 UI channel → 合成器只見到一個 video resource）。
//
// 合成器會 inspect：
//   · 有幾多 channel／resource；
//   · 每個 resource 的 kind、buffer、src 尺寸／stride、畫布位置（x,y）、格式、
//     alpha、z-order、seq；
// 然後統一決定：
//   · 0 個 visible resource → NONE（唔輸出）；
//   · 1 個 visible、opaque（alpha=255）、緊湊 stride、完全在畫布內、RGB565 →
//     DIRECT（直接推送 caller buffer，零 copy／零 blend）；
//   · 其他（多個 visible、半透明、要 clip、非緊湊 stride）→ BLEND：
//     放入 caller 提供的 output buffer，清背景後按 z 由低至高 clip＋alpha blend，
//     出 RGB565_LE。
// 高層 full-canvas opaque layer 會完全蓋低層：低層計入 n_hidden、唔參與繪製。
//
// layer 的 buffer 由 caller 擁有：channel_set 只存 descriptor，唔 copy／唔 pin。
// caller 必須保證 buffer 在 layer 仍註冊、或輸出未 drain 之前有效；詳見
// nc_player_mix.h 的 player_mix channel API 契約。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NC_COMP_MAX_CHANNELS 6u
#define NC_COMP_OWNER_MAX    16u

// 資源種類（channel 申請時指定；只作識別／diagnostics，唔改合成語義）。
typedef enum {
    NC_COMP_KIND_NONE = 0,
    NC_COMP_KIND_VIDEO = 1,   // player video frame
    NC_COMP_KIND_UI = 2,      // LVGL 自己合成好的 UI 頁／overlay
    NC_COMP_KIND_PIXEL = 3,   // player 自己 render 的 pixel 輸出（pixel 系列唔直接交）
    NC_COMP_KIND_EXTRA = 4,   // 其他 overlay
    NC_COMP_KIND_MAX = 5,
} nc_comp_kind_t;

// 顯示格式。合成 output 永遠係 RGB565_LE；DIRECT 直接保留 caller 的 fmt。
typedef enum {
    NC_COMP_FMT_RGB565_LE = 0,   // LVGL／ESP32 native
    NC_COMP_FMT_RGB565_BE = 1,   // SPI panel（player decode 出來）
} nc_comp_fmt_t;

typedef enum {
    NC_COMP_MODE_NONE = 0,       // 冇 visible resource
    NC_COMP_MODE_DIRECT = 1,     // 單一 opaque layer：直接推送 caller buffer
    NC_COMP_MODE_BLEND = 2,      // 需要 output buffer 混合
} nc_comp_mode_t;

#define NC_COMP_INPUT_REQUESTED 0x01u   // channel 已申請
#define NC_COMP_INPUT_HAS_LAYER 0x02u   // 已 set resource
#define NC_COMP_INPUT_VISIBLE   0x04u   // 有效、有像素、喺 plan 入面有畫
#define NC_COMP_INPUT_HIDDEN    0x08u   // 有 layer 但被 clip 走／alpha=0／被高層遮住

// 一個資源（layer）。channel_set 時會補上 kind／channel；caller 唔使填。
// stride 係 bytes；0 = w*2。x/y 係畫布左上角座標，可以負數或超出畫布（會 clip）。
typedef struct {
    const uint8_t *px;
    uint16_t w, h;
    uint16_t stride;      // bytes per row；0 => w*2
    int16_t x, y;         // 畫布位置（dst top-left）
    uint8_t fmt;          // nc_comp_fmt_t
    uint8_t alpha;        // 0..255（0 = 唔可見）
    uint8_t z;            // 越大越上層
    uint8_t kind;         // 由 channel kind 填；caller 輸入時忽略
    uint8_t channel;      // 由 channel 填；caller 輸入時忽略
    uint32_t seq;         // 0 = 由合成器配
} nc_comp_layer_t;

// 一個 channel／resource 的 inspect 資訊（snapshot 用）。
typedef struct {
    uint8_t channel;
    uint8_t kind;
    uint8_t flags;        // NC_COMP_INPUT_*
    uint8_t fmt;
    uint8_t alpha;
    uint8_t z;
    uint16_t w, h, stride;
    int16_t x, y;
    uint32_t seq;
    const uint8_t *px;
    char owner[NC_COMP_OWNER_MAX];
} nc_comp_input_t;

typedef struct {
    uint8_t n_channels;
    uint8_t n_resources;
    uint8_t n_visible;
    uint8_t n_hidden;
    nc_comp_input_t inputs[NC_COMP_MAX_CHANNELS];
} nc_comp_snapshot_t;

// 合成 plan（output 描述）。build／render_plan 會填 out_px 等欄位。
typedef struct {
    uint8_t mode;         // nc_comp_mode_t
    uint8_t n_channels;   // 已申請 channel 數
    uint8_t n_resources;  // 已 set layer 的 channel 數（含 alpha=0／被遮）
    uint8_t n_visible;    // 真正參與輸出的 layer 數（遮擋之後）
    uint8_t n_hidden;     // n_resources - n_visible
    uint8_t out_fmt;      // DIRECT = layer fmt；BLEND = RGB565_LE
    uint8_t n_layers;     // layers[] 有效數量（= n_visible）
    uint8_t reserved;
    const uint8_t *out_px; // DIRECT = caller layer buffer；BLEND = out_buf
    int16_t out_x, out_y;
    uint16_t out_w, out_h;
    uint32_t out_bytes;
    uint16_t canvas_w, canvas_h;
    uint16_t bg565;
    nc_comp_layer_t layers[NC_COMP_MAX_CHANNELS];  // z 由低至高（visible）
} nc_comp_plan_t;

// ── 內部 channel slot（public struct 只為 static 配置；唔好直接改欄位）──
typedef struct {
    uint8_t used;
    uint8_t kind;
    uint8_t has_layer;
    char owner[NC_COMP_OWNER_MAX];
    nc_comp_layer_t layer;
    uint32_t set_seq;
} nc_comp_channel_slot_t;

typedef struct {
    nc_comp_channel_slot_t slots[NC_COMP_MAX_CHANNELS];
    uint32_t next_seq;
} nc_player_comp_t;

// ── 生命週期／channel 管理 ────────────────────────────────────────────────
void nc_player_comp_init(nc_player_comp_t *c);
// 申請一個輸入通道；成功回 channel index（0..NC_COMP_MAX_CHANNELS-1），滿回 -1。
// owner 只作 diagnostics（最多 NC_COMP_OWNER_MAX-1 字元）。
int  nc_player_comp_channel_request(nc_player_comp_t *c, uint8_t kind, const char *owner);
bool nc_player_comp_channel_release(nc_player_comp_t *c, int ch);
void nc_player_comp_clear_layers(nc_player_comp_t *c);
uint8_t nc_player_comp_channel_count(const nc_player_comp_t *c);
uint8_t nc_player_comp_resource_count(const nc_player_comp_t *c);

// set：驗證並存 descriptor（唔 copy 像素）。px/w/h/fmt/stride 無效回 false。
// stride=0 代表 w*2；stride 必須 >= w*2。
bool nc_player_comp_channel_set(nc_player_comp_t *c, int ch, const nc_comp_layer_t *layer);
bool nc_player_comp_channel_clear(nc_player_comp_t *c, int ch);
bool nc_player_comp_channel_get(const nc_player_comp_t *c, int ch, nc_comp_input_t *out);

// inspect：snapshot（有 canvas 尺寸時會計 visible／hidden；否則只報 requested／has_layer）。
void nc_player_comp_snapshot(const nc_player_comp_t *c, uint16_t canvas_w, uint16_t canvas_h,
                             nc_comp_snapshot_t *out);

// ── 決策／合成 ────────────────────────────────────────────────────────────
// plan：唔寫任何像素。回 false = 參數錯（canvas 0／太大）或 buffer 無效。
// DIRECT：out_x/y/w/h 係要推送的矩形，out_px 係 caller layer buffer（零 copy）。
// BLEND：out_x/y = 0,0、out_w/h = canvas、out_fmt = LE；out_px 留空，等 render_plan 填。
bool nc_player_comp_plan(const nc_player_comp_t *c, uint16_t canvas_w, uint16_t canvas_h,
                         nc_comp_plan_t *out);

// render_plan：按 plan 輸出。NONE／DIRECT 唔需要 out_buf（可 NULL）；BLEND 需要
// out_buf >= out_bytes（canvas_w*canvas_h*2），會清 bg565 再做 clip／alpha blend。
// 成功會更新 plan->out_px（BLEND = out_buf）；失敗回 false，out_buf 內容不保證。
bool nc_player_comp_render_plan(nc_comp_plan_t *plan, uint8_t *out_buf,
                                uint32_t out_cap, uint16_t bg565);

// plan + render_plan 一次過。out 必須非 NULL；NONE／DIRECT 時 out_buf 可 NULL。
bool nc_player_comp_build(const nc_player_comp_t *c, uint16_t canvas_w, uint16_t canvas_h,
                          uint8_t *out_buf, uint32_t out_cap, uint16_t bg565,
                          nc_comp_plan_t *out);

const char *nc_player_comp_kind_name(uint8_t kind);

#ifdef __cplusplus
}
#endif
