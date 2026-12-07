// 0x3101 MODE_LIST_QUERY／0x3107 MODE_DETAIL_QUERY 的回答端。
//
// 2026-12-07 由 pixel 任務**抽出來**：以前 0x3101 只讀 pixel 掃描表，
// 冇 pixel 的板（控制面板）連 handler 都冇 → timeout；而 UI 又自己硬編碼。
// 現在兩個來源（local 掃描／remote 查詢）都寫入 nc_mode_catalog，
// 這裡只讀同一本目錄 —— 板子對「模式」只有一個答案來源。
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"

#include "nc4.h"
#include "nc_action.h"
#include "nc_mode_catalog.h"

static const char *TAG = "modeact";

#define CMD_MODE_LIST     0x3101
#define CMD_MODE_LIST_RSP 0x3102
#define CMD_MODE_DETAIL   0x3107
#define CMD_MODE_DETAIL_RSP 0x3108

static void reply(nc4_ctx_t *ctx, uint16_t cmd, const uint8_t *p, size_t n)
{
    if (ctx == NULL || ctx->send == NULL || n > NC4_MAX_PAYLOAD) {
        return;
    }
    const size_t cap = (size_t)NC4_HDR_LEN + n + NC4_CRC_LEN;
    uint8_t *frame = malloc(cap);
    if (frame == NULL) {
        return;
    }
    const int len = nc4_pack_into(frame, cap, cmd, nc4_reply_addr(ctx), p, n);
    if (len > 0) {
        ctx->send(ctx->send_arg, frame, (size_t)len);
    }
    free(frame);
}

static uint8_t id_type(uint16_t id)
{
    const uint8_t t = (uint8_t)(id >> 8);
    return t ? t : 1;              // 目錄若只存 mode_id，一律當 LED
}

// 0x3101（payload: mode_type u8，可空）→ 0x3102（type u8, count u8, id u16 ×N）
static void on_mode_list(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    const uint8_t type = (f->len >= 1) ? f->data[0] : 0;
    static uint8_t p[2 + 2 * 250];  // decode 棧細：唔可以放 stack
    uint32_t n = 0;
    const uint32_t total = nc_mode_catalog_count();
    for (uint32_t i = 0; i < total && n < 250; i++) {
        const nc_mode_ent_t *e = nc_mode_catalog_at(i);
        if (e == NULL) {
            continue;
        }
        if (type != 0 && id_type(e->id) != type) {
            continue;
        }
        const uint16_t id = e->id;
        p[2 + n * 2] = (uint8_t)(id & 0xFFu);
        p[2 + n * 2 + 1] = (uint8_t)(id >> 8);
        n++;
    }
    p[0] = type;
    p[1] = (uint8_t)n;
    ESP_LOGI(TAG, "MODE_LIST type=%u → %u 筆（source=%u）", (unsigned)type,
             (unsigned)n, (unsigned)nc_mode_catalog_source());
    reply(ctx, CMD_MODE_LIST_RSP, p, 2 + n * 2);
}

// 0x3107（mode_type u8, mode_id u8）→ 0x3108（type, id, total_ms u32=0, name str16）
static void on_mode_detail(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    const uint8_t type = (f->len >= 1) ? f->data[0] : 1;
    const uint8_t mid = (f->len >= 2) ? f->data[1] : 0;
    const uint16_t id = (uint16_t)(((uint16_t)(type ? type : 1) << 8) | mid);
    const nc_mode_ent_t *e = nc_mode_catalog_find(id);
    if (e == NULL) {
        e = nc_mode_catalog_find(mid);       // 目錄只存 mode_id 的情況
    }
    const char *name = (e != NULL) ? e->name : "";
    uint8_t p[1 + 1 + 4 + 2 + NC_MODE_NAME_MAX];
    size_t off = 0;
    p[off++] = type;
    p[off++] = mid;
    p[off++] = 0; p[off++] = 0; p[off++] = 0; p[off++] = 0;   // total_ms = 0（無固定長度）
    const size_t nl = strlen(name);
    p[off++] = (uint8_t)nl;
    p[off++] = 0;
    memcpy(p + off, name, nl);
    off += nl;
    reply(ctx, CMD_MODE_DETAIL_RSP, p, off);
}

static const nc_action_t s_actions[] = {
    { CMD_MODE_LIST,   on_mode_list,   "mode" },
    { CMD_MODE_DETAIL, on_mode_detail, "mode" },
};

NC_ACTION_TABLE_DEF(nc_mode_action_table, "mode", s_actions);
