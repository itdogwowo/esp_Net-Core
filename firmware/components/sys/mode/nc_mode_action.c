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
#include "nc_cfg.h"            // frame_interval_ms：目錄步數 → total_ms（0x3107／0x3108）
#include "nc_mode_catalog.h"

static const char *TAG = "modeact";

#define CMD_MODE_LIST     0x3101
#define CMD_MODE_LIST_RSP 0x3102
#define CMD_MODE_DETAIL   0x3107
#define CMD_MODE_DETAIL_RSP 0x3108

// 步數 → 毫秒：效果以「步」定義，實際時間 = 步數 × frame_interval_ms（預設 20）。
static uint32_t mode_step_ms(uint32_t steps)
{
    const nc_system_cfg_t *sys = nc_cfg_system();
    const uint32_t fms = ((sys != NULL) && (sys->frame_interval_ms > 0))
                             ? sys->frame_interval_ms : 20u;
    const uint64_t ms = (uint64_t)steps * fms;
    return (ms > 0xFFFFFFFFu) ? 0xFFFFFFFFu : (uint32_t)ms;
}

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

// JSON 回覆：一定要 `str_u16` 長度前綴（同 0xF088／0xF06E 一樣）。主機
// （WebMaster `/api/cmd`）用 `decode_str_u16()` 解 json 欄——raw JSON 會解析
// 唔到、只剩 hex（用家 2026-12-08 回報 0xF085 回覆開唔到 json）。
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
    // source=local 但係 0 筆（例如 local 檔已刪）唔應該鎖死 remote feed。
    if (nc_mode_catalog_source() == NC_MODE_SRC_LOCAL &&
        nc_mode_catalog_count() > 0) {
        return false;   // 有真正 local 模式：呢塊板係回答方，唔食投喂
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

// ── 測試／自控指令（0xF085／0xF086）────────────────────────────
// 用家要求：唔靠另一塊板，讓板子**自己**發 0x3101／0x3107、自己收 0x3102／0x3108，
// 把結果寫入模式目錄；另外可以直接注入 modes.ncst 之後 reload 顯示。
//
// 做法：直接叫同一份 handler（dispatch 表），用一個「捕捉回覆」的 ctx，
// 所以走的是真正的請求／回覆路徑（pack、JSON、parse 全部真跑），只係唔經線路。
#define CMD_MODE_SELF_FETCH 0xF085
#define CMD_MODE_CAT_RELOAD 0xF086

typedef struct {
    bool     got;
    uint16_t cmd;
    uint16_t len;
    uint8_t  data[512];
} cap_t;

static esp_err_t cap_send(void *arg, const uint8_t *frame, size_t len)
{
    cap_t *c = (cap_t *)arg;
    if (frame == NULL || len < (size_t)NC4_HDR_LEN + NC4_CRC_LEN) {
        return ESP_FAIL;
    }
    const uint16_t dlen = (uint16_t)(frame[7] | (frame[8] << 8));
    if ((size_t)NC4_HDR_LEN + dlen + NC4_CRC_LEN > len || dlen > sizeof(c->data)) {
        return ESP_FAIL;
    }
    c->cmd = (uint16_t)(frame[5] | (frame[6] << 8));
    c->len = dlen;
    memcpy(c->data, frame + NC4_HDR_LEN, dlen);
    c->got = true;
    return ESP_OK;
}

static nc4_handler_t find_handler(nc4_decoder_t *d, uint16_t cmd)
{
    const size_t n = nc4_decoder_count(d);
    for (size_t i = 0; i < n; i++) {
        uint16_t c;
        const char *owner;
        nc4_handler_t fn;
        if (nc4_decoder_at(d, i, &c, &owner, &fn) && c == cmd) {
            return fn;
        }
    }
    return NULL;
}

static void on_mode_self_fetch(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    static cap_t cap;                 // 唔放棧（512 B）
    static char js[640];
    if (ctx->decoder == NULL) {
        reply_json(ctx, CMD_MODE_SELF_FETCH, "{\"ok\":0}");
        return;
    }
    nc4_handler_t h_list = find_handler(ctx->decoder, CMD_MODE_LIST);
    nc4_handler_t h_det = find_handler(ctx->decoder, CMD_MODE_DETAIL);
    if (h_list == NULL || h_det == NULL) {
        snprintf(js, sizeof js, "{\"ok\":0,\"err\":\"no handler\"}");
        goto out;
    }
    const uint16_t self = nc4_decoder_cid(ctx->decoder);
    nc4_ctx_t sub = { .decoder = ctx->decoder, .send = cap_send,
                      .send_arg = &cap, .source = "self" };
    // ① 0x3101 清單（自己答 0x3102）
    const uint8_t q_type = 0;
    nc4_frame_t q = { .addr = self, .cmd = CMD_MODE_LIST, .data = &q_type, .len = 1 };
    cap.got = false;
    h_list(&sub, &q);
    if (!cap.got || cap.cmd != CMD_MODE_LIST_RSP || cap.len < 2) {
        snprintf(js, sizeof js, "{\"ok\":0,\"err\":\"list\"}");
        goto out;
    }
    const uint8_t cnt = cap.data[1];
    uint16_t ids[NC_MODE_CAT_MAX];
    uint32_t n = 0;
    for (uint32_t i = 0; i < cnt && n < NC_MODE_CAT_MAX; i++) {
        const uint32_t off = 2 + i * 2;
        if (off + 2 > cap.len) {
            break;
        }
        ids[n++] = (uint16_t)(cap.data[off] | (cap.data[off + 1] << 8));
    }
    // ② 先逐筆 0x3107（自己答 0x3108）收名＋total_ms，**最後才整份換**——
    //    如果先 set_remote_ids（清名），再問 detail，答案會係空（目錄被自己清掉）。
    static char names[NC_MODE_CAT_MAX][NC_MODE_NAME_MAX + 1];
    static uint32_t steps[NC_MODE_CAT_MAX];
    uint32_t named = 0;
    for (uint32_t i = 0; i < n; i++) {
        steps[i] = 0;
        names[i][0] = '\0';
        const uint8_t t = (uint8_t)(((ids[i] >> 8) & 0xFF) ? ((ids[i] >> 8) & 0xFF) : 1);
        const uint8_t p[2] = { t, (uint8_t)(ids[i] & 0xFF) };
        nc4_frame_t q2 = { .addr = self, .cmd = CMD_MODE_DETAIL, .data = p, .len = 2 };
        cap.got = false;
        h_det(&sub, &q2);
        if (!cap.got || cap.cmd != CMD_MODE_DETAIL_RSP || cap.len < 8) {
            continue;
        }
        const uint32_t total_ms = (uint32_t)cap.data[2] | ((uint32_t)cap.data[3] << 8) |
                                  ((uint32_t)cap.data[4] << 16) |
                                  ((uint32_t)cap.data[5] << 24);
        const nc_system_cfg_t *sys = nc_cfg_system();
        const uint32_t fms = ((sys != NULL) && (sys->frame_interval_ms > 0))
                                 ? sys->frame_interval_ms : 20u;
        if (total_ms > 0) {
            steps[i] = total_ms / fms;     // 0x3108 只報時間，這裡還原成步數
        }
        const uint16_t nl = (uint16_t)(cap.data[6] | (cap.data[7] << 8));
        if (8 + nl > cap.len) {
            continue;
        }
        const size_t cpy = (nl > NC_MODE_NAME_MAX) ? NC_MODE_NAME_MAX : nl;
        memcpy(names[i], cap.data + 8, cpy);
        names[i][cpy] = '\0';
        named++;
    }
    // ③ 整份一次過換入（source=remote）：名／步數已經喺上面 staging 好，
    //    唔會出現「先清空、2 秒後補返」的中間態（UI 見到空目錄／0 步）。
    static nc_mode_ent_t ents[NC_MODE_CAT_MAX];
    for (uint32_t i = 0; i < n; i++) {
        ents[i].id = ids[i];
        ents[i].steps = steps[i];
        ents[i].maxF = 0;                     // 0x3108 協議冇 maxF（如實 0）
        // 明確限長（names[i] 本身已 ≤ NC_MODE_NAME_MAX；寫 %.*s 免得 -Wformat-truncation）
        (void)snprintf(ents[i].name, sizeof ents[i].name, "%.*s",
                       (int)NC_MODE_NAME_MAX, names[i]);
    }
    // 整份覆寫之前先補回目錄已知的 steps／maxF／名：remote 協議冇 maxF，
    // steps 要對方報 0x3108 才有；一次查詢失敗唔應該把已知步數清做 0。
    nc_mode_catalog_fill_known(ents, n);
    (void)nc_mode_catalog_set_remote(ents, n);
    snprintf(js, sizeof js, "{\"ok\":1,\"n\":%u,\"named\":%u,\"src\":%u}",
             (unsigned)n, (unsigned)named, (unsigned)nc_mode_catalog_source());
out:
    reply_json(ctx, CMD_MODE_SELF_FETCH, js);
}

static void on_mode_cat_reload(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    const esp_err_t e = nc_mode_catalog_reload();
    char js[96];
    snprintf(js, sizeof js, "{\"ok\":%d,\"n\":%u,\"src\":%u}",
             (e == ESP_OK) ? 1 : 0, (unsigned)nc_mode_catalog_count(),
             (unsigned)nc_mode_catalog_source());
    reply_json(ctx, CMD_MODE_CAT_RELOAD, js);
}

static const nc_action_t s_actions[] = {
    { CMD_MODE_LIST,   on_mode_list,   "mode" },
    { CMD_MODE_DETAIL, on_mode_detail, "mode" },
    { CMD_MODE_LIST_RSP,   on_mode_list_feed,   "mode" },
    { CMD_MODE_DETAIL_RSP, on_mode_detail_feed, "mode" },
    { CMD_MODE_SELF_FETCH, on_mode_self_fetch, "mode" },
    { CMD_MODE_CAT_RELOAD, on_mode_cat_reload, "mode" },
};

NC_ACTION_TABLE_DEF(nc_mode_action_table, "mode", s_actions);
