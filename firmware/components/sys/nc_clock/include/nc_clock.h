// nc_clock — 單一 monotonic 時間源＋render beat snapshot。
//
// 原則：
//   · 精確 elapsed 直接讀 nc_clock_now_us()（read-only hardware counter，唔經 task）；
//   · render 的 beat timer 每個 tick 寫 snapshot；其他任務只讀，唔會影響 writer；
//   · snapshot 用 seqlock：單 writer、多 reader、無 mutex。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t tick;
    uint32_t interval_us;
    uint64_t beat_us;
} nc_clock_beat_t;

uint64_t nc_clock_now_us(void);
uint32_t nc_clock_now_ms(void);

// 由 render 的 beat timer 呼叫（單 writer）。interval_us 可 0。
void nc_clock_publish_beat(uint32_t interval_us);

// 讀一致 snapshot；writer 正在寫就 retry，失敗回 false。
bool nc_clock_beat_read(nc_clock_beat_t *out);

// ── timer 表（render 擁有；其他任務只提交 absolute due／讀 event）──
// render 每個 beat 掃描 due（只比較，不執行）；到期寫入 event ring。
typedef struct {
    uint32_t id;
    uint64_t due_us;
    uint8_t  tag;
} nc_timer_due_t;

int  nc_timer_add(uint64_t due_us, uint32_t period_us, bool repeat, uint8_t tag);
bool nc_timer_cancel(uint32_t id);
void nc_timer_tick(uint64_t now_us);
int  nc_timer_take_due(nc_timer_due_t *out, int max);
int  nc_timer_active(void);
uint32_t nc_timer_events(void);
uint32_t nc_timer_drops(void);

// status 用：`"clock":{"now_us":..,...,"timer":{"active":..,"events":..,"drops":..}}`
size_t nc_clock_json(char *buf, size_t cap);

#ifdef __cplusplus
}
#endif
