// nc_pixel_action.c — pixel 域（0x31xx）指令：mp_Net-Core slave/schema/pixel.json。
//
// 2026-12-30 由 sys/mode（0x3101/02/07/08）同 render_task（0x3103/05/06）
// 收攏入 action/pixel_action：產品域 handler 集中一處，唔再散落 task 實作。
//   · 0x3101/0x3102/0x3107/0x3108：模式目錄（NCMODES）查詢／feed；冇 pixel 的
//     控制面板都要答得到，所以永遠編入（目錄本身仍住 sys/mode）。
//   · 0x3103/0x3104/0x3105/0x3106：mode manager（render_task 的 nc_px_content）；
//     只有 render_task 有 build + CONFIG_NETCORE_CONTENT 才編入。
// 0x3104 係回覆（由 0x3103 handler 發），唔另登記 handler。
// 0xF085/0xF086（self-fetch／reload）係 0xF0xx 測試域，留喺 sys/mode；
// 0xF06D/0xF06F/0xF087 留喺 render_task 的 content action。呢個檔只包 pixel.json。
#include "sdkconfig.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"

#include "nc4.h"
#include "nc_action.h"
#include "nc_cfg.h"            // frame_interval_ms：目錄步數 → total_ms（0x3107／0x3108）
#include "nc_mode_catalog.h"

#if defined(NC_PIXEL_ACTION_CONTENT) && CONFIG_NETCORE_CONTENT
#include "nc_px_content.h"
#define NC_PIXEL_HAS_CONTENT 1
#else
#define NC_PIXEL_HAS_CONTENT 0
#endif

static const char *TAG = "pixelact";

#define CMD_MODE_LIST       0x3101
#define CMD_MODE_LIST_RSP   0x3102
#define CMD_MODE_GET        0x3103
#define CMD_MODE_GET_RSP    0x3104
#define CMD_MODE_SET        0x3105
#define CMD_MODE_STOP       0x3106
#define CMD_MODE_DETAIL     0x3107
#define CMD_MODE_DETAIL_RSP 0x3108

static void reply(nc4_ctx_t *ctx, uint16_t cmd, const uint8_t *p, size_t n)
{
    if (ctx == NULL || ctx->send == NULL || n > NC4_MAX_PAYLOAD) {
        return;
    }
    const size_t cap = (size_t)NC4_HDR_LEN + n + NC4_CRC_LEN;
    uint8_t *frame = malloc(cap);
    if (frame == NULL) {
        ESP_LOGW(TAG, "回覆 0x%04X：malloc %u B 失敗", (unsigned)cmd, (unsigned)cap);
        return;
    }
    const int len = nc4_pack_into(frame, cap, cmd, nc4_reply_addr(ctx), p, n);
    if (len > 0) {
        ctx->send(ctx->send_arg, frame, (size_t)len);
    }
    free(frame);
}

// ── 0x3101／0x3102／0x3107／0x3108：模式目錄（NCMODES）────────────
// 目錄住 sys/mode；呢度只係協議入口，同 remote feed 接收端。

// 步數 → 毫秒：效果以「步」定義，實際時間 = 步數 × frame_interval_ms（預設 20）。
static uint32_t mode_step_ms(uint32_t steps)
{
    const nc_system_cfg_t *sys = nc_cfg_system();
    const uint32_t fms = ((sys != NULL) && (sys->frame_interval_ms > 0))
                             ? sys->frame_interval_ms : 20u;
    const uint64_t ms = (uint64_t)steps * fms;
    return (ms > 0xFFFFFFFFu) ? 0xFFFFFFFFu : (uint32_t)ms;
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

// 0x3107（mode_type u8, mode_id u8）→ 0x3108（type, id, total_ms u32, name str16）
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
    // total_ms 由目錄記錄的步數換算（模式「報數」）：目錄係全板唯一一本，
    // 唔使問 pixel 任務都答得到（remote 來源冇步數 → 0，如實）。
    const uint32_t total_ms = (e != NULL) ? mode_step_ms(e->steps) : 0u;
    uint8_t p[1 + 1 + 4 + 2 + NC_MODE_NAME_MAX];
    size_t off = 0;
    p[off++] = type;
    p[off++] = mid;
    p[off++] = (uint8_t)total_ms;
    p[off++] = (uint8_t)(total_ms >> 8);
    p[off++] = (uint8_t)(total_ms >> 16);
    p[off++] = (uint8_t)(total_ms >> 24);
    const size_t nl = strlen(name);
    p[off++] = (uint8_t)nl;
    p[off++] = 0;
    memcpy(p + off, name, nl);
    off += nl;
    reply(ctx, CMD_MODE_DETAIL_RSP, p, off);
}

// ── 反向投喂（master → slave，沿用 0x3102／0x3108）─────────────
// 2026-12-10 定案、2026-12-11 先做接收端：冇 pixel 的面板靠 master 單播
// 清單／細節。同一個 command ID 平時係回覆，所以只可以喺「自己冇 local
// 模式」的板食（否則會把 slave 回覆當成投喂，覆蓋自己的掃描）。
static uint32_t feed_frame_ms(void)
{
    const nc_system_cfg_t *sys = nc_cfg_system();
    return ((sys != NULL) && (sys->frame_interval_ms > 0))
               ? sys->frame_interval_ms : 20u;
}

