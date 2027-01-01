// nc_mode_media_prep.c — mode media prepare owner ack（單 writer per slot）。
#include "nc_mode_media_prep.h"

#include <stdatomic.h>
#include <string.h>

static _Atomic uint32_t s_prep_id;
static _Atomic uint32_t s_ack[3];       // 0=video、1=audio、2=pixel

static int owner_index(uint8_t owner)
{
    if (owner == NC_MODE_PREP_VIDEO) {
        return 0;
    }
    if (owner == NC_MODE_PREP_AUDIO) {
        return 1;
    }
    if (owner == NC_MODE_PREP_PIXEL) {
        return 2;
    }
    return -1;
}

void nc_mode_media_prep_reset(void)
{
    atomic_store_explicit(&s_prep_id, 0u, memory_order_release);
    for (int i = 0; i < 3; i++) {
        atomic_store_explicit(&s_ack[i], 0u, memory_order_release);
    }
}

void nc_mode_media_prep_begin(uint32_t prep_id, uint8_t need_mask)
{
    (void)need_mask;
    for (int i = 0; i < 3; i++) {
        atomic_store_explicit(&s_ack[i], 0u, memory_order_relaxed);
    }
    atomic_store_explicit(&s_prep_id, prep_id, memory_order_release);
}

void nc_mode_media_prep_ack(uint8_t owner, uint32_t prep_id, bool ok)
{
    const int idx = owner_index(owner);
    if (idx < 0 || prep_id == 0u) {
        return;
    }
    if (atomic_load_explicit(&s_prep_id, memory_order_acquire) != prep_id) {
        return;                         // 舊 prep 的 ack：忽略
    }
    const uint32_t val = prep_id | (ok ? 0u : NC_MODE_PREP_FAIL_BIT);
    atomic_store_explicit(&s_ack[idx], val, memory_order_release);
}

uint8_t nc_mode_media_prep_poll(uint32_t prep_id, uint8_t need_mask,
                                uint8_t *fail_mask)
{
    if (fail_mask != NULL) {
        *fail_mask = 0u;
    }
    if (prep_id == 0u ||
        atomic_load_explicit(&s_prep_id, memory_order_acquire) != prep_id) {
        return 0u;
    }
    uint8_t ready = 0u;
    uint8_t fail = 0u;
    for (uint8_t i = 0; i < 3; i++) {
        const uint8_t bit = (uint8_t)(1u << i);
        if ((need_mask & bit) == 0u) {
            continue;
        }
        const uint32_t a = atomic_load_explicit(&s_ack[i], memory_order_acquire);
        if ((a & ~NC_MODE_PREP_FAIL_BIT) != prep_id) {
            continue;
        }
        if ((a & NC_MODE_PREP_FAIL_BIT) != 0u) {
            fail |= bit;
        } else {
            ready |= bit;
        }
    }
    if (fail_mask != NULL) {
        *fail_mask = fail;
    }
    return ready;
}
