#include "nc4.h"
#include "nc_buf.h"
#include "nc_action.h"
#include "nc4_link.h"
#include "nc4_router.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nc4_bus.h"

// handler 的互斥**屬於 decoder，不是全域**：
//   一個 decoder 一次執行一個 handler；多個 decoder（每核一個）可以同時各跑一個。
// 這是「一個解碼器執行一個指令」的模型，也是 Network.nc4.decode[] 那張表的意思。
// ⚠️ 要開第二個 decoder 之前，handler 必須是 reentrant（不能共寫 static 回覆緩衝）。
static const char *TAG = "nc4";

struct nc4_decoder {
    // 指令表唔再住喺呢個 struct：由 nc_action 管理器統計＋一次配置＋封存
    //（見 nc_action.h）。decoder 只保留「誰是我、一次跑一個」這些狀態。
    SemaphoreHandle_t lock;   // 這個 decoder 的執行鎖（一個 decoder 一次一個 handler）
    uint16_t cid;          // 我自己（0xFFFF = 未設定）
    uint16_t master_cid;   // 我的上級（0xFFFF = 未設定）
    uint32_t dropped_addr; // 丟掉的「不是給我的」幀
    uint8_t *reply;        // 回覆幀（NC4_REPLY_FRAME_MAX B，見 nc4_reply_buf）
    bool reply_external;   // true = 由 plan／nc_buf 提供，destroy 唔 free
};

static inline void decoder_lock(nc4_decoder_t *d)
{
    if (d != NULL && d->lock != NULL) {
        xSemaphoreTake(d->lock, portMAX_DELAY);
    }
}

static inline void decoder_unlock(nc4_decoder_t *d)
{
    if (d != NULL && d->lock != NULL) {
        xSemaphoreGive(d->lock);
    }
}

struct nc4_parser {
    // 解析器環＝一條 nc_buf（2026-11-10 由手寫 start/end 改成 nc_buf；
    // 2026-11-14 內部環改用 RING；外部傳入的 ring 可以是線性 STREAM）
    nc_buf_t *ring;
    size_t cap;         // = 環容量（nc_buf_slot_bytes）
    nc4_ctx_t ctx;

    // 壞幀統計：以前 CRC 錯了只會靜靜前移 1 byte，外面完全看不出來。
    uint32_t n_crc_err;     // CRC32 對不上
    uint32_t n_bad_hdr;     // VER 不對 / LEN 超上限

    // 尺寸量測（緩衝區貼身化用）：這條線「到底收多大的幀」。
    // n_max_dlen = 表頭宣稱的最大 payload（包含放唔落而丟棄的 —— 那才代表真實需求）
    // n_max_ok   = 真正通過 CRC 並 dispatch 的最大 payload
    uint32_t n_max_dlen;
    uint32_t n_max_ok;
    uint32_t n_frames;      // 成功 dispatch 的幀數（bench／診斷）
};

// ───────────────────────── decoder ─────────────────────────

nc4_decoder_t *nc4_decoder_create(void)
{
    nc4_decoder_t *d = calloc(1, sizeof(nc4_decoder_t));
    if (d == NULL) {
        return NULL;
    }
    d->cid = NC4_ADDR_BROADCAST;
    d->master_cid = NC4_ADDR_BROADCAST;
    d->lock = xSemaphoreCreateMutex();
    if (d->lock == NULL) {
        free(d);
        return NULL;
    }
    // 回覆幀：**不自己配**，由呼叫端交入（開機時是 plan 的 nc_buf）。
    //
    // 以前這裡先 malloc 2,615 B（PSRAM 優先、冇就內部），B09 再由 plan 的緩衝
    // 換走並 free 返 —— 那個 free 發生在 plan carve **之後**，會在 heap 中間
    // 留一個洞（C3 冇 PSRAM，就是內部 RAM）。租用／釋放一次就會多一個洞，
    // 同「開機一次要齊、永不釋放」的緩衝原則相反。現在由 plan 直接提供，
    // create 不含任何配置（除了 decoder 本身與 lock）。
    //
    // 時間序：create（B07）→ plan carve（B08）→ nc4_decoder_set_reply()（B09）。
    // 指令要等 loop 開跑（B11）才可能到達，所以中間沒有任何 handler 會碰 reply。
    d->reply = NULL;
    d->reply_external = false;
    return d;
}

void nc4_decoder_set_cid(nc4_decoder_t *decoder, uint16_t cid)
{
    if (decoder != NULL) {
        decoder->cid = cid;
    }
}

uint16_t nc4_decoder_cid(const nc4_decoder_t *decoder)
{
    return decoder ? decoder->cid : NC4_ADDR_BROADCAST;
}

void nc4_decoder_set_master_cid(nc4_decoder_t *decoder, uint16_t master_cid)
{
    if (decoder != NULL) {
        decoder->master_cid = master_cid;
    }
}

uint16_t nc4_decoder_master_cid(const nc4_decoder_t *decoder)
{
    return decoder ? decoder->master_cid : NC4_ADDR_BROADCAST;
}

