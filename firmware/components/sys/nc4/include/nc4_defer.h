// 延後發射（deferred reply）——公開廣播點名的 0x100E 要「抖動後才回」，
// 但 handler 唔可以 sleep（會卡住解碼鏈），所以只排程、由解碼迴圈到期送出。
//
// 參考 mp_Net-Core `tasks/bus_decode.py` 的 `_TxOut` / `defer` / `_fire_due`：
//   · 排程當下就要記住「用邊個 send 出口」，到期唔可以再問「而家邊條 link」；
//   · handler 立即返回，唔等待；
//   · pending 有上限（舊項目深度 1；本版深度 8，因為一個節點會排 k 次重試）；
//   · 只用一次開機內有效（重開機自然清空）。
//
// 生命週期：唔開新 task／timer。排程只係寫入一個小 ring；
// 由 nc4_bus 解碼迴圈（每輪）呼叫 nc4_defer_poll(core) 到期送出。
// 每筆記低 core = 排程時的核，只會由同一個核的解碼迴圈送出，
// 避免跨核同時寫同一條半雙工線。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "nc4.h"       // nc4_send_fn

#ifdef __cplusplus
extern "C" {
#endif

#define NC4_DEFER_DEPTH       8      // 同時最多 8 筆（一個節點 k≤4 重試 × 少量節點）
#define NC4_DEFER_FRAME_MAX   128    // 0x100E 只有 ~34 B；128 已很寬鬆
#define NC4_DEFER_POLL_MAX    4      // 每次 poll 最多送幾多筆

// 平台層（firmware 用 esp_timer／esp_random／FreeRTOS；host 測試可注入）
uint32_t nc4_defer_now_ms(void);
uint32_t nc4_defer_rand(void);
int      nc4_defer_core(void);

// 排程一筆延後發射。delay_ms = 0 → 仍然排程（poll 下輪即送，唔喺 handler 內送）。
// 回傳 ESP_OK；沒有空位 → ESP_ERR_NO_MEM（drops 計數）。
esp_err_t nc4_defer_enqueue(nc4_send_fn send, void *arg,
                            const uint8_t *frame, size_t len, uint32_t delay_ms);

// 到期送出（只處理 core 相符的項目）。回傳今次送出幾多筆。
int nc4_defer_poll(int core);

// 距離下一筆到期毫秒（給解碼迴圈縮短等待時間）；0 = 呢個核冇 pending。
// 回傳 1 表示「已經到期／下輪要即刻處理」。
uint32_t nc4_defer_next_ms(int core);

size_t nc4_defer_pending(void);
uint32_t nc4_defer_dropped(void);

// ── host 測試注入（僅 NC4_DEFER_HOST 建置）────────────────────────
#ifdef NC4_DEFER_HOST
void nc4_defer_test_set(uint32_t now_ms, uint32_t (*rnd)(void), int core);
void nc4_defer_test_advance(uint32_t ms);
void nc4_defer_test_reset(void);
#endif

#ifdef __cplusplus
}
#endif
