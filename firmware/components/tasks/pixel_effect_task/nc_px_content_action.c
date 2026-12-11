// nc_px_content_action.c — 模式指令（效果層；2026-12-08 由 pixel_paint_task 搬入）。
//
// 為什麼搬：`0x3105 MODE_SET`／`0x3106 MODE_STOP`／`0xF06D SHOWMODE`／`0xF06F RELOAD`／
// `0xF087 PLAY_END` 係「模式生命週期」的指令，之前住喺配對層（paint）只係歷史遺留；
// 用家定案：效果管理屬效果層。而家 handler 同 action table 都在呢個 component，
// paint 完全唔再識呢五條指令。
//
// 協議語義照抄（mp schema）：MODE_SET 冇 ACK、MODE_STOP 0=暫停／1=熄燈、
// 0xF087 查詢／設定 on_end、0xF06F 只排隊（真正重掃由 paint 喺自己任務做）。
#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "esp_log.h"

#include "nc4.h"
#include "nc_action.h"
#include "nc_px_content.h"
#include "nc_px_layer.h"
#include "nc_px_layer_scan.h"

static const char *TAG = "px_content";

#define CMD_MODE_GET      0x3103
#define CMD_MODE_GET_RSP  0x3104
#define CMD_MODE_SET      0x3105
#define CMD_MODE_STOP     0x3106
#define CMD_SHOWMODE      0xF06D
#define CMD_SHOWMODE_RSP  0xF06E
#define CMD_RELOAD        0xF06F
#define CMD_RELOAD_RSP    0xF070
#define CMD_PLAYEND       0xF087
#define CMD_PLAYEND_RSP   0xF088

// JSON 回覆：str_u16 前綴（同 0xF088／0xF06E 一樣；/api/cmd 的 json 欄靠它）。
static void reply_json(nc4_ctx_t *ctx, uint16_t cmd, const char *json)
{
    if (ctx == NULL || ctx->send == NULL || ctx->decoder == NULL) {
        return;
    }
    uint8_t *fb = nc4_decoder_reply_buf(ctx->decoder);
    if (fb == NULL) {
        return;
    }
    size_t n = strlen(json);
    uint8_t *data = fb + NC4_HDR_LEN;
    if (n > NC4_REPLY_JSON_MAX) {
        n = (size_t)snprintf((char *)data + 2, NC4_REPLY_JSON_MAX + 1,
                             "{\"err\":\"reply_too_big\"}");
    } else {
        memcpy(data + 2, json, n);
    }
    data[0] = (uint8_t)n;
    data[1] = (uint8_t)(n >> 8);
    const int total = nc4_pack_into(fb, NC4_REPLY_FRAME_MAX, cmd,
                                    nc4_reply_addr(ctx), data, 2 + n);
    if (total > 0) {
        ctx->send(ctx->send_arg, fb, (size_t)total);
    }
}

static void reply_bin(nc4_ctx_t *ctx, uint16_t cmd, const uint8_t *p, size_t n)
{
    if (ctx == NULL || ctx->send == NULL || ctx->decoder == NULL || p == NULL) {
        return;
    }
    uint8_t *fb = nc4_decoder_reply_buf(ctx->decoder);
    if (fb == NULL) {
        return;
    }
    const int total = nc4_pack_into(fb, NC4_REPLY_FRAME_MAX, cmd,
                                    nc4_reply_addr(ctx), p, n);
    if (total > 0) {
        ctx->send(ctx->send_arg, fb, (size_t)total);
    }
}

// 0x3103 → 0x3104：mode_type, mode_id, elapsed_ms, total_ms, running
static void on_mode_get(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    const uint16_t cur = nc_content_current_mode();
    const bool has_mode = (cur != 0);
    const bool playing = has_mode && (nc_content_play_state() == NC_CONTENT_PLAYING);
    // 時間由步數推（唔用 wall clock）。
    const uint32_t fms = nc_content_interval_ms();
    uint64_t elapsed_ms = (uint64_t)nc_content_steps_played() * fms;
    uint64_t total_ms = (uint64_t)nc_content_steps_total() * fms;
    if (elapsed_ms > 0xFFFFFFFFu) elapsed_ms = 0xFFFFFFFFu;
    if (total_ms > 0xFFFFFFFFu) total_ms = 0xFFFFFFFFu;
    const uint32_t elapsed = has_mode ? (uint32_t)elapsed_ms : 0u;
    const uint32_t total = has_mode ? (uint32_t)total_ms : 0u;
    uint8_t p[11];
    p[0] = 1;                                   // mode_type = LED
    p[1] = (uint8_t)(cur & 0xFFu);
    p[2] = (uint8_t)elapsed;
    p[3] = (uint8_t)(elapsed >> 8);
    p[4] = (uint8_t)(elapsed >> 16);
    p[5] = (uint8_t)(elapsed >> 24);
    p[6] = (uint8_t)total;
    p[7] = (uint8_t)(total >> 8);
    p[8] = (uint8_t)(total >> 16);
    p[9] = (uint8_t)(total >> 24);
    p[10] = playing ? 1 : 0;
    reply_bin(ctx, CMD_MODE_GET_RSP, p, sizeof(p));
}