uint8_t *nc4_decoder_reply_buf(nc4_decoder_t *decoder)
{
    return decoder ? decoder->reply : NULL;
}

esp_err_t nc4_decoder_set_reply(nc4_decoder_t *decoder, void *buf)
{
    if (decoder == NULL || buf == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!decoder->reply_external) {
        free(decoder->reply);      // 換走自己 malloc 的那塊
    }
    decoder->reply = (uint8_t *)buf;
    decoder->reply_external = true;
    return ESP_OK;
}

// 射頻來源 MAC：由傳輸層喺 feed parser 之前設定（同一個 task 內使用）。
static uint8_t s_rx_src_mac[6];
static bool s_rx_src_mac_ok;

void nc4_note_rx_source_mac(const uint8_t mac[6])
{
    if (mac == NULL) {
        s_rx_src_mac_ok = false;
        return;
    }
    memcpy(s_rx_src_mac, mac, 6);
    s_rx_src_mac_ok = true;
}

bool nc4_rx_source_mac(uint8_t mac[6])
{
    if (!s_rx_src_mac_ok || mac == NULL) {
        return false;
    }
    memcpy(mac, s_rx_src_mac, 6);
    return true;
}

uint16_t nc4_reply_addr(const nc4_ctx_t *ctx)
{
    if (ctx == NULL || ctx->decoder == NULL) {
        return NC4_ADDR_BROADCAST;
    }
    return ctx->decoder->master_cid;
}

void nc4_decoder_destroy(nc4_decoder_t *decoder)
{
    if (decoder == NULL) {
        return;
    }
    if (decoder->lock != NULL) {
        vSemaphoreDelete(decoder->lock);
    }
    if (!decoder->reply_external) {
        free(decoder->reply);      // 外部提供的不歸 decoder 管
    }
    free(decoder);
}

static nc4_handler_t decoder_lookup(nc4_decoder_t *decoder, uint16_t cmd)
{
    (void)decoder;
    return nc_action_find(cmd);      // 已排序 → 二分搜尋
}

size_t nc4_decoder_count(const nc4_decoder_t *decoder)
{
    return decoder ? nc_action_count() : 0;
}

bool nc4_decoder_at(const nc4_decoder_t *decoder, size_t i, uint16_t *cmd,
                    const char **owner, nc4_handler_t *handler)
{
    return decoder ? nc_action_at(i, cmd, owner, handler) : false;
}

bool nc4_decoder_has(const nc4_decoder_t *decoder, uint16_t cmd)
{
    return decoder ? (nc_action_find(cmd) != NULL) : false;
}

// ───────────────────────── pack ─────────────────────────

static void wr_u16(uint8_t *b, uint16_t v)
{
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)(v >> 8);
}

int nc4_pack_into(uint8_t *buf, size_t cap, uint16_t cmd, uint16_t addr,
                  const uint8_t *payload, size_t payload_len)
{
    if (buf == NULL || payload_len > NC4_MAX_PAYLOAD) {
        return -1;
    }
    const size_t total = NC4_HDR_LEN + payload_len + NC4_CRC_LEN;
    if (cap < total) {
        return -1;
    }

    buf[0] = NC4_SOF_0;
    buf[1] = NC4_SOF_1;
    buf[2] = NC4_VERSION;
    wr_u16(buf + 3, addr);
    wr_u16(buf + 5, cmd);
    wr_u16(buf + 7, (uint16_t)payload_len);
    if (payload_len) {
        // memmove 而不是 memcpy：容許就地打包（payload 指向 buf + NC4_HDR_LEN，
        // 也就是把 DATA 直接砌在自己的幀裡，省掉一塊獨立的工作緩衝）。
        memmove(buf + NC4_HDR_LEN, payload, payload_len);
    }

    const uint32_t crc = esp_rom_crc32_le(0, buf + 2, NC4_HDR_LEN - 2 + payload_len);
    uint8_t *p = buf + NC4_HDR_LEN + payload_len;
    p[0] = (uint8_t)crc;
    p[1] = (uint8_t)(crc >> 8);
    p[2] = (uint8_t)(crc >> 16);
    p[3] = (uint8_t)(crc >> 24);
    return (int)total;
}

