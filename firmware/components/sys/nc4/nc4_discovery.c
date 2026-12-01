#include "nc4_discovery.h"

#include <string.h>

static void wr_u16(uint8_t *b, uint16_t v)
{
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)(v >> 8);
}

static uint16_t rd_u16(const uint8_t *b)
{
    return (uint16_t)(b[0] | (b[1] << 8));
}

static void wr_u32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16);
    b[3] = (uint8_t)(v >> 24);
}

static uint32_t rd_u32(const uint8_t *b)
{
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
           ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

// ── 0x100D IDENTIFY_REQ ──────────────────────────────────────────
size_t nc4_disc_encode_req(uint8_t *buf, size_t cap, const nc4_disc_req_t *r)
{
    if (buf == NULL || r == NULL || cap < NC4_DISC_REQ_LEN) {
        return 0;
    }
    buf[0] = NC4_DISC_VER;
    wr_u16(buf + 1, r->reply_cid);
    wr_u16(buf + 3, r->timeout_ms);
    buf[5] = r->force;
    return NC4_DISC_REQ_LEN;
}

bool nc4_disc_parse_req(const uint8_t *buf, size_t len, nc4_disc_req_t *out)
{
    if (buf == NULL || out == NULL || len < NC4_DISC_REQ_LEN) {
        return false;
    }
    if (buf[0] != NC4_DISC_VER) {
        return false;              // 未知版本：寧願唔回，都唔好亂解
    }
    out->reply_cid = rd_u16(buf + 1);
    out->timeout_ms = rd_u16(buf + 3);
    out->force = buf[5];
    return true;
}

// ── 0x100E IDENTIFY_RSP ──────────────────────────────────────────
size_t nc4_disc_encode_rsp(uint8_t *buf, size_t cap, const nc4_disc_node_t *n)
{
    if (buf == NULL || n == NULL || cap < NC4_DISC_RSP_LEN) {
        return 0;
    }
    buf[0] = NC4_DISC_VER;
    wr_u16(buf + 1, n->cid);
    buf[3] = n->role;
    memcpy(buf + 4, n->mac, 6);
    wr_u32(buf + 10, n->fw_hash);
    wr_u32(buf + 14, n->app_hash);
    wr_u32(buf + 18, n->up_s);
    wr_u32(buf + 22, n->caps);
    return NC4_DISC_RSP_LEN;
}

bool nc4_disc_parse_rsp(const uint8_t *buf, size_t len, nc4_disc_node_t *out)
{
    if (buf == NULL || out == NULL || len < NC4_DISC_RSP_LEN) {
        return false;
    }
    if (buf[0] != NC4_DISC_VER) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->cid = rd_u16(buf + 1);
    out->role = buf[3];
    memcpy(out->mac, buf + 4, 6);
    out->fw_hash = rd_u32(buf + 10);
    out->app_hash = rd_u32(buf + 14);
    out->up_s = rd_u32(buf + 18);
    out->caps = rd_u32(buf + 22);
    return true;
}

// ── 0x1002 SLAVE_ANNOUNCE ────────────────────────────────────────
size_t nc4_disc_encode_announce(uint8_t *buf, size_t cap, const nc4_disc_node_t *n)
{
    if (buf == NULL || n == NULL || cap < NC4_DISC_ANN_LEN) {
        return 0;
    }
    buf[0] = NC4_DISC_VER;
    wr_u16(buf + 1, n->cid);
    buf[3] = n->role;
    memcpy(buf + 4, n->mac, 6);
    wr_u32(buf + 10, n->fw_hash);
    wr_u32(buf + 14, n->app_hash);
    return NC4_DISC_ANN_LEN;
}

bool nc4_disc_parse_announce(const uint8_t *buf, size_t len, nc4_disc_node_t *out)
{
    if (buf == NULL || out == NULL || len < NC4_DISC_ANN_LEN) {
        return false;
    }
    if (buf[0] != NC4_DISC_VER) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->cid = rd_u16(buf + 1);
    out->role = buf[3];
    memcpy(out->mac, buf + 4, 6);
    out->fw_hash = rd_u32(buf + 10);
    out->app_hash = rd_u32(buf + 14);
    return true;
}

// ── 抖動延遲 ─────────────────────────────────────────────────────
size_t nc4_disc_random_delays(uint16_t timeout_ms, uint8_t k,
                              uint32_t (*rnd)(void), uint16_t *out)
{
    if (out == NULL || k == 0 || rnd == NULL) {
        return 0;
    }
    if (k > 8) {
        k = 8;
    }
    if (timeout_ms == 0) {
        // 兼容舊客戶端：唔抖動，立即回（k 次都 0 = 由呼叫端 send 一次就夠）
        for (uint8_t i = 0; i < k; i++) {
            out[i] = 0;
        }
        return k;
    }
    const uint32_t window = (uint32_t)timeout_ms + 1u;
    for (uint8_t i = 0; i < k; i++) {
        out[i] = (uint16_t)(rnd() % window);
    }
    return k;
}
