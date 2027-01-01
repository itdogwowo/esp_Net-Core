// nc_mode_state.h — mode schedule 的共享唯讀狀態＋subscriber local mirror。
//
// 2026-12-16 用家定案（mode manager → subscribers）：
//   · mode manager（render_task 的 nc_px_content）係唯一 writer，負責 queue，
//     並發佈 current/next mode 的 id／步數同 playback instance token。
//   · subscriber 各自維護 local mirror，對比 manager 發佈的 token/mode/next；
//     唔會回報 completion。effect 自己數步；LVGL fps 同效果步數無關，用
//     follow_observed mode 每 tick 跟 manager 發佈的 observed step（2026-12-17 修正）。
//   · token 每進入一個新 playback instance +1（包括同一個 mode 的重播），
//     subscriber 用 token 分「新一輪」同「同一次」；每個 token 只處理一次。
//   · 冇 callback／subscribe list；唯讀 snapshot + local compare 就係介面。
//
// Publisher 只有一個 writer（mode manager）；snapshot 用 sequence lock 讀取，
// reader 可以跨 task/core 讀；mirror 只由 subscriber 自己嘅 task 擁有。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// flags
#define NC_MODE_STATE_NEXT_VALID   0x01u

// play_state（同 nc_px_content 的 NC_CONTENT_* 一致；唔想呢個 header include
// render_task，所以喺度再定，日後可以收歸一個公共 enum）
#define NC_MODE_PLAY_PLAYING       0u
#define NC_MODE_PLAY_PAUSED        1u
#define NC_MODE_PLAY_STOPPED       2u
// 2027-01-02：media preparation 中；時間軸未起步，subscriber 唔應該 advance。
#define NC_MODE_PLAY_PREPARING     3u

typedef struct {
    uint32_t seq;              // publisher 每次 publish 遞增；讀者對比版本
    uint32_t token;            // 目前 playback instance；0 = 未有 mode
    uint16_t mode;             // 協議 mode id（0x01xx）；0 = off／未有
    uint16_t frame_ms;         // 步 → 時間（system.json frame_interval_ms）
    uint32_t step;             // manager 自己的 progress（observed step）
    uint32_t steps_total;      // 一個循環幾步（0 = 未知／不限）
    uint32_t next_token;       // 下一個 instance 的預測 token
    uint32_t next_steps_total;
    uint16_t next_mode;        // 下一個協議 mode id；flags 先係準
    uint8_t  play_state;       // NC_MODE_PLAY_*
    uint8_t  on_end;           // 0 loop／1 next／2 stop
    uint8_t  flags;            // NC_MODE_STATE_NEXT_VALID
} nc_mode_state_t;

// ── publisher（只有 mode manager 叫）────────────────────────────
void     nc_mode_state_reset(void);                 // 測試／開機清空
void     nc_mode_state_publish(const nc_mode_state_t *st);
bool     nc_mode_state_get(nc_mode_state_t *out);   // coherent snapshot

// ── subscriber mirror（每個 consumer 自己一份）──────────────────
typedef struct {
    uint32_t seen_seq;
    uint32_t token;            // local current instance
    uint16_t mode;             // local current mode
    uint32_t step;             // local self-count
    uint32_t steps_total;
    uint16_t frame_ms;
    uint16_t next_mode;
    uint32_t next_steps_total;
    uint32_t next_token;
    uint8_t  play_state;
    uint8_t  on_end;
    uint8_t  next_valid;
    uint8_t  end_reported;
    uint8_t  follow_observed;  // LVGL：只跟 manager observed step；唔用 elapsed 自己 advance
    bool     initialized;
} nc_mode_mirror_t;

// mirror events（bitmask）
#define NC_MODE_MIRROR_EV_INIT      0x01u  // 第一次 sync
#define NC_MODE_MIRROR_EV_RESYNC    0x02u  // manager current 變了，local 跟隨
#define NC_MODE_MIRROR_EV_ADVANCE   0x04u  // local step 到頂，自己轉去 next instance
#define NC_MODE_MIRROR_EV_NEXT      0x08u  // next mode 資料更新
#define NC_MODE_MIRROR_EV_STATE     0x10u  // play_state／on_end 變
#define NC_MODE_MIRROR_EV_STOP      0x20u  // manager 冇 mode（off／fallback）
#define NC_MODE_MIRROR_EV_END       0x40u  // local 數完，但未知 next；等 manager

void     nc_mode_mirror_init(nc_mode_mirror_t *m);
// 對比 manager snapshot，更新 cache；會自動處理：
//   · manager 真正換 instance（token/mode 變）→ RESYNC
//   · local 自己跑前一個 token、manager 之後追上 → 唔重複 reset
//   · next 資料更新 → NEXT；local 已到頂而 next 新到 → ADVANCE
// 回傳 NC_MODE_MIRROR_EV_* bitmask。
uint32_t nc_mode_mirror_sync(nc_mode_mirror_t *m, const nc_mode_state_t *st);
// effect subscriber 自己做了一步（或 n 步）；pause／stopped／mode 0 唔計。
// 到 steps_total：有 next 就自己 advance（ADVANCE）；冇就 clamp 並回 END。
// follow_observed（LVGL）mode 唔用呢個 API（叫都係 no-op）。
uint32_t nc_mode_mirror_step(nc_mode_mirror_t *m, uint32_t n);
// 只供畫面 subscriber（LVGL）用：同一個 current instance 時，用 manager 發佈的
// observed step 對比／校正 local step。LVGL 每 tick 叫，跟 manager 發佈的實際
// step（唔用 fps／elapsed 自己造步）；token 規則不變。回傳 true＝同 instance。
bool     nc_mode_mirror_reconcile_step(nc_mode_mirror_t *m,
                                        const nc_mode_state_t *st);

#ifdef __cplusplus
}
#endif
