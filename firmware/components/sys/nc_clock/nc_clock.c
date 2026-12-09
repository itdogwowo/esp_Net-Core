#include "nc_clock.h"

#include <stdio.h>

#include "esp_timer.h"

static volatile uint32_t s_seq;
static volatile uint32_t s_tick;
static volatile uint32_t s_interval_us;
static volatile uint64_t s_beat_us;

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
                           "\"beat_age_ms\":%u,\"interval_us\":%u}",
                           (unsigned long long)now,
                           ok ? (unsigned)b.tick : 0u,
                           ok ? (unsigned long long)b.beat_us : 0ull,
                           ok ? (unsigned)age_ms : 0u,
                           ok ? (unsigned)b.interval_us : 0u);
    return (n > 0 && (size_t)n < cap) ? (size_t)n : 0;
}
