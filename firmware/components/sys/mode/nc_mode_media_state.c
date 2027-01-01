// nc_mode_media_state.c — mode media playback intent state（seqlock）。
#include "nc_mode_media_state.h"

#include <stdatomic.h>
#include <string.h>

static _Atomic uint32_t s_seq;
static nc_mode_media_state_t s_state;

void nc_mode_media_state_publish(const nc_mode_media_state_t *st)
{
    if (st == NULL) {
        return;
    }
    const uint32_t seq = atomic_load_explicit(&s_seq, memory_order_relaxed);
    atomic_store_explicit(&s_seq, seq + 1u, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    // 直接寫入 static，唔整 local copy（struct 有 track array，唔好食 caller stack）。
    s_state = *st;
    s_state.seq = seq + 2u;
    atomic_store_explicit(&s_seq, seq + 2u, memory_order_release);
}

bool nc_mode_media_state_get(nc_mode_media_state_t *out)
{
    if (out == NULL) {
        return false;
    }
    for (int tries = 0; tries < 2000; tries++) {
        const uint32_t s1 = atomic_load_explicit(&s_seq, memory_order_acquire);
        if ((s1 & 1u) != 0u) {
            continue;
        }
        nc_mode_media_state_t tmp = s_state;
        atomic_thread_fence(memory_order_acquire);
        const uint32_t s2 = atomic_load_explicit(&s_seq, memory_order_acquire);
        if (s1 == s2) {
            tmp.seq = s1;
            *out = tmp;
            return true;
        }
    }
    return false;
}
