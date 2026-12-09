#include "nc_clock.h"

#include <stdio.h>
#include <string.h>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"

static volatile uint32_t s_seq;
static volatile uint32_t s_tick;
static volatile uint32_t s_interval_us;
static volatile uint64_t s_beat_us;

#define NC_TIMER_MAX     24
#define NC_TIMER_EVT_MAX 32
typedef struct {
    bool     active;
    bool     repeat;
    uint8_t  tag;
    uint32_t id;
    uint32_t period_us;
    uint64_t due_us;
} nc_timer_slot_t;

static nc_timer_slot_t s_timers[NC_TIMER_MAX];
static nc_timer_due_t  s_events[NC_TIMER_EVT_MAX];
static uint32_t s_next_id = 1;
static uint32_t s_evt_head, s_evt_tail, s_evt_count;
static uint32_t s_evt_events, s_evt_drops;
static portMUX_TYPE s_timer_mux = portMUX_INITIALIZER_UNLOCKED;

uint64_t nc_clock_now_us(void)
{
    return (uint64_t)esp_timer_get_time();
}

uint32_t nc_clock_now_ms(void)
{
    return (uint32_t)(nc_clock_now_us() / 1000u);
}

void nc_clock_publish_beat(uint32_t interval_us)
{
    const uint64_t now = nc_clock_now_us();
    __sync_synchronize();
    s_seq++;                 // odd = 寫入中
    __sync_synchronize();
    s_beat_us = now;
    s_tick++;
    s_interval_us = interval_us;
    __sync_synchronize();
    s_seq++;                 // even = 完成
}

bool nc_clock_beat_read(nc_clock_beat_t *out)
{
    if (out == NULL) {
        return false;
    }
    for (int i = 0; i < 8; i++) {
        const uint32_t s1 = s_seq;
        if ((s1 & 1u) != 0) {
            continue;
        }
        __sync_synchronize();
        const uint64_t beat = s_beat_us;
        const uint32_t tick = s_tick;
        const uint32_t interval = s_interval_us;
        __sync_synchronize();
        if (s_seq == s1) {
            out->beat_us = beat;
            out->tick = tick;
            out->interval_us = interval;
            return true;
        }
    }
    return false;
}

int nc_timer_add(uint64_t due_us, uint32_t period_us, bool repeat, uint8_t tag)
{
    const uint64_t now = nc_clock_now_us();
    if (due_us == 0 || due_us < now) {
        due_us = now;
    }
    if (repeat && period_us < 50000u) {
        period_us = 50000u;      // UI timer 最小 50 ms
    }
    portENTER_CRITICAL(&s_timer_mux);
    int slot = -1;
    for (int i = 0; i < NC_TIMER_MAX; i++) {
        if (!s_timers[i].active) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        portEXIT_CRITICAL(&s_timer_mux);
        return -1;
    }
    uint32_t id = s_next_id++;
    if (id == 0) {
        id = s_next_id++;
    }
    nc_timer_slot_t *t = &s_timers[slot];
    memset(t, 0, sizeof(*t));
    t->active = true;
    t->repeat = repeat;
    t->tag = tag;
    t->id = id;
    t->period_us = period_us;
    t->due_us = due_us;
    portEXIT_CRITICAL(&s_timer_mux);
    return (int)id;
}

bool nc_timer_cancel(uint32_t id)
{
    bool ok = false;
    portENTER_CRITICAL(&s_timer_mux);
    for (int i = 0; i < NC_TIMER_MAX; i++) {
        if (s_timers[i].active && s_timers[i].id == id) {
            s_timers[i].active = false;
            ok = true;
            break;
        }
    }
    portEXIT_CRITICAL(&s_timer_mux);
    return ok;
}

void nc_timer_tick(uint64_t now_us)
{
    portENTER_CRITICAL(&s_timer_mux);
    for (int i = 0; i < NC_TIMER_MAX; i++) {
        nc_timer_slot_t *t = &s_timers[i];
        if (!t->active || (int64_t)(now_us - t->due_us) < 0) {
            continue;
        }
        if (s_evt_count < NC_TIMER_EVT_MAX) {
            s_events[s_evt_head] = (nc_timer_due_t){
                .id = t->id, .due_us = t->due_us, .tag = t->tag };
            s_evt_head = (s_evt_head + 1u) % NC_TIMER_EVT_MAX;
            s_evt_count++;
            s_evt_events++;
        } else {
            s_evt_drops++;
        }
        if (t->repeat) {
            t->due_us += t->period_us;
            if ((int64_t)(now_us - t->due_us) >= 0) {
                // 落後太多：唔爆追，下一個 period 由 now 起。
                t->due_us = now_us + t->period_us;
            }
        } else {
            t->active = false;
        }
    }
    portEXIT_CRITICAL(&s_timer_mux);
}

int nc_timer_take_due(nc_timer_due_t *out, int max)
{
    if (out == NULL || max <= 0) {
        return 0;
    }
    int n = 0;
    portENTER_CRITICAL(&s_timer_mux);
    while (n < max && s_evt_count > 0) {
        out[n++] = s_events[s_evt_tail];
        s_evt_tail = (s_evt_tail + 1u) % NC_TIMER_EVT_MAX;
        s_evt_count--;
    }
    portEXIT_CRITICAL(&s_timer_mux);
    return n;
}

int nc_timer_active(void)
{
    int n = 0;
    portENTER_CRITICAL(&s_timer_mux);
    for (int i = 0; i < NC_TIMER_MAX; i++) {
        if (s_timers[i].active) {
            n++;
        }
    }
    portEXIT_CRITICAL(&s_timer_mux);
    return n;
}

uint32_t nc_timer_events(void)
{
    portENTER_CRITICAL(&s_timer_mux);
    const uint32_t n = s_evt_events;
    portEXIT_CRITICAL(&s_timer_mux);
    return n;
}

uint32_t nc_timer_drops(void)
{
    portENTER_CRITICAL(&s_timer_mux);
    const uint32_t n = s_evt_drops;
    portEXIT_CRITICAL(&s_timer_mux);
    return n;
}

size_t nc_clock_json(char *buf, size_t cap)
{
    if (buf == NULL || cap == 0) {
        return 0;
    }
    nc_clock_beat_t b;
    const uint64_t now = nc_clock_now_us();
    const bool ok = nc_clock_beat_read(&b);
    const uint32_t age_ms = ok && now >= b.beat_us
                                ? (uint32_t)((now - b.beat_us) / 1000u) : 0u;
    const int n = snprintf(buf, cap,
                           "\"clock\":{\"now_us\":%llu,\"tick\":%u,\"beat_ms\":%llu,"
                           "\"beat_age_ms\":%u,\"interval_us\":%u,"
                           "\"timer\":{\"active\":%d,\"events\":%u,\"drops\":%u}}",
                           (unsigned long long)now,
                           ok ? (unsigned)b.tick : 0u,
                           ok ? (unsigned long long)b.beat_us : 0ull,
                           ok ? (unsigned)age_ms : 0u,
                           ok ? (unsigned)b.interval_us : 0u,
                           nc_timer_active(), (unsigned)nc_timer_events(),
                           (unsigned)nc_timer_drops());
    return (n > 0 && (size_t)n < cap) ? (size_t)n : 0;
}
