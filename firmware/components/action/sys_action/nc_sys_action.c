// nc_sys_action.c — sys 域（0x10xx）指令：0x1002／0x1005／0x100D／0x100E／0x100F／0x1016。
//
// 2026-12-30：由 main.c 的 s_core_actions（owner "core"）搬入。discovery 的
// 靜態狀態（FF 節流表）同 helper（disc_fill_node／nc4_discovery_announce）一齊搬；
// main 只喺 B02 交 cid、開機尾叫 nc_sys_action_announce()。
//
// 同 main 嘅邊界（兩個弱 hook，main.c 提供強定義）：
//   · nc_sys_action_apply_master()：將 master_cid 套到所有已建立 decoder
//     （s_decoder[] 住 main；decode 任務 B06 之後才收指令）。
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "nc4.h"
#include "nc4_defer.h"
#include "nc4_discovery.h"
#include "nc4_espnow.h"
#include "nc4_link.h"
#include "nc_action.h"
#include "nc_state.h"
#include "nc_state_api.h"
#include "nc_state_boot.h"
#include "nc_task.h"
#include "nc_sys_action.h"

static const char *TAG = "sysact";

// sys.json 已實作子集（nc4.h 只有 REBOOT／STATUS_GET；其餘喺呢度定義）。
#define NC4_CMD_SLAVE_ANNOUNCE 0x1002
#define NC4_CMD_SYS_TASK_QUERY 0x1005
#define NC4_CMD_SYS_TASK_RSP   0x1006
#define NC4_CMD_IDENTIFY_REQ   0x100D
#define NC4_CMD_IDENTIFY_RSP   0x100E
#define NC4_CMD_SET_MASTER     0x1016

#define NC4_DISC_RETRY_K       1       // 節點回覆重試次數（舊項目預設 1：漏的靠主控再掃）
#define NC4_DISC_FF_KEEP       4

// main.c 提供：將 master_cid 套到所有 decoder（兩個核的回覆位址必須一致）。
// 弱引用：冇 main 嘅 host test／單獨 link 時 SET_MASTER 只寫 NVS，唔會爆 link。
extern void nc_sys_action_apply_master(uint16_t master) __attribute__((weak));

static uint16_t s_cid = NC4_ADDR_BROADCAST;   // 自己（node_identity_init 交過來）

void nc_sys_action_set_cid(uint16_t cid)
{
    s_cid = cid;
}

// JSON 回覆（str_u16len：2B 長度前綴 + UTF-8），同 schema 一致。
static void reply_json(nc4_ctx_t *ctx, uint16_t cmd, const char *js)
{
    if (ctx == NULL || ctx->send == NULL || js == NULL) {
        return;
    }
    size_t n = strlen(js);
    if (n > NC4_REPLY_JSON_MAX) {
        js = "{\"err\":\"reply_too_big\"}";
        n = strlen(js);
    }
    const size_t cap = (size_t)NC4_HDR_LEN + 2 + n + NC4_CRC_LEN;
    uint8_t *frame = malloc(cap);
    if (frame == NULL) {
        return;
    }
    uint8_t *data = frame + NC4_HDR_LEN;
    data[0] = (uint8_t)n;
    data[1] = (uint8_t)(n >> 8);
    memcpy(data + 2, js, n);
    const int len = nc4_pack_into(frame, cap, cmd, nc4_reply_addr(ctx), data, 2 + n);
    if (len > 0) {
        ctx->send(ctx->send_arg, frame, (size_t)len);
    }
    free(frame);
}

// ── 0x1005 SYS_TASK_QUERY → 0x1006 SYS_TASK_RSP ──
static void on_sys_task_query(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    // 緊湊清單（name/level/affinity/started/loops），保證合法 JSON。
    // 以前用 768 B 裝完整逐 loop JSON → 一定截斷成無效 JSON。
    char json[1024];
    nc_task_list_json(json, sizeof(json));
    reply_json(ctx, NC4_CMD_SYS_TASK_RSP, json);
}