static bool feed_accept(void)
{
    if (nc_mode_catalog_source() == NC_MODE_SRC_LOCAL) {
        return false;   // 有 pixel／local 掃描：呢塊板係回答方，唔食投喂
    }
    return true;
}

// payload: type u8, count u8, entries u16 LE × count
static void on_mode_list_feed(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)ctx;
    if (!feed_accept()) {
        ESP_LOGW(TAG, "MODE_LIST feed 忽略：本地有 local 目錄");
        return;
    }
    if (f->len < 2) {
        ESP_LOGW(TAG, "MODE_LIST feed payload 太短（%u）", (unsigned)f->len);
        return;
    }
    const uint8_t type = f->data[0];
    const uint8_t count = f->data[1];
    if (f->len < (size_t)2 + (size_t)count * 2u) {
        ESP_LOGW(TAG, "MODE_LIST feed 長度不足：count=%u len=%u",
                 (unsigned)count, (unsigned)f->len);
        return;
    }
    static nc_mode_ent_t list[NC_MODE_CAT_MAX];
    memset(list, 0, sizeof(list));
    uint32_t n = 0;
    for (uint32_t i = 0; i < count && n < NC_MODE_CAT_MAX; i++) {
        const uint16_t id = (uint16_t)(f->data[2 + i * 2] |
                                       (f->data[3 + i * 2] << 8));
        if (id == 0) {
            continue;
        }
        list[n].id = id;
        n++;
    }
    // 舊 name／steps／maxF 保留；新 id 名留空，等 0x3108 補。
    nc_mode_catalog_fill_known(list, n);
    const esp_err_t e = nc_mode_catalog_set_remote(list, n);
    ESP_LOGI(TAG, "MODE_LIST feed type=%u → %u 筆（%s）",
             (unsigned)type, (unsigned)n, esp_err_to_name(e));
}

// payload: type u8, mode_id u8, total_ms u32 LE, name str_u16len
static void on_mode_detail_feed(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)ctx;
    if (!feed_accept()) {
        ESP_LOGW(TAG, "MODE_DETAIL feed 忽略：本地有 local 目錄");
        return;
    }
    if (f->len < 8) {
        ESP_LOGW(TAG, "MODE_DETAIL feed payload 太短（%u）", (unsigned)f->len);
        return;
    }
    const uint8_t type = f->data[0];
    const uint8_t mid = f->data[1];
    const uint32_t total_ms = (uint32_t)f->data[2] |
                              ((uint32_t)f->data[3] << 8) |
                              ((uint32_t)f->data[4] << 16) |
                              ((uint32_t)f->data[5] << 24);
    const uint16_t nl = (uint16_t)(f->data[6] | (f->data[7] << 8));
    const size_t avail = f->len - 8;
    if (nl > avail) {
        ESP_LOGW(TAG, "MODE_DETAIL feed name 長度超出（%u > %u）",
                 (unsigned)nl, (unsigned)avail);
        return;
    }
    char name[NC_MODE_NAME_MAX + 1];
    const size_t cp = (nl > NC_MODE_NAME_MAX) ? NC_MODE_NAME_MAX : nl;
    memcpy(name, f->data + 8, cp);
    name[cp] = '\0';
    const uint16_t id = (uint16_t)(((uint16_t)(type ? type : 1) << 8) | mid);
    const uint32_t steps = total_ms / feed_frame_ms();
    const esp_err_t e = nc_mode_catalog_set_remote_name(id, name, steps);
    ESP_LOGI(TAG, "MODE_DETAIL feed id=0x%04X total_ms=%u steps=%u name=%s（%s）",
             (unsigned)id, (unsigned)total_ms, (unsigned)steps, name,
             esp_err_to_name(e));
}

#if NC_PIXEL_HAS_CONTENT
// ── 0x3103／0x3104／0x3105／0x3106：mode manager（render_task）────────
// 協議語義照抄（mp schema）：MODE_SET 冇 ACK、MODE_STOP 0=暫停／1=熄燈。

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
    reply(ctx, CMD_MODE_GET_RSP, p, sizeof(p));
}

// 0x3105：mode_type, mode_id, start_delay_ms u16, brightness u8（255=不改）。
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
#endif  // NC_PIXEL_HAS_CONTENT

static const nc_action_t s_actions[] = {
    { CMD_MODE_LIST,       on_mode_list,       "pixel" },
    { CMD_MODE_LIST_RSP,   on_mode_list_feed,  "pixel" },
    { CMD_MODE_DETAIL,     on_mode_detail,     "pixel" },
    { CMD_MODE_DETAIL_RSP, on_mode_detail_feed, "pixel" },
#if NC_PIXEL_HAS_CONTENT
    { CMD_MODE_GET,  on_mode_get,  "pixel" },
    { CMD_MODE_SET,  on_mode_set,  "pixel" },
    { CMD_MODE_STOP, on_mode_stop, "pixel" },
#endif
};

NC_ACTION_TABLE_DEF(nc_pixel_action_table, "pixel", s_actions);

#if NC_PIXEL_HAS_CONTENT
// 廣播政策：MODE_SET／MODE_STOP 係單向命令（跟 mp：所有節點執行、唔回覆）。
static const nc_bcast_rule_t s_pixel_bcast_rules[] = {
    { CMD_MODE_SET,  NC_ACT_BCAST_EXEC_SILENT },
    { CMD_MODE_STOP, NC_ACT_BCAST_EXEC_SILENT },
};
NC_ACTION_BCAST_DEF(s_pixel_bcast_rules);
#endif
