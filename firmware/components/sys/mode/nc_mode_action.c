// 模式目錄（NCMODES）的測試／自控入口：0xF085 self-fetch、0xF086 reload。
//
// 2026-12-30：pixel.json 產品域 0x3101/0x3102/0x3107/0x3108 已搬去
// components/action/pixel_action；本檔只留 0xF0xx 測試域命令（仍住 mode 目錄的
// component）。self-fetch 照舊用 decoder dispatch 表搵 0x3101／0x3107 handler
// （而家喺 pixel_action），所以真跑 pack／parse，只係唔經線路。
#include <stdlib.h>
#include <string.h>

#include "nc4.h"
#include "nc_action.h"
#include "nc_cfg.h"            // frame_interval_ms：目錄步數 → total_ms（0x3107／0x3108）
#include "nc_mode_catalog.h"

#define CMD_MODE_LIST     0x3101   // self-fetch 自己發；handler 住 action/pixel_action
#define CMD_MODE_LIST_RSP 0x3102   // 對應回覆（pixel_action 產生；self-fetch 核對用）
#define CMD_MODE_DETAIL   0x3107   // 同上
#define CMD_MODE_DETAIL_RSP 0x3108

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
    { CMD_MODE_SELF_FETCH, on_mode_self_fetch, "mode" },
    { CMD_MODE_CAT_RELOAD, on_mode_cat_reload, "mode" },
};

NC_ACTION_TABLE_DEF(nc_mode_action_table, "mode", s_actions);