// ── 0x100F REBOOT ──
static void on_reboot(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    uint32_t delay_ms = 0;
    if (f->len >= 4) {
        delay_ms = (uint32_t)f->data[0] | ((uint32_t)f->data[1] << 8) |
                   ((uint32_t)f->data[2] << 16) | ((uint32_t)f->data[3] << 24);
    }
    ESP_LOGW(TAG, "[%s] NC4 REBOOT (0x100F) delay=%ums",
             (ctx != NULL && ctx->source != NULL) ? ctx->source : "?", (unsigned)delay_ms);
    // S3：reboot 前把「今次改過」的 state 落盤（冇 dirty 就唔寫，避免無謂 WL 寫盤）。
    if (nc_state_dirty_count() > 0 || nc_state_persist_pending()) {
        const esp_err_t se = nc_state_persist();
        ESP_LOGW(TAG, "state commit：%s（dirty=%u）",
                 esp_err_to_name(se), (unsigned)nc_state_dirty_count());
    }
    vTaskDelay(pdMS_TO_TICKS(delay_ms + 50));
    esp_restart();
}

// ── 0x1016 SET_MASTER ──
static void on_set_master(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (f->len < 2) {
        return;
    }
    const uint16_t master = (uint16_t)(f->data[0] | (f->data[1] << 8));

    nvs_handle_t h = 0;
    if (nvs_open("node", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u16(h, "master_cid", master);
        nvs_commit(h);
        nvs_close(h);
    }
    if (nc_sys_action_apply_master != NULL) {
        nc_sys_action_apply_master(master);     // 兩個核的回覆位址必須一致
    }
    ESP_LOGW(TAG, "[%s] SET_MASTER → 0x%04X（之後回覆都填它）",
             (ctx != NULL && ctx->source != NULL) ? ctx->source : "?", master);
}

// ── 節點發現（搜尋掃描）：0x1002／0x100D／0x100E ──────────────────────
//
// 用家定案（2026-12-01）：FF（廣播）絕大多數情況**唔回應**，暫時只有 0x100D
// 會令節點回覆；而且回覆係「抖動後單播去 reply_cid」，唔會用 FF 回，
// 否則 N 台同一瞬間回 → 撞線／撞 air。
//
// 舊項目（mp_Net-Core）踩過嘅坑，呢度直接繼承：
//   · 身分（你是誰）≠ 方向（我聽誰）：回覆位址只作用於「這一封」，
//     **唔准為咗回 0x100E 而改 master_cid**（否則掃描 = 認主）。
//   · 非阻塞：handler 只排程（nc4_defer），由解碼迴圈到期送出。
//   · 抖動要用真隨機（esp_random）；用開機時鐘做隨機源會令同時上電的板聚集。

static uint32_t disc_fnv1a32(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

static void disc_fill_node(nc4_disc_node_t *n)
{
    memset(n, 0, sizeof(*n));
    n->cid = s_cid;
    // 角色：沿用本專案慣例（master.json = cid 0x0001）；其餘當 slave。
    n->role = (s_cid == 0x0001) ? NC4_DISC_ROLE_MASTER : NC4_DISC_ROLE_SLAVE;
    if (esp_read_mac(n->mac, ESP_MAC_WIFI_STA) != ESP_OK) {
        memset(n->mac, 0, sizeof(n->mac));
    }
    const esp_app_desc_t *app = esp_app_get_description();
    if (app != NULL) {
        n->fw_hash = disc_fnv1a32(app->version, strnlen(app->version, sizeof(app->version)));
        // app hash = ELF sha256 頭 4 bytes（big-endian）→ 同 status 的 app 欄位
        // 顯示順序一致（例：status app=5e1d93c4 ⇔ 呢度 0x5e1d93c4）。
        n->app_hash = ((uint32_t)app->app_elf_sha256[0] << 24) |
                      ((uint32_t)app->app_elf_sha256[1] << 16) |
                      ((uint32_t)app->app_elf_sha256[2] << 8) |
                      ((uint32_t)app->app_elf_sha256[3]);
    }
    n->up_s = (uint32_t)(esp_timer_get_time() / 1000000);
    const char *names[NC4_LINK_MAX];
    const size_t nn = nc4_link_names(names, NC4_LINK_MAX);
    for (size_t i = 0; i < nn; i++) {
        if (names[i] == NULL) {
            continue;
        }
        if (strncmp(names[i], "uart", 4) == 0) {
            n->caps |= 1u << 0;
        } else if (strcmp(names[i], "ESPNOW") == 0) {
            n->caps |= 1u << 1;
        }
    }
}

// FF 廣播回覆節流 —— 照舊項目（mp_Net-Core）：
//   · 鍵 = **問者 MAC**（唔係 bool；否則第二台遲開機嘅主控永遠收唔到）
//   · 只記最近 4 個問者；**冇時間窗**（本次開機內有效）
//   · `force=1` → 清除該問者記錄，重新自我介紹
// core 見唔到 MAC 時（UART／USB）fallback 用來源 link 名。
typedef struct {
    char key[20];
} disc_ff_t;
static disc_ff_t s_disc_ff[NC4_DISC_FF_KEEP];
static uint8_t s_disc_ff_next;

static void disc_ff_key(const nc4_ctx_t *ctx, char *out, size_t cap)
{
    uint8_t mac[6];
    if (nc4_rx_source_mac(mac)) {
        snprintf(out, cap, "%02X%02X%02X%02X%02X%02X",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        return;
    }
    snprintf(out, cap, "link:%s", (ctx != NULL && ctx->source != NULL) ? ctx->source : "?");
}

static bool disc_ff_recent(const char *key)
{
    for (size_t i = 0; i < NC4_DISC_FF_KEEP; i++) {
        if (s_disc_ff[i].key[0] != '\0' && strcmp(s_disc_ff[i].key, key) == 0) {
            return true;
        }
    }
    return false;
}

static void disc_ff_del(const char *key)
{
    for (size_t i = 0; i < NC4_DISC_FF_KEEP; i++) {
        if (s_disc_ff[i].key[0] != '\0' && strcmp(s_disc_ff[i].key, key) == 0) {
            s_disc_ff[i].key[0] = '\0';
        }
    }
}

static void disc_ff_mark(const char *key)
{
    if (disc_ff_recent(key)) {
        return;
    }
    snprintf(s_disc_ff[s_disc_ff_next % NC4_DISC_FF_KEEP].key,
             sizeof(s_disc_ff[0].key), "%s", key);
    s_disc_ff_next++;
}

// 0x1002：節點開機公告（單向、不回）
static void on_slave_announce(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    nc4_disc_node_t n;
    if (!nc4_disc_parse_announce(f->data, f->len, &n)) {
        return;
    }
    ESP_LOGI(TAG, "📣 announce @%s：cid=0x%04X role=%u fw=%08" PRIx32 " app=%08" PRIx32
             "（單向公告，唔回覆）",
             (ctx != NULL && ctx->source != NULL) ? ctx->source : "?", (unsigned)n.cid,
             (unsigned)n.role, n.fw_hash, n.app_hash);
}

// 0x100D：廣播點名。節點只在抖動窗內用 reply_cid 單播回 0x100E。
static void on_identify_req(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    nc4_disc_req_t req;
    if (!nc4_disc_parse_req(f->data, f->len, &req)) {
        return;                    // 版本唔對 → 唔回（唔好亂應）
    }
    const bool ff = (req.reply_cid == NC4_ADDR_BROADCAST) || (req.reply_cid == 0);
    char ff_key[20] = "";
    if (ff) {
        disc_ff_key(ctx, ff_key, sizeof(ff_key));
        if (req.force) {
            disc_ff_del(ff_key);       // 強制：清記錄再回
        } else if (disc_ff_recent(ff_key)) {
            return;                    // 同一個問者已經回過（舊項目預設：唔重複）
        }
        disc_ff_mark(ff_key);
    }

    nc4_disc_node_t n;
    disc_fill_node(&n);
    uint8_t payload[NC4_DISC_RSP_LEN];
    const size_t plen = nc4_disc_encode_rsp(payload, sizeof(payload), &n);
    if (plen == 0) {
        return;
    }
    uint8_t frame[NC4_HDR_LEN + NC4_DISC_RSP_LEN + NC4_CRC_LEN];
    const int total = nc4_pack_into(frame, sizeof(frame), NC4_CMD_IDENTIFY_RSP,
                                    ff ? NC4_ADDR_BROADCAST : req.reply_cid, payload, plen);
    if (total <= 0) {
        return;
    }
    if (ctx == NULL || ctx->send == NULL) {
        return;
    }
    if (req.timeout_ms == 0) {
        // 舊客戶端：唔抖動、立即回
        (void)ctx->send(ctx->send_arg, frame, (size_t)total);
        return;
    }
    // 抖動＋重試：k 個獨立隨機時刻，全部喺同一個 timeout_ms 窗內完成。
    uint16_t delays[8];
    const size_t k = nc4_disc_random_delays(req.timeout_ms, NC4_DISC_RETRY_K,
                                            nc4_defer_rand, delays);
    for (size_t i = 0; i < k; i++) {
        (void)nc4_defer_enqueue(ctx->send, ctx->send_arg, frame, (size_t)total, delays[i]);
    }
}

// 開機公告：links 都起好之後，向所有非 USB 出口廣播一次 0x1002。
// （USB 出口係 PC 工具，唔需要收到公告；只會製造雜訊。）
void nc_sys_action_announce(void)
{
    nc4_disc_node_t n;
    disc_fill_node(&n);
    uint8_t payload[NC4_DISC_ANN_LEN];
    const size_t plen = nc4_disc_encode_announce(payload, sizeof(payload), &n);
    if (plen == 0) {
        return;
    }
    uint8_t frame[NC4_HDR_LEN + NC4_DISC_ANN_LEN + NC4_CRC_LEN];
    const int total = nc4_pack_into(frame, sizeof(frame), NC4_CMD_SLAVE_ANNOUNCE,
                                    NC4_ADDR_BROADCAST, payload, plen);
    if (total <= 0) {
        return;
    }
    const char *names[NC4_LINK_MAX];
    const size_t nn = nc4_link_names(names, NC4_LINK_MAX);
    int sent = 0;
    for (size_t i = 0; i < nn; i++) {
        if (names[i] == NULL || strncmp(names[i], "usb", 3) == 0) {
            continue;
        }
        if (nc4_link_send(names[i], frame, (size_t)total) == ESP_OK) {
            sent++;
        }
    }
    ESP_LOGI(TAG, "📣 開機公告：cid=0x%04X → %d 條 link（唔等回覆）", (unsigned)s_cid, sent);
}

// 0x100E IDENTIFY_RSP（主控側）：記 cid＋MAC，畀 remote UI scan 之後有節點清單。
static void on_identify_rsp(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)ctx;
    nc4_disc_node_t n;
    if (!nc4_disc_parse_rsp(f->data, f->len, &n)) {
        return;
    }
    nc4_espnow_note_identify_rsp(&n, NULL);
    ESP_LOGI(TAG, "IDENTIFY_RSP：cid=0x%04X role=%u mac=%02X:%02X:%02X:%02X:%02X:%02X",
             (unsigned)n.cid, (unsigned)n.role,
             n.mac[0], n.mac[1], n.mac[2], n.mac[3], n.mac[4], n.mac[5]);
}

static const nc_action_t s_actions[] = {
    { NC4_CMD_SLAVE_ANNOUNCE, on_slave_announce, "sys" },
    { NC4_CMD_SYS_TASK_QUERY, on_sys_task_query, "sys" },
    { NC4_CMD_IDENTIFY_REQ,   on_identify_req,   "sys" },
    { NC4_CMD_IDENTIFY_RSP,   on_identify_rsp,   "sys" },
    { NC4_CMD_REBOOT,         on_reboot,         "sys" },
    { NC4_CMD_SET_MASTER,     on_set_master,     "sys" },
};

// 廣播政策例外（預設 DROP）：只有呢幾條可以喺 FF 下做嘢；
// 其中 0x100D 係唯一會產生回覆嘅（handler 用 reply_cid 單播回）。
static const nc_bcast_rule_t s_bcast_rules[] = {
    { NC4_CMD_SLAVE_ANNOUNCE, NC_ACT_BCAST_EXEC_SILENT },
    { NC4_CMD_IDENTIFY_REQ,   NC_ACT_BCAST_REPLY },
    { NC4_CMD_IDENTIFY_RSP,   NC_ACT_BCAST_EXEC_SILENT },
};
NC_ACTION_BCAST_DEF(s_bcast_rules);

NC_ACTION_TABLE_DEF(nc_sys_action_table, "sys", s_actions);