// 0x3105：moode_type, mode_id, start_delay_ms u16, brightness u8（255=不改）。
static void on_mode_set(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)ctx;
    const uint8_t type = (f->len >= 1) ? f->data[0] : 0;
    const uint8_t id = (f->len >= 2) ? f->data[1] : 0;
    const uint16_t delay = (f->len >= 4) ? (uint16_t)(f->data[2] | (f->data[3] << 8)) : 0;
    const uint8_t bri = (f->len >= 5) ? f->data[4] : 255;
    if (type != 0 && type != 1) {
        ESP_LOGW(TAG, "MODE_SET：mode_type=%u 未支援（只有 LED=1／全部=0）", type);
        return;
    }
    if (bri != 255) {
        ESP_LOGW(TAG, "MODE_SET：brightness=%u 未支援（show 12-bit 零拷貝）→ 維持原亮度",
                 bri);
    }
    const esp_err_t e = nc_content_request_mode(id, delay);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "MODE_SET：mode id=%u 唔存在（先 0x3101 MODE_LIST_QUERY）", id);
        return;
    }
    ESP_LOGI(TAG, "MODE_SET：id=%u delay=%u ms", id, delay);
}

// 0x3106：action 0=暫停（保持最後一格）、1=熄燈。
static void on_mode_stop(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)ctx;
    const uint8_t action = (f->len >= 1) ? f->data[0] : 0;
    nc_content_stop(action);
    ESP_LOGI(TAG, "MODE_STOP：action=%u（%s）", action,
             (action == 1) ? "熄燈" : "暫停／保持最後一格");
}

// 0xF06D：payload [mode_id:u8]（或 2-byte 新協議）→ 排隊切 mode。
static void on_showmode(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (f->len < 1) {
        reply_json(ctx, CMD_SHOWMODE_RSP, "{\"err\":\"mode_id\"}");
        return;
    }
    uint16_t id = f->data[0];
    if (f->len >= 2) {
        memcpy(&id, f->data, 2);
    }
    const nc_px_mode_tbl_t *tbl = nc_px_mode_table();
    uint32_t nent = 0;
    const char *name = "";
    bool found = false;
    if (tbl != NULL) {
        for (uint32_t i = 0; i < tbl->n; i++) {
            if (tbl->item[i].id == id) {
                found = true;
                nent = tbl->item[i].nentry;
                name = nc_px_name_dict_global_str(tbl->item[i].name_id);
                break;
            }
        }
    }
    if (!found) {
        reply_json(ctx, CMD_SHOWMODE_RSP, "{\"err\":\"mode_not_found\"}");
        return;
    }
    (void)nc_content_request_mode(id, 0);
    char j[192];
    (void)snprintf(j, sizeof(j),
                   "{\"ok\":1,\"queued\":%u,\"n\":%u,\"mode\":\"%s\",\"white\":%u,"
                   "\"ready\":%d,\"reload\":%d}",
                   (unsigned)id, (unsigned)nent, (name != NULL) ? name : "",
                   (unsigned)nc_content_white(), nc_content_paint_ready() ? 1 : 0,
                   nc_content_reload_err());
    reply_json(ctx, CMD_SHOWMODE_RSP, j);
}

// 0xF087：payload 空=查詢、1 byte=設定（0 loop／1 next／2 stop）→ 0xF088。
static void on_playend(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    static const char *const names[3] = { "loop", "next", "stop" };
    if (f->len >= 1) {
        const uint8_t v = f->data[0];
        if (v > 2) {
            reply_json(ctx, CMD_PLAYEND_RSP, "{\"err\":\"on_end\"}");
            return;
        }
        nc_content_set_on_end(v);
        ESP_LOGI(TAG, "on_end 設為 %s（%u）：手動選 mode 播完一圈之後", names[v],
                 (unsigned)v);
    }
    char j[72];
    (void)snprintf(j, sizeof(j), "{\"ok\":1,\"on_end\":\"%s\",\"v\":%u}",
                   names[nc_content_on_end() % 3u], (unsigned)nc_content_on_end());
    reply_json(ctx, CMD_PLAYEND_RSP, j);
}

// 0xF06F：只排隊；真正重掃由 paint 喺自己任務做（layer 表由 paint 擁有）。
static void on_reload(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    nc_content_reload();
    reply_json(ctx, CMD_RELOAD_RSP, "{\"ok\":1,\"queued\":\"reload\"}");
}

static const nc_action_t s_actions[] = {
    { CMD_MODE_GET, on_mode_get, "content" },
    { CMD_MODE_SET, on_mode_set, "content" },
    { CMD_MODE_STOP, on_mode_stop, "content" },
    { CMD_SHOWMODE, on_showmode, "content" },
    { CMD_RELOAD, on_reload, "content" },
    { CMD_PLAYEND, on_playend, "content" },
};

NC_ACTION_TABLE_DEF(nc_content_action_table, "content", s_actions);

// 廣播政策：MODE_SET／MODE_STOP 係單向命令（所有節點執行、唔回覆）。
static const nc_bcast_rule_t s_content_bcast_rules[] = {
    { CMD_MODE_SET, NC_ACT_BCAST_EXEC_SILENT },
    { CMD_MODE_STOP, NC_ACT_BCAST_EXEC_SILENT },
};
NC_ACTION_BCAST_DEF(s_content_bcast_rules);