static uint32_t rd_u32le(const uint8_t *b)
{
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

// ───────────────────────── parser ─────────────────────────

nc4_parser_t *nc4_parser_create(nc4_decoder_t *decoder, nc4_send_fn send, void *send_arg,
                                const char *source, size_t max_frame)
{
    if (decoder == NULL) {
        return NULL;
    }
    if (max_frame == 0 || max_frame > NC4_MAX_FRAME) {
        max_frame = NC4_MAX_FRAME;
    }
    nc4_parser_t *p = calloc(1, sizeof(*p));
    if (p == NULL) {
        return NULL;
    }
    char name[NC4_LINK_NAME_MAX + 4];
    snprintf(name, sizeof(name), "%.*s.rx", NC4_LINK_NAME_MAX, source ? source : "p");
    // 2026-11-14：內部 parser 環改用真 RING（唔壓實）。
    // 外部傳入的 ring（create_buf／create_in）可能是線性 STREAM；feed 兩者都支援。
    p->ring = nc_buf_create(name, NC_BUF_SRAM, (uint32_t)max_frame, 1,
                            NC_BUF_F_STREAM | NC_BUF_F_RING | NC_BUF_F_RUNTIME);
    if (p->ring == NULL) {
        free(p);
        return NULL;
    }
    p->cap = max_frame;
    p->ctx.decoder = decoder;
    p->ctx.send = send;
    p->ctx.send_arg = send_arg;
    p->ctx.source = source ? source : "?";
    return p;
}

nc4_parser_t *nc4_parser_create_buf(nc_buf_t *ring, nc4_decoder_t *decoder,
                                    nc4_send_fn send, void *send_arg,
                                    const char *source)
{
    if (ring == NULL || decoder == NULL) {
        return NULL;
    }
    nc4_parser_t *p = calloc(1, sizeof(*p));
    if (p == NULL) {
        return NULL;
    }
    p->ring = ring;
    p->cap = nc_buf_slot_bytes(ring);
    p->ctx.decoder = decoder;
    p->ctx.send = send;
    p->ctx.send_arg = send_arg;
    p->ctx.source = source ? source : "?";
    return p;
}

nc4_parser_t *nc4_parser_create_in(void *region, size_t region_bytes,
                                   nc4_decoder_t *decoder, nc4_send_fn send,
                                   void *send_arg, const char *source)
{
    if (region == NULL || decoder == NULL || region_bytes < NC4_HDR_LEN + NC4_CRC_LEN) {
        return NULL;
    }
    nc4_parser_t *p = calloc(1, sizeof(*p));
    if (p == NULL) {
        return NULL;
    }
    char name[NC4_LINK_NAME_MAX + 4];
    snprintf(name, sizeof(name), "%.*s.rx", NC4_LINK_NAME_MAX, source ? source : "p");
    // 外部區域（plan 給的）：owns=false，release 只會除名，唔會 free 區域
    // 同一塊 region 可能已經由 plan／管理器包裝過（usb.rx）：重用，唔重複登記。
    p->ring = nc_buf_find_region(region, region_bytes);
    if (p->ring == NULL) {
        // where 要講真話：region 由 line_alloc 決定（mem=auto 通常係 PSRAM），
        // 但以前這裡硬寫 NC_BUF_SRAM → status mem 顯示 S，令人以為緩衝佔 internal。
        // 用指標本身判斷（P4/S3 的 PSRAM 在 external RAM 範圍）。
        const nc_buf_where_t where = esp_ptr_external_ram(region) ? NC_BUF_PSRAM : NC_BUF_SRAM;
        p->ring = nc_buf_at(name, region, region_bytes, where,
                            (uint32_t)region_bytes, 1, NC_BUF_F_STREAM | NC_BUF_F_RUNTIME);
    }
    if (p->ring == NULL) {
        free(p);
        return NULL;
    }
    p->cap = region_bytes;
    p->ctx.decoder = decoder;
    p->ctx.send = send;
    p->ctx.send_arg = send_arg;
    p->ctx.source = source ? source : "?";
    return p;
}

void nc4_parser_destroy(nc4_parser_t *parser)
{
    if (parser == NULL) {
        return;
    }
    // runtime 建立的環：除名（外部區域唔會 free；自己配置的才還返 heap）
    nc_buf_release(parser->ring);
    free(parser);
}

// 轉寄限速警告（實作在下面；這裡先宣告）
static void nc4_warn_throttled(const char *src, const char *fmt, ...);

// ── 跨核轉寄（2026-11-10：nc_pool ＋ 手寫 queue → 一條 nc_buf FIFO）──
//
// 為什麼要轉寄：來源核唔可以揸住 parser 環去等目的核送（會 block 整個 decode）。
// 舊做法：`nc_pool.forward` 借一格 → copy → 推入每核手寫環（深度 8）→ notify
// 新做法：每核一條 **FIFO 緩衝**（`fwd.c0`／`fwd.c1`，PSRAM），
//         格首 16 B 放目的 link 名（用 reserve），後面放整幀。
//         一條 buffer 就是一個佇列 —— 唔再需要 slot 指標＋queue 兩份東西。
//
// 這是設計上**唯一允許**的跨核 notify（forward 專用）；bus producer 的 kick
// 仍然係同核（nc4_bus_kick 會計 remote kick）。
#define NC4_FWD_DEPTH 4

static nc_buf_t *s_fwd_buf[2];
static SemaphoreHandle_t s_fwd_mtx[2];      // 多個來源 task 可能同時轉寄（契約 C6）
static uint32_t s_fwd_frames[2];
static uint32_t s_fwd_drops[2];
static uint32_t s_fwd_err[2];

static nc_buf_t *fwd_buf_get(int core)
{
    if (core < 0 || core > 1) {
        return NULL;
    }
    if (s_fwd_buf[core] != NULL) {
        return s_fwd_buf[core];
    }
    char name[16];
    snprintf(name, sizeof(name), "fwd.c%d", core);
    const uint32_t slot = (uint32_t)NC4_LINK_NAME_MAX + (uint32_t)NC4_MAX_FRAME;
    // PSRAM：轉寄只係 staging，最後都係 copy 入 driver 環（唔需要 DMA）
    nc_buf_t *b = nc_buf_create(name, NC_BUF_PSRAM, slot, NC4_FWD_DEPTH,
                                NC_BUF_F_RUNTIME);
    if (b == NULL) {
        return NULL;
    }
    s_fwd_buf[core] = b;
    return b;
}

static void fwd_enqueue(int core, const char *dst, const uint8_t *base, size_t total)
{
    if (core < 0 || core > 1) {
        s_fwd_drops[0]++;
        return;
    }
    nc_buf_t *b = fwd_buf_get(core);
    if (b == NULL) {
        s_fwd_drops[core]++;
        return;
    }
    if (total + NC4_LINK_NAME_MAX > nc_buf_slot_bytes(b)) {
        s_fwd_drops[core]++;        // 正常唔會發生（parser 已擋超大幀）
        return;
    }
    if (s_fwd_mtx[core] == NULL) {
        s_fwd_mtx[core] = xSemaphoreCreateMutex();
    }
    if (s_fwd_mtx[core] != NULL) {
        xSemaphoreTake(s_fwd_mtx[core], portMAX_DELAY);
    }
    uint8_t *p = nc_buf_put_begin(b, NC4_LINK_NAME_MAX);
    if (p == NULL) {
        s_fwd_drops[core]++;        // 佇列滿：丟（唔等，來源核唔可以停）
    } else {
        char *nm = (char *)(p - NC4_LINK_NAME_MAX);
        memset(nm, 0, NC4_LINK_NAME_MAX);
        snprintf(nm, NC4_LINK_NAME_MAX, "%s", dst ? dst : "");
        memcpy(p, base, total);
        if (nc_buf_put_end(b, (uint32_t)total) != ESP_OK) {
            s_fwd_drops[core]++;
        } else {
            nc4_bus_kick_core(core);
        }
    }
    if (s_fwd_mtx[core] != NULL) {
        xSemaphoreGive(s_fwd_mtx[core]);
    }
}

// 目的核 decode loop 呼叫：把 FIFO 裡的幀送出去（每次最多 8 幀）。
int nc4_fwd_poll(int core)
{
    if (core < 0 || core > 1) {
        return 0;
    }
    nc_buf_t *b = s_fwd_buf[core];
    if (b == NULL) {
        return 0;
    }
    int n = 0;
    for (; n < 8; n++) {
        uint32_t len = 0;
        uint32_t off = 0;
        uint8_t *p = nc_buf_get(b, &len, &off);
        if (p == NULL) {
            break;
        }
        const char *dst = (const char *)(p - off);   // 格首：目的 link 名
        const esp_err_t err = nc4_link_send(dst, p, len);
        if (err == ESP_OK) {
            s_fwd_frames[core]++;
        } else {
            s_fwd_err[core]++;
            nc4_warn_throttled("fwd", "跨核轉寄 → %s 失敗：%s（整幀丟棄）",
                               dst, esp_err_to_name(err));
        }
        nc_buf_get_end(b);
    }
    return n;
}

size_t nc4_fwd_json(char *buf, size_t cap)
{
    if (buf == NULL || cap == 0) {
        return 0;
    }
    return (size_t)snprintf(buf, cap,
                            "{\"core0\":{\"frames\":%u,\"drops\":%u,\"err\":%u},"
                            "\"core1\":{\"frames\":%u,\"drops\":%u,\"err\":%u}}",
                            (unsigned)s_fwd_frames[0], (unsigned)s_fwd_drops[0],
                            (unsigned)s_fwd_err[0], (unsigned)s_fwd_frames[1],
                            (unsigned)s_fwd_drops[1], (unsigned)s_fwd_err[1]);
}

// ── 轉寄：routes[].out 裡的 link 是「送出去」，不是「自己解」──
// 走 nc4_link_send（link 名 → 目的通道自己的 TX 緩衝／FIFO），不經過回覆幀。
// 失敗只可以丟：幀的來源是 parser 環／PUSH 插槽，handler 返回後就失效，
// 所以「稍後重試」不可能。丟棄由 link 表計數（drops），STATUS 看得到。
static void parser_forward(nc4_parser_t *parser, const uint8_t *base, size_t total)
{
    const char *outs[NC4_ROUTE_OUT_MAX];
    const int n = nc4_router_links(parser->ctx.source, outs, NC4_ROUTE_OUT_MAX);
    const int my_core = (int)xPortGetCoreID();
    for (int i = 0; i < n; i++) {
        const int dst_core = nc4_router_core(outs[i]);
        if (dst_core >= 0 && dst_core != my_core) {
            // 跨核：copy 入 forward pool，目的核自己送（來源核唔等）
            fwd_enqueue(dst_core, outs[i], base, total);
            continue;
        }
        const esp_err_t e = nc4_link_send(outs[i], base, total);
        if (e != ESP_OK) {
            nc4_warn_throttled(parser->ctx.source, "轉寄 → %s 失敗：%s（整幀丟棄）",
                               outs[i], esp_err_to_name(e));
        }
    }
}

// 幀已驗過 CRC：ADDR 過濾後 dispatch。
// base = 幀起點（SOF），dlen 已驗證 ≤ NC4_MAX_PAYLOAD。
// 只借用呼叫端的緩衝，不複製 —— handler 回傳後 frame.data 即失效。
static nc4_rx_filter_fn s_rx_filter;
static void *s_rx_filter_arg;

// 廣播（FF）被政策丟棄的次數（診斷）
static uint32_t s_bcast_dropped;

// EXEC_SILENT：廣播幀照執行，但 handler 回覆一律丟棄（唔佔用 link 頻寬）。
static esp_err_t discard_send(void *arg, const uint8_t *frame, size_t len)
{
    (void)arg;
    (void)frame;
    (void)len;
    return ESP_OK;
}

void nc4_set_rx_filter(nc4_rx_filter_fn fn, void *arg)
{
    s_rx_filter = fn;
    s_rx_filter_arg = arg;
}

static void parser_dispatch(nc4_parser_t *parser, const uint8_t *base, uint16_t dlen)
{
    const size_t total = (size_t)NC4_HDR_LEN + dlen + NC4_CRC_LEN;

    // transport 的前置過濾（例如半雙工回音）：parser 唔識 echo，只叫一次 hook。
    // 一定要在轉寄與地址過濾之前，否則 echo 會被當新幀再執行／再轉出去。
    if (s_rx_filter != NULL &&
        s_rx_filter(parser->ctx.source, base, total, s_rx_filter_arg)) {
        return;
    }

    nc4_frame_t f = {
        .addr = (uint16_t)(base[3] | (base[4] << 8)),
        .cmd = (uint16_t)(base[5] | (base[6] << 8)),
        .data = base + NC4_HDR_LEN,
        .len = dlen,
    };

    // 轉寄（routes[].out 裡的 link 名）：**先出去，後本地執行**。
    // 一定要在 handler 之前：frame.data 指向 parser 環／PUSH 插槽／跨環 scratch，
    // handler 一返回就會被下一幀覆寫，到時想 copy 已經冇得 copy。
    // 位址過濾放在轉寄之後：hub 轉出去的幀，目的地不一定是自己。
    parser_forward(parser, base, (size_t)NC4_HDR_LEN + dlen + NC4_CRC_LEN);

    // ADDR 過濾：只收廣播或定址到本機 cid 的幀（與 mp 版 app.handle_stream 一致）
    const uint16_t my_cid = parser->ctx.decoder->cid;
    if (f.addr != NC4_ADDR_BROADCAST && f.addr != my_cid) {
        parser->ctx.decoder->dropped_addr++;
        return;
    }

    nc4_handler_t h = decoder_lookup(parser->ctx.decoder, f.cmd);
    if (h == NULL) {
        ESP_LOGD(TAG, "[%s] 未註冊的 cmd 0x%04X (len=%u)", parser->ctx.source, f.cmd, f.len);
        return;
    }

    // 廣播政策（2026-12-01）：FF 絕大多數情況唔回應。
    //   DROP          → 唔執行、唔回（查詢類預設）
    //   EXEC_SILENT   → 執行、回覆丟棄（MODE_SET／MODE_STOP 等單向命令）
    //   REPLY         → 執行；handler 自己用 payload 位址回（只有 0x100D）
    // 回覆位址一律由 handler 決定（唔准為回覆而改 master_cid）。
    const bool bcast = (f.addr == NC4_ADDR_BROADCAST);
    const uint8_t pol = nc_action_bcast(f.cmd);
    if (bcast && pol == (uint8_t)NC_ACT_BCAST_DROP) {
        s_bcast_dropped++;
        return;
    }

    decoder_lock(parser->ctx.decoder);
    nc4_send_fn saved_send = parser->ctx.send;
    void *saved_arg = parser->ctx.send_arg;
    if (bcast && pol == (uint8_t)NC_ACT_BCAST_EXEC_SILENT) {
        parser->ctx.send = discard_send;
        parser->ctx.send_arg = NULL;
    }
    h(&parser->ctx, &f);
    parser->ctx.send = saved_send;
    parser->ctx.send_arg = saved_arg;
    decoder_unlock(parser->ctx.decoder);
}

// 診斷：廣播被 DROP 了幾多次（STATUS／測試用）
uint32_t nc4_bcast_dropped(void)
{
    return s_bcast_dropped;
}

void nc4_parser_reset(nc4_parser_t *parser)
{
    if (parser != NULL) {
        nc_buf_skip(parser->ring, nc_buf_pending(parser->ring));
    }
}

void nc4_parser_errors(const nc4_parser_t *parser, uint32_t *crc_err, uint32_t *bad_hdr)
{
    if (crc_err != NULL) {
        *crc_err = (parser != NULL) ? parser->n_crc_err : 0;
    }
    if (bad_hdr != NULL) {
        *bad_hdr = (parser != NULL) ? parser->n_bad_hdr : 0;
    }
}

// 清掉統計（尺寸量測的 before/after 要用乾淨的窗口；0xF008 reset=1 會呼叫）
void nc4_parser_reset_stats(nc4_parser_t *parser)
{
    if (parser == NULL) {
        return;
    }
    parser->n_crc_err = 0;
    parser->n_bad_hdr = 0;
    parser->n_max_dlen = 0;
    parser->n_max_ok = 0;
}

void nc4_parser_peaks(const nc4_parser_t *parser, uint32_t *max_dlen, uint32_t *max_ok)
{
    if (max_dlen != NULL) {
        *max_dlen = (parser != NULL) ? parser->n_max_dlen : 0;
    }
    if (max_ok != NULL) {
        *max_ok = (parser != NULL) ? parser->n_max_ok : 0;
    }
}

// 看 9 B 表頭判斷整幀長度；不是合法表頭回 0。
// 給「先看表頭、再決定這次要 recv 多少」的傳輸層用（frame-aligned 收包）。
size_t nc4_header_total(const uint8_t *hdr)
{
    if (hdr == NULL || hdr[0] != NC4_SOF_0 || hdr[1] != NC4_SOF_1 ||
        hdr[2] != NC4_VERSION) {
        return 0;
    }
    const uint16_t dlen = (uint16_t)(hdr[7] | (hdr[8] << 8));
    if (dlen > NC4_MAX_PAYLOAD) {
        return 0;
    }
    return NC4_HDR_LEN + (size_t)dlen + NC4_CRC_LEN;
}

// 直接解析「一個完整 frame」：buf 從 SOF 開始、len 必須等於 13+dlen。
// **零複製**：不進 ring、不 memcpy；dispatch 時 frame.data 指向 buf+9。
// 呼叫端（frame-aligned 的 transport）負責提供連續且完整的一幀。
esp_err_t nc4_parser_frame(nc4_parser_t *parser, const uint8_t *buf, size_t len)
{
    if (parser == NULL || buf == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const size_t total = nc4_header_total(buf);
    if (total == 0 || len != total) {
        return ESP_ERR_INVALID_SIZE;
    }
    const uint16_t dlen = (uint16_t)(total - NC4_HDR_LEN - NC4_CRC_LEN);

    // CRC32（esp_rom_crc32_le(0,…) 與 MP 版 binascii.crc32(x,0) 等價）
    const uint32_t want = rd_u32le(buf + NC4_HDR_LEN + dlen);
    const uint32_t got = esp_rom_crc32_le(0, buf + 2, NC4_HDR_LEN - 2 + dlen);
    if (want != got) {
        parser->n_crc_err++;
        return ESP_ERR_INVALID_CRC;
    }

    parser_dispatch(parser, buf, dlen);
    return ESP_OK;
}

// 溢位／過大幀的警告限速：每秒最多一行。唔限速的話，洪水測試會用 log 淹死
// 自己的 CDC TX（實測：8 KB 幀 × 8 MB → 三萬行，回覆全部排唔到隊）。
static void nc4_warn_throttled(const char *src, const char *fmt, ...)
{
    static int64_t  s_last_us;
    static uint32_t s_count;
    s_count++;
    const int64_t now = esp_timer_get_time();
    if (now - s_last_us < 1000000) {
        return;
    }
    s_last_us = now;
    char msg[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    ESP_LOGW(TAG, "[%s] %s（累計 %u 次，每秒最多 1 行）", src, msg, (unsigned)s_count);
}

// 跨環 frame 的線性化暫存：每個 core 一塊（feed 在該核的 decode task 內同步跑）。
// 只有「frame 跨環」才用；平常 frame 直接由環指標 dispatch，零複製。
// 16.4 KB，只在 decode task 內同步使用（非 ISR／非 flash-write path）。放 PSRAM BSS，
// 省 internal RAM 給 TinyUSB CDC／WiFi；EXT_RAM_BSS_ATTR 冇開時照舊 internal。
static uint8_t s_parse_scratch[CONFIG_FREERTOS_NUMBER_OF_CORES][NC4_MAX_FRAME]
    EXT_RAM_BSS_ATTR __attribute__((aligned(64)));

static inline uint8_t *parser_scratch(void)
{
    int core = (int)xPortGetCoreID();
    if (core < 0 || core >= CONFIG_FREERTOS_NUMBER_OF_CORES) {
        core = 0;
    }
    return s_parse_scratch[core];
}

// 在兩段（或一段）之內找 SOF；回傳「由環頭起算」的 offset，冇就 0xFFFFFFFF。
static uint32_t parser_find_sof(const uint8_t *p0, uint32_t n0,
                                const uint8_t *p1, uint32_t n1)
{
    for (uint32_t i = 0; i + 1 < n0; i++) {
        if (p0[i] == NC4_SOF_0 && p0[i + 1] == NC4_SOF_1) {
            return i;
        }
    }
    if (n0 > 0 && n1 > 0 && p0[n0 - 1] == NC4_SOF_0 && p1[0] == NC4_SOF_1) {
        return n0 - 1;              // SOF 跨段
    }
    for (uint32_t i = 0; i + 1 < n1; i++) {
        if (p1[i] == NC4_SOF_0 && p1[i + 1] == NC4_SOF_1) {
            return n0 + i;
        }
    }
    return 0xFFFFFFFFu;
}

// 造一個合法 NC4 frame（cmd 0x1FFF 未註冊，dispatch 只會 debug log）。
static size_t selftest_frame(uint8_t *out, uint16_t dlen, uint8_t fill)
{
    out[0] = NC4_SOF_0;
    out[1] = NC4_SOF_1;
    out[2] = NC4_VERSION;
    out[3] = 0xFF;              // addr = broadcast (LE)
    out[4] = 0xFF;
    out[5] = 0xFF;              // cmd = 0x1FFF (LE)
    out[6] = 0x1F;
    out[7] = (uint8_t)(dlen & 0xFF);
    out[8] = (uint8_t)(dlen >> 8);
    memset(out + NC4_HDR_LEN, fill, dlen);
    const uint32_t crc = esp_rom_crc32_le(0, out + 2, NC4_HDR_LEN - 2 + dlen);
    memcpy(out + NC4_HDR_LEN + dlen, &crc, sizeof(crc));
    return (size_t)NC4_HDR_LEN + dlen + NC4_CRC_LEN;
}

bool nc4_parser_selftest(void)
{
    nc4_decoder_t *dec = nc4_decoder_create();
    if (dec == NULL) {
        return false;
    }
    nc4_parser_t *p = nc4_parser_create(dec, NULL, NULL, "selftest", 256);
    if (p == NULL) {
        nc4_decoder_destroy(dec);
        return false;
    }

    uint8_t a[256], c[256];
    const size_t na = selftest_frame(a, 180, 0xA5);   // total 193
    const size_t nc = selftest_frame(c, 170, 0x5A);   // total 183
    bool ok = (na <= sizeof(a)) && (nc <= sizeof(c));  // 兩個 frame 都放得落

    if (ok) {
        // 第一次餵 A 全幀 + C 的前 40 B：A 會被 dispatch，C 留在環尾。
        uint8_t feed[512];
        memcpy(feed, a, na);
        memcpy(feed + na, c, 40);
        ok = (nc4_parser_feed(p, feed, na + 40) == ESP_OK);

        // 第二次餵 C 剩下的 143 B：由環尾繞回開頭（跨環）。
        ok = ok && (nc4_parser_feed(p, c + 40, nc - 40) == ESP_OK);
    }

    uint32_t crc_err = 0, bad_hdr = 0;
    nc4_parser_errors(p, &crc_err, &bad_hdr);
    ok = ok && (crc_err == 0) && (bad_hdr == 0) && (p->n_max_ok == 180);

    nc4_parser_destroy(p);
    nc4_decoder_destroy(dec);
    return ok;
}

static bool parser_bench_one(bool ring, uint32_t frames, uint32_t payload,
                             uint32_t cap, uint32_t *us_out, uint32_t *n_out)
{
    nc4_decoder_t *dec = nc4_decoder_create();
    if (dec == NULL) {
        return false;
    }
    nc4_parser_t *p;
    if (ring) {
        p = nc4_parser_create(dec, NULL, NULL, "pbench", cap);
    } else {
        nc_buf_t *rb = nc_buf_create("pbench.lin", NC_BUF_SRAM, cap, 1,
                                     NC_BUF_F_STREAM | NC_BUF_F_RUNTIME);
        p = (rb != NULL) ? nc4_parser_create_buf(rb, dec, NULL, NULL, "pbench.lin") : NULL;
    }
    if (p == NULL) {
        nc4_decoder_destroy(dec);
        return false;
    }

    const uint32_t total = NC4_HDR_LEN + payload + NC4_CRC_LEN;
    uint8_t *frame = (uint8_t *)malloc(total);
    if (frame == NULL) {
        nc4_parser_destroy(p);
        nc4_decoder_destroy(dec);
        return false;
    }
    (void)selftest_frame(frame, (uint16_t)payload, 0x33);

    // 每個 frame 切三段餵入，讓 parser 跨 feed 累積、也讓線性版踩到壓實。
    const uint32_t c1 = payload / 3u + 1u;
    const uint32_t c2 = c1 * 2u;
    const int64_t t0 = esp_timer_get_time();
    for (uint32_t i = 0; i < frames; i++) {
        (void)nc4_parser_feed(p, frame, c1);
        (void)nc4_parser_feed(p, frame + c1, c2 - c1);
        (void)nc4_parser_feed(p, frame + c2, total - c2);
    }
    *us_out = (uint32_t)(esp_timer_get_time() - t0);
    *n_out = p->n_frames;

    free(frame);
    nc4_parser_destroy(p);
    nc4_decoder_destroy(dec);
    return *n_out == frames;
}

bool nc4_parser_bench(uint32_t frames, uint32_t payload,
                      uint32_t *ring_us, uint32_t *lin_us,
                      uint32_t *ring_n, uint32_t *lin_n)
{
    if (frames == 0 || payload == 0 || payload > NC4_MAX_PAYLOAD) {
        return false;
    }
    uint32_t rus = 0, lus = 0, rn = 0, ln = 0;
    const uint32_t cap = (uint32_t)NC4_MAX_FRAME;
    const bool ok_ring = parser_bench_one(true, frames, payload, cap, &rus, &rn);
    const bool ok_lin = parser_bench_one(false, frames, payload, cap, &lus, &ln);
    if (ring_us != NULL) {
        *ring_us = rus;
    }
    if (lin_us != NULL) {
        *lin_us = lus;
    }
    if (ring_n != NULL) {
        *ring_n = rn;
    }
    if (lin_n != NULL) {
        *lin_n = ln;
    }
    return ok_ring && ok_lin;
}

esp_err_t nc4_parser_feed(nc4_parser_t *parser, const uint8_t *data, size_t len)
{
    if (parser == NULL || data == NULL || parser->ring == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    // 空間唔夠（壓實之後都唔夠）→ 與舊版同語義：丟棄已緩衝的，回 NO_MEM。
    // nc_buf_space() 已經計入「壓實之後」的可用量。
    if (nc_buf_space(parser->ring) < len) {
        nc4_warn_throttled(parser->ctx.source, "rx 溢位，丟棄 %u bytes",
                           (unsigned)nc_buf_pending(parser->ring));
        nc_buf_skip(parser->ring, nc_buf_pending(parser->ring));
        return ESP_ERR_NO_MEM;
    }
    if (nc_buf_write(parser->ring, data, len) != len) {
        return ESP_ERR_NO_MEM;      // 上面已檢查空間，正常唔會發生
    }

    for (;;) {
        const uint8_t *p0 = NULL, *p1 = NULL;
        uint32_t n0 = 0, n1 = 0;
        const uint32_t pending = nc_buf_read_segments(parser->ring, &p0, &n0, &p1, &n1);
        if (pending < NC4_HDR_LEN) {
            return ESP_OK;
        }

        // 1. 找 SOF（最多兩段；線性 ring 的 n1 永遠 0）
        const uint32_t sof = parser_find_sof(p0, n0, p1, n1);
        if (sof == 0xFFFFFFFFu) {
            nc_buf_skip(parser->ring, pending);   // 冇 SOF：整段丟（與舊版一致）
            return ESP_OK;
        }
        if (sof != 0) {
            nc_buf_skip(parser->ring, sof);       // 丟掉 SOF 之前的垃圾
            continue;
        }

        // 2. 標頭：跨段就先抄 9 B 到細暫存
        uint8_t hdr[NC4_HDR_LEN];
        const uint8_t *hp;
        if (n0 >= NC4_HDR_LEN) {
            hp = p0;
        } else {
            memcpy(hdr, p0, n0);
            memcpy(hdr + n0, p1, NC4_HDR_LEN - n0);
            hp = hdr;
        }
        const uint8_t ver = hp[2];
        const uint16_t dlen = (uint16_t)(hp[7] | (hp[8] << 8));
        if (dlen > parser->n_max_dlen) {
            parser->n_max_dlen = dlen;
        }
        if (ver != NC4_VERSION || dlen > NC4_MAX_PAYLOAD) {
            parser->n_bad_hdr++;
            nc_buf_skip(parser->ring, 1);
            continue;
        }

        const size_t total = NC4_HDR_LEN + dlen + NC4_CRC_LEN;
        if (total > parser->cap) {
            parser->n_bad_hdr++;
            nc_buf_skip(parser->ring, 1);
            nc4_warn_throttled(parser->ctx.source, "幀過大（>%u B）", (unsigned)parser->cap);
            continue;
        }
        if (pending < total) {
            return ESP_OK;   // 等更多資料
        }

        // 3. frame 跨環？跨就只抄「這一幀」到 per-core 暫存；否則零複製。
        const uint8_t *base;
        if (n0 >= total) {
            base = p0;
        } else {
            uint8_t *sc = parser_scratch();
            const uint32_t first = (n0 < total) ? n0 : (uint32_t)total;
            memcpy(sc, p0, first);
            if (total > first) {
                memcpy(sc + first, p1, total - first);
            }
            base = sc;
        }

        // 4. CRC32（esp_rom_crc32_le(0,…) 與 MP 版 binascii.crc32(x,0) 等價）
        const uint32_t want = rd_u32le(base + NC4_HDR_LEN + dlen);
        const uint32_t got = esp_rom_crc32_le(0, base + 2, NC4_HDR_LEN - 2 + dlen);
        if (want != got) {
            parser->n_crc_err++;
            nc_buf_skip(parser->ring, 1);
            continue;
        }

        if (dlen > parser->n_max_ok) {
            parser->n_max_ok = dlen;
        }
        parser->n_frames++;
        parser_dispatch(parser, base, dlen);
        nc_buf_skip(parser->ring, (uint32_t)total);
    }
}
