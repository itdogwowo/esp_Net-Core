// nc_disp_stage.h — 顯示 stage／效果器契約（同 LED 效果器同一精神）。
//
// 一個 stage = 一個「只食 buffer、處理完交下一層」嘅純函式：
//   · 只收 (frame, payload)；payload = frame->bytes B，in-place 處理；
//   · 唔准 malloc／IO／開 task／改幾何（x/y/w/h）；可以改 f->fmt（格式轉換）；
//   · 回 false = 處理失敗（pipeline 會報錯＋唔會靜默送錯格式）。
//
// 新增效果＝新增一個 process function + 一個 nc_disp_stage_t（之後由 config 揀）。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "nc_disp_q.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct nc_disp_stage nc_disp_stage_t;

struct nc_disp_stage {
    const char *name;
    bool (*process)(nc_disp_stage_t *st, nc_disp_frame_t *f, uint8_t *payload);

    // builtin 參數（stage 自己用；自訂 stage 可以擺指標喺 ctx）
    uint8_t  target_fmt;      // stage_fmt：nc_disp_fmt_t
    uint8_t  brightness;      // stage_brightness：0..100
    uint16_t lut_r[32];
    uint16_t lut_g[64];
    uint16_t lut_b[32];
};

// builtin：RGB565 格式轉換（LE↔BE；同格式 no-op）。會更新 f->fmt。
void nc_disp_stage_fmt(nc_disp_stage_t *st, nc_disp_fmt_t target);

// builtin：亮度／γ 效果（每通道 LUT；100 = no-op fast path）。in-place，保留 f->fmt。
void nc_disp_stage_brightness(nc_disp_stage_t *st, uint8_t percent);

// 跑一個 stage（pipeline 用；host test 都直接叫）。
bool nc_disp_stage_run(nc_disp_stage_t *st, nc_disp_frame_t *f, uint8_t *payload);

#ifdef __cplusplus
}
#endif
