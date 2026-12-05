// nc_disp_q.c — 顯示 tile 環（SPSC，嚴格 FIFO，純 C）。
#include "nc_disp_q.h"

#include <string.h>

enum {
    SLOT_FREE = 0,
    SLOT_FILLING,
    SLOT_READY,
    SLOT_CONSUMING,
};

uint32_t nc_disp_q_slot_bytes(uint32_t payload_bytes)
{
    const uint32_t used = NC_DISP_PAYLOAD_OFF + payload_bytes;
    return (used + 63u) & ~63u;
}

bool nc_disp_q_init(nc_disp_q_t *q, const nc_disp_q_cfg_t *cfg)
{
    if (q == NULL || cfg == NULL || cfg->region == NULL ||
        cfg->slots < 2 || cfg->slots > NC_DISP_Q_MAX_SLOTS ||
        cfg->payload_bytes == 0) {
        return false;
    }
    memset(q, 0, sizeof(*q));
    q->region = cfg->region;
    q->region_bytes = cfg->region_bytes;
    q->payload_bytes = cfg->payload_bytes;
    q->slot_bytes = nc_disp_q_slot_bytes(cfg->payload_bytes);
    q->slots = cfg->slots;
    if (q->slot_bytes * q->slots > cfg->region_bytes) {
        q->region = NULL;
        return false;
    }
    for (uint8_t i = 0; i < q->slots; i++) {
        atomic_store(&q->state[i], SLOT_FREE);
    }
    atomic_store(&q->pub_seq, 0);
    atomic_store(&q->rd_seq, 0);
    return true;
}

void nc_disp_q_deinit(nc_disp_q_t *q)
{
    if (q != NULL) {
        memset(q, 0, sizeof(*q));
    }
}

uint32_t nc_disp_q_slots(const nc_disp_q_t *q)
{
    return (q != NULL) ? q->slots : 0;
}

uint32_t nc_disp_q_payload_bytes(const nc_disp_q_t *q)
{
    return (q != NULL) ? q->payload_bytes : 0;
}

static nc_disp_frame_t *slot_hdr(const nc_disp_q_t *q, uint32_t slot)
{
    return (nc_disp_frame_t *)(void *)(q->region + (size_t)slot * q->slot_bytes);
}

uint8_t *nc_disp_q_payload(nc_disp_q_t *q, const nc_disp_frame_t *f)
{
    if (q == NULL || f == NULL) {
        return NULL;
    }
    const uint8_t *base = (const uint8_t *)f;
    if (base < q->region || base >= q->region + q->region_bytes) {
        return NULL;
    }
    const size_t off = (size_t)(base - q->region);
    if (off % q->slot_bytes != 0) {
        return NULL;
    }
    const uint32_t slot = (uint32_t)(off / q->slot_bytes);
    return q->region + (size_t)slot * q->slot_bytes + NC_DISP_PAYLOAD_OFF;
}

nc_disp_frame_t *nc_disp_q_begin(nc_disp_q_t *q)
{
    if (q == NULL || q->region == NULL) {
        return NULL;
    }
    const uint32_t next_seq = atomic_load(&q->pub_seq) + 1u;
    const uint32_t slot = (next_seq - 1u) % q->slots;
    uint8_t expect = SLOT_FREE;
    if (!atomic_compare_exchange_strong(&q->state[slot], &expect, SLOT_FILLING)) {
        q->drops++;
        return NULL;          // 環滿（或者生產者重入）
    }
    nc_disp_frame_t *h = slot_hdr(q, slot);
    memset(h, 0, sizeof(*h));   // payload 唔清（省時間；bytes 以 header 為準）
    return h;
}

void nc_disp_q_commit(nc_disp_q_t *q)
{
    if (q == NULL || q->region == NULL) {
        return;
    }
    const uint32_t next_seq = atomic_load(&q->pub_seq) + 1u;
    const uint32_t slot = (next_seq - 1u) % q->slots;
    nc_disp_frame_t *h = slot_hdr(q, slot);
    h->seq = next_seq;
    atomic_store_explicit(&q->state[slot], SLOT_READY, memory_order_release);
    atomic_store_explicit(&q->pub_seq, next_seq, memory_order_release);
    q->puts++;
}

void nc_disp_q_abort(nc_disp_q_t *q)
{
    if (q == NULL || q->region == NULL) {
        return;
    }
    const uint32_t next_seq = atomic_load(&q->pub_seq) + 1u;
    const uint32_t slot = (next_seq - 1u) % q->slots;
    atomic_store_explicit(&q->state[slot], SLOT_FREE, memory_order_release);
}

nc_disp_frame_t *nc_disp_q_next(nc_disp_q_t *q, uint32_t after_seq, uint8_t **payload)
{
    if (q == NULL || q->region == NULL) {
        return NULL;
    }
    const uint32_t want = after_seq + 1u;
    if (want == 0 || want > atomic_load_explicit(&q->pub_seq, memory_order_acquire)) {
        return NULL;
    }
    const uint32_t slot = (want - 1u) % q->slots;
    uint8_t expect = SLOT_READY;
    if (!atomic_compare_exchange_strong(&q->state[slot], &expect, SLOT_CONSUMING)) {
        return NULL;
    }
    nc_disp_frame_t *h = slot_hdr(q, slot);
    if (payload != NULL) {
        *payload = q->region + (size_t)slot * q->slot_bytes + NC_DISP_PAYLOAD_OFF;
    }
    return h;
}

void nc_disp_q_release(nc_disp_q_t *q, uint32_t seq)
{
    if (q == NULL || q->region == NULL || seq == 0) {
        return;
    }
    const uint32_t slot = (seq - 1u) % q->slots;
    atomic_store_explicit(&q->state[slot], SLOT_FREE, memory_order_release);
    atomic_store_explicit(&q->rd_seq, seq, memory_order_release);
}

void nc_disp_q_stats(const nc_disp_q_t *q, nc_disp_q_stat_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (q == NULL) {
        return;
    }
    out->puts = q->puts;
    out->drops = q->drops;
    out->overruns = q->overruns;
    for (uint8_t i = 0; i < q->slots; i++) {
        if (atomic_load(&q->state[i]) == SLOT_READY) {
            out->fill++;
        }
    }
}
