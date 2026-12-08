// nc_enc_drv.h — 旋轉編碼器（A/B 正交）＋兩粒按鈕（confirm／back）。
//
// 只識 GPIO 同「轉了幾格／按了邊粒掣」；唔知 LVGL、唔知 UI。UI 由 display_task 消費：
//   轉 → nc_ui_focus_next(±1)；confirm → nc_ui_confirm()；back → nc_ui_exit()。
//
// 解碼：A/B 兩線任一 edge 入 ISR，用 4-state 表計 ±1（標準 x4 → 每格靠 UI 再累積）；
// 按鈕：falling edge＋30 ms debounce，latch 到被 consume 為止。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int      a;            // 正交 A（必填）
    int      b;            // 正交 B（必填）
    int      confirm;      // 旋鈕按下；-1 = 冇
    int      back;         // 返回鍵；-1 = 冇
    bool     invert;       // 反轉方向
    uint8_t  steps;        // 每格步數（1..4；0 = 1）
} nc_enc_drv_cfg_t;

// 正交解碼表（prev/curr = (A<<1)|B）。純函式，host test 直接驗。
// 順時針 sequence 00→01→11→10→00 每步 -1（方向由 UI／invert 決定）。
static inline int nc_enc_decode_step(int prev, int curr)
{
    static const int8_t table[16] = {
         0, -1,  1,  0,
         1,  0,  0, -1,
        -1,  0,  0,  1,
         0,  1, -1,  0,
    };
    return table[((prev & 3) << 2) | (curr & 3)];
}

// 套用 invert／steps（純函式；host test）。
static inline int nc_enc_apply(int raw, bool invert, uint8_t steps)
{
    const int s = (steps == 0) ? 1 : (int)steps;
    const int v = raw * s;
    return invert ? -v : v;
}

esp_err_t nc_enc_drv_install(const nc_enc_drv_cfg_t *cfg);
void      nc_enc_drv_uninstall(void);
bool      nc_enc_drv_ready(void);

// 消費累積值（回傳後清零）。delta 已套 invert／steps。
void      nc_enc_drv_poll_inputs(void);
int       nc_enc_drv_raw(void);
int       nc_enc_drv_take_delta(void);
bool      nc_enc_drv_take_confirm(void);
bool      nc_enc_drv_take_back(void);

// 長按（display loop 每 tick 呼叫；按住 ≥700 ms 觸發一次）：
//   bit0 = confirm 長按、bit1 = back 長按。回傳後 flag 已清。
#define NC_ENC_LONG_CONFIRM 0x01u
#define NC_ENC_LONG_BACK    0x02u
uint8_t   nc_enc_drv_poll(uint32_t now_ms);

// ── 虛擬硬件注入（NC4 0x1401 HW_CTL／舊 hw_actions 遷移）──
// 同 ISR 一樣入同一組 counters：UI 分唔到真硬件定注入。
// delta 係「已解碼後」的邏輯增量（唔再乘 steps／invert）。
void      nc_enc_drv_inject_delta(int delta);
void      nc_enc_drv_inject_confirm(void);
void      nc_enc_drv_inject_back(void);

// 帳面（status 用；累計，唔會清零）
uint32_t  nc_enc_drv_virtual(void);
uint32_t  nc_enc_drv_longs(void);
uint32_t  nc_enc_drv_edges(void);
uint32_t  nc_enc_drv_presses(void);
// 累計邏輯步數（detent；已套 invert／steps；虛擬注入都計）。對齊舊專案
// `mp_Net-Core/slave/tasks/control_panel.py` 的 `log_schema=["enc_pos"]`＋每次
// `[CP] enc_delta=±1 pos=N` —— 同一塊控制面板要答得出「轉咗幾格／而家位置」。
int32_t   nc_enc_drv_steps(void);

#ifdef __cplusplus
}
#endif
