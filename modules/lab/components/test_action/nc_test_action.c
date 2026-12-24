// 測試指令（dev bench / hub bench / tx bench / bus stats / net tune / bench 域）。
// 由 main.c 搬出：正式映像唔編譯（NC_ENABLE_TESTS=OFF 時 component 唔存在）。
#include "sdkconfig.h"
#include "nc_test_action.h"
#include "nc_action.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_cache.h"
#include "soc/soc_caps.h"
#if CONFIG_NETCORE_WIFI
#include "esp_rom_crc.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_now.h"
#include "esp_wifi.h"
#endif
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "nvs.h"
#include "lwip/sockets.h"
#include <errno.h>
#include <fcntl.h>

// ESP-NOW 要有**真實 radio**：P4 的 Wi-Fi 在外掛協處理器（esp_hosted），
// host 側冇 esp_now 符號。所以用 SOC_WIFI_SUPPORTED，唔可以只看 CONFIG_NETCORE_WIFI。
#if CONFIG_NETCORE_WIFI && SOC_WIFI_SUPPORTED
#define NC_HAVE_ESPNOW 1
#else
#define NC_HAVE_ESPNOW 0
#endif

#include "nc4_bus.h"
#include "nc4.h"
#include "nc_drv_usb.h"
#include "nc_drv_sd.h"
#include "ff.h"            // SD bench 繞過 VFS 的 FATFS 對照（f_open／f_mkfs）
#include "nc4_link.h"
#include "nc_hw.h"
#include "nc_pwm_drv.h"
#if CONFIG_NETCORE_PIXEL
#include "nc_render.h"
#include "nc_px_asset.h"
#include "nc_px_engine.h"
#include "nc_px_program.h"
#include "nc_px_layout.h"
#include "nc_px_show.h"
#include "nc_pixel_effects.h"
#include "nc_mod.h"
#include "nc_plugin.h"
#include "nc_px_registry.h"
#endif
#include "nc_uart_drv.h"
#include "nc_buf.h"
#include "nc_hub.h"
#include "nc_task.h"   // nc_task_beat：decode0 7.876 起的 TWDT 要定時餵

static const char *TAG = "test_action";

#define NC4_CMD_DEV_BENCH  0xF001
#define NC4_CMD_DEV_RSP    0xF002
#define NC4_CMD_HUB_BENCH  0xF003
#define NC4_CMD_HUB_RSP    0xF004
#define NC4_CMD_NET_TUNE   0xF00A
#define NC4_CMD_BUS_STATS  0xF008
#define NC4_CMD_BUS_RSP    0xF009
#define NC4_CMD_TX_BENCH   0xF007
#define NC4_CMD_BENCH_READY   0x1811
#define NC4_CMD_BENCH_DATA    0x1812
#define NC4_CMD_BENCH_RESULT  0x1813
#define NC4_CMD_BENCH_REPORT  0x1814
// SD bench（0xF012–0xF019，2026-11-30 由 main 搬入；卡／VFS 由 production sd_boot 建立）
#define NC4_CMD_SD_BENCH      0xF012
#define NC4_CMD_SD_RESULT     0xF013
#define NC4_CMD_SD_READ       0xF014
#define NC4_CMD_SD_RAW_WB     0xF015
#define NC4_CMD_SD_FORMAT     0xF016
#define NC4_CMD_SD_RD_SWEEP   0xF017
#define NC4_CMD_SD_WR_SWEEP   0xF018
#define NC4_CMD_SD_STAGE      0xF019

static nc_test_action_hooks_t s_hooks;

static const nc_test_action_hooks_t *hooks(void)
{
    return (s_hooks.rx_counter != NULL) ? &s_hooks : nc4_diag_hooks();
}

// 回覆幀由 **decoder** 持有（PSRAM），唔再放任務棧。
// 之前這裡是 `uint8_t frame[2,615]` 的 by-value struct：每個測試指令的回覆
// 都要在 decode 任務的 4 KB 棧上佔 2.6 KB。實測代價：
//   decode0 的 HWM 由 2,580 → 364（單一條 0xF00C），洪水時只剩 124 B。
// 7.19 已經把 main.c 的回覆幀搬到 decoder，這裡是漏掉的一處。
typedef struct {
    nc4_ctx_t *ctx;
    uint16_t cmd;
    uint8_t *frame;      // → nc4_decoder_reply_buf()，不在棧上
} nc4_reply_t;

static uint32_t s_bench_ok;

// 回傳可寫的 JSON 區（容量 NC4_REPLY_JSON_MAX + 1，已清空）
static char *reply_open(nc4_reply_t *r, nc4_ctx_t *ctx, uint16_t cmd)
{
    r->ctx = ctx;
    r->cmd = cmd;
    r->frame = nc4_decoder_reply_buf(ctx->decoder);
    if (r->frame == NULL) {
        return NULL;      // decoder 建立時已配置好，正常唔會發生
    }
    char *json = (char *)r->frame + NC4_HDR_LEN + 2;
    json[0] = '\0';
    return json;
}

static void reply_send(nc4_reply_t *r, size_t len)
{
    if (r->ctx == NULL || r->ctx->send == NULL || r->frame == NULL) {
        return;
    }
    if (len > NC4_REPLY_JSON_MAX) {
        // 與 main.c 同一條規則：超限回合法錯誤物件，唔好靜默截斷（見 tx-path-design §7）。
        const size_t need = len;
        char *json = (char *)r->frame + NC4_HDR_LEN + 2;
        len = (size_t)snprintf(json, NC4_REPLY_JSON_MAX + 1,
                               "{\"err\":\"reply_too_big\",\"need\":%u,\"cap\":%u}",
                               (unsigned)need, (unsigned)NC4_REPLY_JSON_MAX);
        ESP_LOGW(TAG, "[%s] 回覆超限（cmd 0x%04X）：需要 %u B > 上限 %u → 回錯誤物件",
                 r->ctx->source, (unsigned)r->cmd, (unsigned)need,
                 (unsigned)NC4_REPLY_JSON_MAX);
    }
    uint8_t *data = r->frame + NC4_HDR_LEN;   // DATA 區：2B 長度前綴 + JSON
    data[0] = (uint8_t)len;
    data[1] = (uint8_t)(len >> 8);
    // 用 NC4_REPLY_FRAME_MAX，唔可以用 sizeof(r->frame)：frame 由陣列改成指標之後
    // sizeof 只剩 4/8 B → pack_into 直接回 -1 → 回覆靜靜消失（實測：0xF00C/0xF00E 全部冇回）。
    const int total = nc4_pack_into(r->frame, NC4_REPLY_FRAME_MAX, r->cmd,
                                    nc4_reply_addr(r->ctx), data, 2 + len);
    if (total > 0) {
        r->ctx->send(r->ctx->send_arg, r->frame, (size_t)total);
    }
}

static void reply_json(nc4_ctx_t *ctx, uint16_t cmd, const char *json)
{
    if (ctx->send == NULL) {
        return;
    }
    nc4_reply_t r;
    char *dst = reply_open(&r, ctx, cmd);
    if (dst == NULL) {
        return;
    }
    size_t n = strlen(json);
    if (n > NC4_REPLY_JSON_MAX) {
        reply_send(&r, n);      // 由 reply_send 換成合法錯誤物件（唔截斷、唔越界）
        return;
    }
    memcpy(dst, json, n);
    reply_send(&r, n);
}

static void jappend(char *buf, size_t cap, size_t *off, const char *fmt, ...)
{
    if (*off >= cap) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf + *off, cap - *off, fmt, ap);
    va_end(ap);
    if (n > 0) {
        *off += (size_t)n;
        if (*off >= cap) {
            *off = cap - 1;
        }
    }
}

typedef size_t (*nc_json_fn)(char *buf, size_t cap);

static void jchain(char *buf, size_t cap, size_t *off, nc_json_fn fn)
{
    if (*off >= cap) {
        return;
    }
    *off += fn(buf + *off, cap - *off);
    if (*off >= cap) {
        *off = cap - 1;
    }
}


static void bench_report(nc4_ctx_t *ctx)
{
    uint8_t p[4] = {
        (uint8_t)s_bench_ok, (uint8_t)(s_bench_ok >> 8),
        (uint8_t)(s_bench_ok >> 16), (uint8_t)(s_bench_ok >> 24),
    };
    if (ctx->send != NULL) {
        uint8_t frame[NC4_HDR_LEN + 4 + NC4_CRC_LEN];
        int total = nc4_pack_into(frame, sizeof(frame), NC4_CMD_BENCH_REPORT,
                                  nc4_reply_addr(ctx), p, sizeof(p));
        if (total > 0) {
            ctx->send(ctx->send_arg, frame, (size_t)total);
        }
    }
}

static void __attribute__((unused)) on_bench_ready(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    s_bench_ok = 0;
    bench_report(ctx);
}

static void __attribute__((unused)) on_bench_data(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)ctx;
    (void)f;
    s_bench_ok++;   // CRC 已在 parser 驗過；到這裡就是「收到一包合法資料」
}

static void __attribute__((unused)) on_bench_result(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    bench_report(ctx);
    s_bench_ok = 0;
}

// ── 0xF001 專屬測試：解碼 / 組包（純 CPU）──
static void __attribute__((unused)) on_dev_bench(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    uint16_t size = 8192, iters = 100;
    uint8_t mode = 0;
    if (f->len >= 4) {
        size = (uint16_t)(f->data[0] | (f->data[1] << 8));
        iters = (uint16_t)(f->data[2] | (f->data[3] << 8));
    }
    if (f->len >= 5) {
        mode = f->data[4];
    }
    if (size < 16) {
        size = 16;
    }
    if (size > NC4_MAX_PAYLOAD) {
        size = NC4_MAX_PAYLOAD;
    }
    if (iters == 0) {
        iters = 1;
    }
    // 舊工具可能還在送 mode 2/3/4；明確報錯，不要靜默當成 decode 回一份假數字
    if (mode > 1) {
        reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"mode\"}");
        return;
    }

    const size_t total = NC4_HDR_LEN + (size_t)size + NC4_CRC_LEN;
    uint8_t *frame = malloc(total);
    uint8_t *payload = malloc(size);
    nc4_decoder_t *dec = nc4_decoder_create();
    nc4_parser_t *parser = NULL;
    if (frame == NULL || payload == NULL || dec == NULL) {
        free(frame);
        free(payload);
        nc4_decoder_destroy(dec);
        reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"oom\"}");
        return;
    }
    memset(payload, 0xA5, size);

    int64_t t0 = 0, dt = 0;
    char json[192];

    if (mode == 1) {
        nc4_pack_into(frame, total, 0x7FFE, NC4_ADDR_BROADCAST, payload, size);
        t0 = esp_timer_get_time();
        for (uint32_t i = 0; i < iters; i++) {
            nc4_pack_into(frame, total, 0x7FFE, NC4_ADDR_BROADCAST, payload, size);
        }
    } else {
        parser = nc4_parser_create(dec, NULL, NULL, "DEV", NC4_MAX_FRAME);
        if (parser == NULL) {
            free(payload);
            free(frame);
            nc4_decoder_destroy(dec);
            reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"parser\"}");
            return;
        }
        nc4_pack_into(frame, total, 0x7FFE, NC4_ADDR_BROADCAST, payload, size);
        nc4_parser_feed(parser, frame, total);
        t0 = esp_timer_get_time();
        for (uint32_t i = 0; i < iters; i++) {
            nc4_parser_feed(parser, frame, total);
        }
    }
    dt = esp_timer_get_time() - t0;

    const double mbps = (dt > 0) ? ((double)total * (double)iters / (double)dt) : 0.0;
    snprintf(json, sizeof(json),
             "{\"mode\":\"%s\",\"size\":%u,\"iters\":%u,"
             "\"us_per_frame\":%.1f,\"mb_s\":%.2f}",
             mode == 1 ? "pack" : "decode",
             (unsigned)size, (unsigned)iters, (double)dt / (double)iters, mbps);
    reply_json(ctx, NC4_CMD_DEV_RSP, json);

    nc4_parser_destroy(parser);
    nc4_decoder_destroy(dec);
    free(payload);
    free(frame);
}

// ── 0xF003 雙核 hub 交換量測 ──
// 結束原因（回報用）：看出「read=0」到底是哪一邊沒動
#define HUB_EXIT_NONE    0
#define HUB_EXIT_DONE    1
#define HUB_EXIT_EXPIRED 2
#define HUB_EXIT_NO_START 3

typedef struct {
    nc_hub_t *hub;
    uint32_t iters;
    volatile bool start;        // 閘門：handler 記完 t0 才放行
    volatile int64_t deadline_us;   // 硬性截止：任何等待都不准超過這個時間
    volatile bool writer_done;
    volatile uint32_t torn;
    volatile uint32_t read_count;
    // 診斷計數：read=0 時要能分辨「沒排到」「沒空位」「根本沒跑」
    volatile uint32_t w_commit;     // writer 成功 commit 的次數
    volatile uint32_t w_full;       // write_begin 拿不到空位的次數
    volatile uint32_t r_null;       // read_begin 拿不到 READY 的次數
    volatile uint8_t w_exit;
    volatile uint8_t r_exit;
} hub_bench_t;

// 先自旋一小段（量真實速度），太久才讓一次（餵 watchdog、避免餓死 IDLE）
static void hub_bench_backoff(uint32_t *spins)
{
    if (++(*spins) < 400) {
        return;
    }
    *spins = 0;
    vTaskDelay(1);
}

static bool hub_bench_expired(const hub_bench_t *b)
{
    return esp_timer_get_time() > b->deadline_us;
}

static void hub_bench_writer(void *arg)
{
    hub_bench_t *b = arg;
    while (!b->start) {
        if (hub_bench_expired(b)) {
            b->w_exit = HUB_EXIT_NO_START;   // 這條就是 P4 版 read=0 的指紋
            b->writer_done = true;
            vTaskDelete(NULL);
            return;
        }
        vTaskDelay(1);          // 不用 taskYIELD：要讓 IDLE / watchdog 跑得到
    }
    uint32_t spins = 0;
    for (uint32_t i = 1; i <= b->iters; i++) {
        uint8_t *p = NULL;
        while ((p = nc_hub_write_begin(b->hub)) == NULL) {
            b->w_full++;
            if (hub_bench_expired(b)) {
                b->w_exit = HUB_EXIT_EXPIRED;
                b->writer_done = true;
                vTaskDelete(NULL);
                return;
            }
            hub_bench_backoff(&spins);
        }
        memcpy(p, &i, sizeof(i));
        memset(p + sizeof(i), (uint8_t)i, nc_hub_slot_size(b->hub) - sizeof(i));
        nc_hub_write_commit(b->hub);
        b->w_commit++;
    }
    b->w_exit = HUB_EXIT_DONE;
    b->writer_done = true;
    vTaskDelete(NULL);
}

static void hub_bench_reader(void *arg)
{
    hub_bench_t *b = arg;
    while (!b->start) {
        if (hub_bench_expired(b)) {
            b->r_exit = HUB_EXIT_NO_START;
            vTaskDelete(NULL);
            return;
        }
        vTaskDelay(1);
    }
    uint32_t spins = 0;
    for (;;) {
        uint8_t *p = nc_hub_read_begin(b->hub);
        if (p == NULL) {
            b->r_null++;
            if (b->writer_done && !nc_hub_dirty(b->hub)) {
                b->r_exit = HUB_EXIT_DONE;
                break;
            }
            if (hub_bench_expired(b)) {
                b->r_exit = HUB_EXIT_EXPIRED;
                break;
            }
            hub_bench_backoff(&spins);
            continue;
        }
        uint32_t v = 0;
        memcpy(&v, p, sizeof(v));
        const size_t sz = nc_hub_slot_size(b->hub);
        for (size_t k = sizeof(v); k < sz; k++) {
            if (p[k] != (uint8_t)v) {
                b->torn++;
                break;
            }
        }
        nc_hub_read_end(b->hub);
        b->read_count++;
    }
    vTaskDelete(NULL);
}

static void __attribute__((unused)) on_hub_bench(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    uint32_t iters = 20000;
    if (f->len >= 4) {
        iters = (uint32_t)f->data[0] | ((uint32_t)f->data[1] << 8) |
                ((uint32_t)f->data[2] << 16) | ((uint32_t)f->data[3] << 24);
    }
    if (iters < 1000) {
        iters = 1000;
    }
    if (iters > 200000) {
        iters = 200000;
    }

    // hub 建一次就好：每次重配會漏 1 KB，而且 registry 只有 8 格
    static nc_hub_t *s_bench_hub;
    if (s_bench_hub == NULL) {
        s_bench_hub = nc_hub_create("bench", 64, 16, NC_HUB_SRAM, 32);
    }
    if (s_bench_hub == NULL) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"hub\"}");
        return;
    }
    // 上一輪若在逾時處收手，slot 可能停在 READY：先清乾淨再量
    while (nc_hub_read_begin(s_bench_hub) != NULL) {
        nc_hub_read_end(s_bench_hub);
    }

    static hub_bench_t b;
    memset((void *)&b, 0, sizeof(b));
    b.iters = iters;
    b.hub = s_bench_hub;
    // mode bit0 = 舊版順序（先開 task 才寫 deadline）：拿來重現 read=0 的競爭
    const uint8_t mode = (f->len >= 5) ? f->data[4] : 0;

    // ★ 期限必須在「開 task 之前」就寫好：
    //   新 task 可能立刻在另一個核心跑起來（P4 就是這樣），
    //   若此時 deadline_us 還是 0，它會判定「已逾時」直接結束，
    //   於是 writer 一格都沒寫、reader 空轉 3 秒 → read=0。
    if (!(mode & 1)) {
        b.deadline_us = esp_timer_get_time() + 3 * 1000 * 1000;
    }

    TaskHandle_t wr = NULL, rd = NULL;
    xTaskCreatePinnedToCore(hub_bench_writer, "hub_w", 4096, &b, 1, &wr, 1);
    xTaskCreatePinnedToCore(hub_bench_reader, "hub_r", 4096, &b, 1, &rd, 0);
    if (wr == NULL || rd == NULL) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"task\"}");
        return;
    }
    if (mode & 1) {
        b.deadline_us = esp_timer_get_time() + 3 * 1000 * 1000;   // 重現用：太晚
    }

    const int64_t t0 = esp_timer_get_time();
    b.start = true;                 // 放行，開始計時
    while (b.read_count < iters) {
        vTaskDelay(pdMS_TO_TICKS(1));
        if (esp_timer_get_time() - t0 > 3 * 1000 * 1000) {
            break;
        }
        if (b.writer_done && !nc_hub_dirty(s_bench_hub) &&
            b.r_exit != HUB_EXIT_NONE) {
            break;                  // 兩邊都收手了，不用等滿 3 秒
        }
    }
    const int64_t dt = esp_timer_get_time() - t0;

    char json[256];
    snprintf(json, sizeof(json),
             "{\"iters\":%u,\"read\":%u,\"us\":%lld,\"per_sec\":%.0f,\"torn\":%u,"
             "\"w\":%u,\"w_full\":%u,\"r_null\":%u,\"exit\":[%u,%u],\"late\":%u}",
             (unsigned)iters, (unsigned)b.read_count, (long long)dt,
             dt > 0 ? (double)b.read_count * 1e6 / (double)dt : 0.0,
             (unsigned)b.torn, (unsigned)b.w_commit,
             (unsigned)b.w_full, (unsigned)b.r_null,
             (unsigned)b.w_exit, (unsigned)b.r_exit, (unsigned)(mode & 1));
    ESP_LOGW(TAG, "HUB_BENCH %s", json);
    reply_json(ctx, NC4_CMD_HUB_RSP, json);
}

// ── 0xF00B / 0xF00C：UART 迴路自測（IO7↔IO8 短接）──
// 唔喺 handler 裡面等回覆：handler 揸住 decoder mutex，等 decode1 處理就係自己等自己。
#define NC4_CMD_UART_LOOP  0xF00B
#define NC4_CMD_LOOP_STAT  0xF00C
#define NC4_CMD_LOOP_PING  0xF0FE
#define UART_LOOP_PORT     UART_NUM_1

static volatile uint32_t s_loop_rx;

static void __attribute__((unused)) on_loop_ping(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)ctx;
    (void)f;
    __atomic_add_fetch(&s_loop_rx, 1, __ATOMIC_RELAXED);
}

static void __attribute__((unused)) on_uart_loop(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    uint16_t frames = 50, size = 32;
    if (f->len >= 2) frames = (uint16_t)(f->data[0] | (f->data[1] << 8));
    if (f->len >= 4) size = (uint16_t)(f->data[2] | (f->data[3] << 8));
    if (size < 16) size = 16;
    if (size > 256) size = 256;
    if (frames == 0) frames = 1;

    // 這兩個陣列以前在 decode0 的 4 KB 棧上：525 B ＋ uart_write_bytes/wait_tx_done
    // 的呼叫深度直接把棧打爆（實測：每次 0xF00B 都撞 stack canary → 整塊板重啟）。
    // handler 由 decoder lock 序列化，所以 static 是安全的。
    static uint8_t payload[256];
    static uint8_t frame[NC4_HDR_LEN + 256 + NC4_CRC_LEN];
    memset(payload, 0xA5, sizeof(payload));
    const int total = nc4_pack_into(frame, sizeof(frame), NC4_CMD_LOOP_PING,
                                    NC4_ADDR_BROADCAST, payload, size);
    if (total <= 0) { reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"pack\"}"); return; }
    __atomic_store_n(&s_loop_rx, 0, __ATOMIC_RELAXED);
    for (uint16_t i = 0; i < frames; i++) {
        uart_write_bytes(UART_LOOP_PORT, (const char *)frame, total);
    }
    uart_wait_tx_done(UART_LOOP_PORT, pdMS_TO_TICKS(1000));
    char json[96];
    snprintf(json, sizeof(json), "{\"sent\":%u,\"frame\":%d}", frames, total);
    reply_json(ctx, NC4_CMD_HUB_RSP, json);
}

// ── 0xF00E UART_STREAM：由**獨立 task** 灌 UART（唔揸 decoder 鎖）──
//
// 為什麼要獨立 task：handler 執行時揸住 decoder 的鎖，而 decode0/decode1 共用
// 同一個 decoder —— 寫入期間 decode1 根本冇辦法 dispatch，插槽一滿 producer 就停，
// UART driver 的 RX ring 跟著溢位，看起來像「UART 掉幀」。
// 實測（0xF00B 從 handler 寫 200 幀 × 77 B）：rx 只有 62/200，還等滿 20 秒 timeout。
// 真實的 UART 對端不會揸住我們的鎖，所以量吞吐一定要用這支。
#define NC4_CMD_UART_STREAM 0xF00E
#define UART_STREAM_PORT    UART_NUM_1

static volatile uint32_t s_stream_sent;

static void uart_stream_task(void *arg)
{
    const uint32_t v = (uint32_t)(uintptr_t)arg;
    const uint16_t frames = (uint16_t)(v & 0xFFFF);
    const uint16_t size = (uint16_t)((v >> 16) & 0xFFFF);
    static uint8_t payload[256];
    static uint8_t frame[NC4_HDR_LEN + 256 + NC4_CRC_LEN];
    memset(payload, 0x5A, size);
    const int total = nc4_pack_into(frame, sizeof(frame), NC4_CMD_LOOP_PING,
                                    NC4_ADDR_BROADCAST, payload, size);
    if (total <= 0) {
        __atomic_store_n(&s_stream_sent, 0xFFFFFFFFu, __ATOMIC_RELAXED);
        vTaskDelete(NULL);
        return;
    }
    __atomic_store_n(&s_loop_rx, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&s_stream_sent, 0, __ATOMIC_RELAXED);
    for (uint16_t i = 0; i < frames; i++) {
        const int w = uart_write_bytes(UART_STREAM_PORT, (const char *)frame, total);
        if (w != total) {
            break;
        }
        __atomic_add_fetch(&s_stream_sent, 1, __ATOMIC_RELAXED);
    }
    uart_wait_tx_done(UART_STREAM_PORT, pdMS_TO_TICKS(2000));
    vTaskDelete(NULL);
}

static void __attribute__((unused)) on_uart_stream(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    uint16_t frames = 200, size = 64;
    if (f->len >= 2) frames = (uint16_t)(f->data[0] | (f->data[1] << 8));
    if (f->len >= 4) size = (uint16_t)(f->data[2] | (f->data[3] << 8));
    if (size < 16) size = 16;
    if (size > 256) size = 256;
    if (frames == 0) frames = 1;
    const uint32_t arg = ((uint32_t)size << 16) | frames;
    if (xTaskCreatePinnedToCore(uart_stream_task, "u_stream", 2560,
                                (void *)(uintptr_t)arg, 3, NULL, 1) != pdPASS) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"task\"}");
        return;
    }
    char json[64];
    snprintf(json, sizeof(json), "{\"started\":1,\"frames\":%u,\"size\":%u}",
             frames, size);
    reply_json(ctx, NC4_CMD_HUB_RSP, json);
}

// ── 0xF00F UART_INJECT：把任意 NC4 幀寫入 UART（IO7→IO8 迴路 → decode1 執行）──
//
// 用途：**驗證雙核並行**。注入一條「慢指令」（例如 0xF001 DEV_BENCH）之後，
// core1 的 decode 會被那個 handler 佔住；同時量 core0 的 CDC RTT，就知道兩個核
// 是不是真的各跑各的（每核一個 decoder 之前，shared lock 會讓 core0 一起等）。
#define NC4_CMD_UART_INJECT 0xF00F
#define UART_INJECT_PORT    UART_NUM_1

static void __attribute__((unused)) on_uart_inject(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (f->len < 1) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"args\"}");
        return;
    }
    // 一次寫整段；UART TX 環 1 KB，超過會阻塞到排空（測試用，可接受）
    const int w = uart_write_bytes(UART_INJECT_PORT, (const char *)f->data, f->len);
    char json[64];
    snprintf(json, sizeof(json), "{\"wrote\":%d}", w);
    reply_json(ctx, NC4_CMD_HUB_RSP, json);
}

static void __attribute__((unused)) on_loop_stat(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    char json[96];
    snprintf(json, sizeof(json), "{\"rx\":%u,\"sent\":%u}",
             (unsigned)__atomic_load_n(&s_loop_rx, __ATOMIC_RELAXED),
             (unsigned)__atomic_load_n(&s_stream_sent, __ATOMIC_RELAXED));
    reply_json(ctx, NC4_CMD_HUB_RSP, json);
}

// ── 0xF008 匯流排統計（證明 copy 有沒有真的消失）──
static void __attribute__((unused)) on_bus_stats(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (f->len >= 1 && f->data[0] != 0) {
        nc4_bus_stats_reset();
        if (hooks() != NULL) { hooks()->reset_rx(); }
    }
    static const nc_test_action_hooks_t s_no_hooks;
    const nc_test_action_hooks_t *h = hooks();
    if (h == NULL) {
        h = &s_no_hooks;
    }
    nc4_reply_t r;
    char *json = reply_open(&r, ctx, NC4_CMD_BUS_RSP);
    const size_t cap = NC4_REPLY_JSON_MAX + 1;
    size_t off = 0;
    jappend(json, cap, &off, "{\"bus\":");
    jchain(json, cap, &off, nc4_bus_stats_json);
    jappend(json, cap, &off,
            ",\"resync\":%u,\"rx\":{\"f\":%u,\"hub_full\":%u,"
            "\"sel\":%u,\"sel_to\":%u,\"us\":%llu}}",
            (unsigned)h->rx_counter(0), (unsigned)h->rx_counter(1), (unsigned)h->rx_counter(2),
            (unsigned)h->rx_counter(3), (unsigned)h->rx_counter(4),
            (unsigned long long)h->rx_fill_us());
    reply_send(&r, off);
}


// 0xF00A：改 rx_split / rx_core / frame_align（寫 NVS，下次開機生效）
static void __attribute__((unused)) on_net_tune(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (f->len < 2) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"args\"}");
        return;
    }
    nvs_handle_t h;
    if (nvs_open("net", NVS_READWRITE, &h) != ESP_OK) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"nvs open\"}");
        return;
    }
    // rx_split / rx_core 已刪：核心歸屬只有 router 一個來源。
    const uint8_t frame = (f->len >= 3) ? (f->data[2] ? 1 : 0) : ((hooks() != NULL && hooks()->frame_align()) ? 1 : 0);
    const esp_err_t e1 = nvs_set_u8(h, "frame_align", frame);
    const esp_err_t e2 = nvs_commit(h);
    nvs_close(h);
    char json[128];
    if (e1 != ESP_OK || e2 != ESP_OK) {
        snprintf(json, sizeof(json),
                 "{\"err\":\"nvs write\",\"set\":\"%s\",\"commit\":\"%s\"}",
                 esp_err_to_name(e1), esp_err_to_name(e2));
        reply_json(ctx, NC4_CMD_HUB_RSP, json);
        return;
    }
    snprintf(json, sizeof(json),
             "{\"frame_align\":%u,\"next_boot\":1}", (unsigned)frame);
    reply_json(ctx, NC4_CMD_HUB_RSP, json);
}

// ── 0xF007 NC4 上傳（打包 + 送出）量測 ──
// frames(u32) size(u16) mode(u8) → 0xF004
//   mode 0 = 同核：同一個 task 逐幀 pack，pack 完立刻 send（單核）
//   mode 1 = 分核：core1 的 packer 打包進插槽，decode task（core0）只負責 send
#define NC4_CMD_TX_BENCH 0xF007

typedef struct {
    nc_hub_t *hub;
    uint32_t frames;
    uint32_t packed;
    size_t size;
    size_t total;
    volatile bool done;
    volatile uint8_t exit;        // 1=完成 2=逾時
    volatile int64_t deadline_us;
} tx_bench_t;

// 8 KB 填充內容由 PSRAM 出（第一次量測才配，之後重用）。
// 以前係 static uint8_t payload[8192]：一個測試指令用唔到，卻長期佔住 SRAM。
static uint8_t *s_tx_payload;

static void tx_bench_packer(void *arg)
{
    tx_bench_t *b = arg;
    uint8_t *payload = s_tx_payload;
    if (payload == NULL) {                 // 呼叫端已擋；這裡再保險一次
        b->exit = 3;
        b->done = true;
        vTaskDelete(NULL);
        return;
    }
    uint32_t spins = 0;
    for (uint32_t i = 0; i < b->frames; i++) {
        uint8_t *p = nc_hub_write_begin(b->hub);
        while (p == NULL) {
            if (esp_timer_get_time() > b->deadline_us) {
                b->exit = 2;
                b->done = true;
                vTaskDelete(NULL);
                return;
            }
            hub_bench_backoff(&spins);
            p = nc_hub_write_begin(b->hub);
        }
        nc4_pack_into(p, b->total, NC4_CMD_BENCH_DATA, NC4_ADDR_BROADCAST, payload, b->size);
        nc_hub_write_commit(b->hub);
        b->packed++;
    }
    b->exit = 1;
    b->done = true;
    vTaskDelete(NULL);
}

static void __attribute__((unused)) on_tx_bench(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    uint32_t frames = 2000;
    uint16_t size = 8192;
    uint8_t mode = 0;
    if (f->len >= 4) {
        frames = (uint32_t)f->data[0] | ((uint32_t)f->data[1] << 8) |
                 ((uint32_t)f->data[2] << 16) | ((uint32_t)f->data[3] << 24);
    }
    if (f->len >= 6) {
        size = (uint16_t)(f->data[4] | (f->data[5] << 8));
    }
    if (f->len >= 7) {
        mode = f->data[6];
    }
    if (frames < 10) {
        frames = 10;
    }
    if (frames > 200000) {
        frames = 200000;
    }
    if (size < 16) {
        size = 16;
    }
    if (size > NC4_MAX_PAYLOAD) {
        size = NC4_MAX_PAYLOAD;
    }
    if (ctx->send == NULL) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"no send\"}");
        return;
    }
    const size_t total = NC4_HDR_LEN + (size_t)size + NC4_CRC_LEN;

    uint32_t sent = 0, packed = 0;
    int64_t dt = 0;

    if (mode == 0) {
        uint8_t *buf = malloc(total);
        uint8_t *payload = malloc(size);
        if (buf == NULL || payload == NULL) {
            free(buf);
            free(payload);
            reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"oom\"}");
            return;
        }
        memset(payload, 0xA5, size);
        const int64_t t0 = esp_timer_get_time();
        for (uint32_t i = 0; i < frames; i++) {
            nc4_pack_into(buf, total, NC4_CMD_BENCH_DATA, NC4_ADDR_BROADCAST, payload, size);
            if (ctx->send(ctx->send_arg, buf, total) < 0) {
                break;
            }
            sent++;
        }
        dt = esp_timer_get_time() - t0;
        packed = sent;
        free(buf);
        free(payload);
    } else {
        static nc_hub_t *s_tx_hub;
        if (s_tx_hub == NULL) {
            s_tx_hub = nc_hub_create("txbench", NC4_MAX_FRAME, 8, NC_HUB_SRAM, 32);
        }
        if (s_tx_hub == NULL) {
            reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"hub\"}");
            return;
        }
        while (nc_hub_read_begin(s_tx_hub) != NULL) {
            nc_hub_read_end(s_tx_hub);      // 上一輪的殘格
        }

        static tx_bench_t b;
        memset((void *)&b, 0, sizeof(b));
        b.hub = s_tx_hub;
        b.frames = frames;
        b.size = size;
        b.total = total;
        b.deadline_us = esp_timer_get_time() + 10 * 1000 * 1000;
        if (s_tx_payload == NULL) {
            s_tx_payload = heap_caps_malloc(NC4_MAX_PAYLOAD, MALLOC_CAP_SPIRAM);
            if (s_tx_payload == NULL) {
                s_tx_payload = malloc(NC4_MAX_PAYLOAD);   // 冇 PSRAM 就照舊
            }
            if (s_tx_payload != NULL) {
                memset(s_tx_payload, 0xA5, NC4_MAX_PAYLOAD);
            }
        }
        if (s_tx_payload == NULL) {
            reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"oom\"}");
            return;
        }
        TaskHandle_t pk = NULL;
        xTaskCreatePinnedToCore(tx_bench_packer, "tx_pack", 4096, &b, 2, &pk, 1);
        if (pk == NULL) {
            reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"task\"}");
            return;
        }
        uint32_t spins = 0;
        const int64_t t0 = esp_timer_get_time();
        for (;;) {
            uint8_t *p = nc_hub_read_begin(s_tx_hub);
            if (p != NULL) {
                int r = ctx->send(ctx->send_arg, p, total);
                nc_hub_read_end(s_tx_hub);
                if (r < 0) {
                    break;
                }
                sent++;
                continue;
            }
            if (b.done && !nc_hub_dirty(s_tx_hub)) {
                break;
            }
            if (esp_timer_get_time() > b.deadline_us) {
                break;
            }
            hub_bench_backoff(&spins);
        }
        dt = esp_timer_get_time() - t0;
        packed = b.packed;
    }

    char json[224];
    snprintf(json, sizeof(json),
             "{\"mode\":\"%s\",\"frames\":%u,\"sent\":%u,\"packed\":%u,\"size\":%u,"
             "\"us\":%lld,\"mb_s\":%.2f}",
             mode ? "split" : "same", (unsigned)frames, (unsigned)sent, (unsigned)packed,
             (unsigned)size, (long long)dt,
             dt > 0 ? (double)sent * (double)total / (double)dt : 0.0);
    ESP_LOGW(TAG, "TX_BENCH %s", json);
    reply_json(ctx, NC4_CMD_HUB_RSP, json);
}

// ── 0xF01A BIG_REPLY：驗「回覆超限不再靜默截斷」（tx-path-design §7 的 6.1）──
//
// payload = u16 n（預設 3000，1..4096）。回一條長度 n 的字串：
//   n ≤ 2,600 → 正常（但內容係 'x'，不是 JSON —— 這支只為驗超限那條路）
//   n > 2,600 → 應該收到 {"err":"reply_too_big","need":n,"cap":2600}
// 以前會回半截 JSON，主機 parse 失敗之餘，完全唔知係「截斷」。
#define NC4_CMD_BIG_REPLY  0xF01A

static void __attribute__((unused)) on_big_reply(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    uint16_t n = 3000;
    if (f->len >= 2) {
        n = (uint16_t)(f->data[0] | (f->data[1] << 8));
    }
    if (n < 1) {
        n = 1;
    }
    if (n > 4096) {
        n = 4096;
    }
    static char s_big[4097];
    memset(s_big, 'x', n);
    s_big[n] = '\0';
    reply_json(ctx, NC4_CMD_HUB_RSP, s_big);
}

// ── 0xF01B FWD：把一格整幀交給指定 link（驗 nc4_link_send ＋ UART TX）──
//
// payload = [u16 name_len][name][NC4 幀 bytes]
// 回 {"link":…,"len":…,"err":…,"frames":…,"bytes":…,"drops":…}
// 用途：唔使改 config 也可以量「轉寄一幀要幾久、UART 收唔收得到」
//（配合 0xF00C 看 UART 迴路的 rx 計數）。
#define NC4_CMD_LINK_FWD   0xF01B

static void __attribute__((unused)) on_link_fwd(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (f->len < 4) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"args\"}");
        return;
    }
    const uint16_t nlen = (uint16_t)(f->data[0] | (f->data[1] << 8));
    if (nlen == 0 || nlen >= NC4_LINK_NAME_MAX || 2 + nlen >= f->len) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"args\"}");
        return;
    }
    char name[NC4_LINK_NAME_MAX];
    for (uint16_t i = 0; i < nlen; i++) {
        const char c = (char)f->data[2 + i];
        // 只收安全字元：避免 reply 的 JSON 被名字弄壞（測試指令也唔例外）
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-')) {
            reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"name\"}");
            return;
        }
        name[i] = c;
    }
    name[nlen] = '\0';

    const uint8_t *frame = f->data + 2 + nlen;
    const size_t flen = (size_t)f->len - 2 - nlen;
    const esp_err_t e = nc4_link_send(name, frame, flen);
    uint32_t frames = 0, bytes = 0, drops = 0;
    nc4_link_stats(name, &frames, &bytes, &drops);
    char json[192];
    snprintf(json, sizeof(json),
             "{\"link\":\"%s\",\"len\":%u,\"err\":\"%s\","
             "\"frames\":%u,\"bytes\":%u,\"drops\":%u}",
             name, (unsigned)flen, esp_err_to_name(e),
             (unsigned)frames, (unsigned)bytes, (unsigned)drops);
    reply_json(ctx, NC4_CMD_HUB_RSP, json);
}

// ── 0xF01C MEM_BENCH：internal / PSRAM 的實際頻寬（2026-11-09）──
//
// payload = [u16 psram_kb][u16 iters]（預設 256 KB、4 次）
// 回 {"int":{kb,memset_mbps,read_mbps,copy_mbps},
//     "psram":{kb,memset_mbps,read_mbps,copy_mbps},
//     "msync_us":N}
// 用途：回答「PSRAM 夠不夠做 framebuffer／音效」——用實測取代估計。
#define NC4_CMD_MEM_BENCH  0xF01C
#define MEM_BENCH_INT_KB   32

static uint32_t bench_mbps(size_t bytes, int iters, int64_t us)
{
    if (us <= 0) {
        return 0;
    }
    return (uint32_t)((double)bytes * (double)iters / (double)us);
}

static void __attribute__((unused)) on_mem_bench(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    uint16_t kb = 256;
    uint16_t iters = 4;
    if (f->len >= 2) {
        kb = (uint16_t)(f->data[0] | (f->data[1] << 8));
    }
    if (f->len >= 4) {
        iters = (uint16_t)(f->data[2] | (f->data[3] << 8));
    }
    if (kb < 16) kb = 16;
    if (kb > 2048) kb = 2048;
    if (iters < 1) iters = 1;
    if (iters > 20) iters = 20;

    const size_t in_bytes = (MEM_BENCH_INT_KB * 1024u) & ~(size_t)63;
    const size_t ps_bytes = ((size_t)kb * 1024u) & ~(size_t)63;

    uint8_t *is = heap_caps_malloc(in_bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    uint8_t *id = heap_caps_malloc(in_bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    uint8_t *ps = heap_caps_malloc(ps_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *pd = heap_caps_malloc(ps_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);

    if (is == NULL || id == NULL || ps == NULL || pd == NULL) {
        free(is); free(id); free(ps); free(pd);
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"nomem\"}");
        return;
    }

    // internal：memset / read / copy
    int64_t t0 = esp_timer_get_time();
    for (int k = 0; k < iters; k++) memset(is, 0xA5, in_bytes);
    const uint32_t i_memset = bench_mbps(in_bytes, iters, esp_timer_get_time() - t0);

    volatile uint32_t sum = 0;
    const volatile uint32_t *ip = (const volatile uint32_t *)is;
    t0 = esp_timer_get_time();
    for (int k = 0; k < iters; k++) {
        for (size_t i = 0; i < in_bytes / 4; i++) sum += ip[i];
    }
    const uint32_t i_read = bench_mbps(in_bytes, iters, esp_timer_get_time() - t0);

    t0 = esp_timer_get_time();
    for (int k = 0; k < iters; k++) memcpy(id, is, in_bytes);
    const uint32_t i_copy = bench_mbps(in_bytes, iters, esp_timer_get_time() - t0);

    // PSRAM：同樣三項
    t0 = esp_timer_get_time();
    for (int k = 0; k < iters; k++) memset(ps, 0x5A, ps_bytes);
    const uint32_t p_memset = bench_mbps(ps_bytes, iters, esp_timer_get_time() - t0);

    const volatile uint32_t *pp = (const volatile uint32_t *)ps;
    t0 = esp_timer_get_time();
    for (int k = 0; k < iters; k++) {
        for (size_t i = 0; i < ps_bytes / 4; i++) sum += pp[i];
    }
    const uint32_t p_read = bench_mbps(ps_bytes, iters, esp_timer_get_time() - t0);

    t0 = esp_timer_get_time();
    for (int k = 0; k < iters; k++) memcpy(pd, ps, ps_bytes);
    const uint32_t p_copy = bench_mbps(ps_bytes, iters, esp_timer_get_time() - t0);

    // cache writeback 的成本（I80 driver 每次 tx_color 都會做）。
    // 先 memset 把 cache 弄髒，再量一次 flush；否則 read-only 之後量到的是 no-op。
    memset(ps, 0x33, ps_bytes);
    int64_t msync_us = -1;
    t0 = esp_timer_get_time();
    const esp_err_t me = esp_cache_msync(ps, ps_bytes,
        ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
    if (me == ESP_OK) {
        msync_us = esp_timer_get_time() - t0;
    }

    char json[420];
    snprintf(json, sizeof(json),
             "{\"int\":{\"kb\":%u,\"memset_mbps\":%u,\"read_mbps\":%u,\"copy_mbps\":%u},"
             "\"psram\":{\"kb\":%u,\"memset_mbps\":%u,\"read_mbps\":%u,\"copy_mbps\":%u},"
             "\"msync_us\":%lld,\"msync_err\":\"%s\",\"sum\":%u}",
             (unsigned)(in_bytes / 1024), (unsigned)i_memset, (unsigned)i_read, (unsigned)i_copy,
             (unsigned)(ps_bytes / 1024), (unsigned)p_memset, (unsigned)p_read, (unsigned)p_copy,
             (long long)msync_us, esp_err_to_name(me), (unsigned)sum);

    free(is);
    free(id);
    free(ps);
    free(pd);
    reply_json(ctx, NC4_CMD_HUB_RSP, json);
}

// ── 0xF01D TILE_BENCH：整幀 streaming vs 分塊（cache-hot）──
//
// payload = [u16 total_kb][u16 tile_kb][u16 iters]（預設 40 / 8 / 8）
// 回 {"total_kb":..,"tile_kb":..,"full_mbps":..,"tile_mbps":..,
//     "full_us":..,"tile_us":..,"ratio":..}
// 用途：證明「先寫完整幀再讀」vs「每塊寫完立即讀」在 PSRAM 的差距；
// 這是 surface/audio 要不要分塊、要不要內部 staging 的實測依據。
#define NC4_CMD_TILE_BENCH  0xF01D

static void __attribute__((unused)) on_tile_bench(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    uint16_t total_kb = 40;
    uint16_t tile_kb = 8;
    uint16_t iters = 8;
    if (f->len >= 2) total_kb = (uint16_t)(f->data[0] | (f->data[1] << 8));
    if (f->len >= 4) tile_kb = (uint16_t)(f->data[2] | (f->data[3] << 8));
    if (f->len >= 6) iters = (uint16_t)(f->data[4] | (f->data[5] << 8));
    if (total_kb < 16) total_kb = 16;
    if (total_kb > 1024) total_kb = 1024;
    if (tile_kb < 1) tile_kb = 1;
    if (tile_kb > 64) tile_kb = 64;
    if (tile_kb > total_kb) tile_kb = total_kb;
    if (iters < 1) iters = 1;
    if (iters > 32) iters = 32;

    const size_t total = (size_t)total_kb * 1024u;
    const size_t tile = (size_t)tile_kb * 1024u;
    uint8_t *src = heap_caps_malloc(total, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *dst = heap_caps_malloc(total, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (src == NULL || dst == NULL) {
        free(src); free(dst);
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"nomem\"}");
        return;
    }

    // 整幀：先寫完整塊，再 copy 完整塊（第二個 pass 已經 cache miss）
    int64_t t0 = esp_timer_get_time();
    for (int k = 0; k < iters; k++) {
        memset(src, 0xA5, total);
        memcpy(dst, src, total);
    }
    const int64_t full_us = (esp_timer_get_time() - t0) / iters;

    // 分塊：每塊寫完立即 copy（同一塊仍在 cache）
    t0 = esp_timer_get_time();
    for (int k = 0; k < iters; k++) {
        for (size_t off = 0; off < total; off += tile) {
            const size_t n = (off + tile <= total) ? tile : (total - off);
            memset(src + off, 0x5A, n);
            memcpy(dst + off, src + off, n);
        }
    }
    const int64_t tile_us = (esp_timer_get_time() - t0) / iters;

    const uint32_t full_mbps = full_us > 0 ? (uint32_t)((double)total / (double)full_us) : 0;
    const uint32_t tile_mbps = tile_us > 0 ? (uint32_t)((double)total / (double)tile_us) : 0;
    const uint32_t ratio = tile_us > 0 ? (uint32_t)((double)full_us / (double)tile_us * 10) : 0;

    char json[320];
    snprintf(json, sizeof(json),
             "{\"total_kb\":%u,\"tile_kb\":%u,\"iters\":%u,"
             "\"full_us\":%lld,\"tile_us\":%lld,"
             "\"full_mbps\":%u,\"tile_mbps\":%u,\"ratio_x10\":%u}",
             (unsigned)total_kb, (unsigned)tile_kb, (unsigned)iters,
             (long long)full_us, (long long)tile_us,
             (unsigned)full_mbps, (unsigned)tile_mbps, (unsigned)ratio);

    free(src);
    free(dst);
    reply_json(ctx, NC4_CMD_HUB_RSP, json);
}

// ── 0xF01E STAGE_BENCH：SRAM↔PSRAM 的方向、copy 與 freshness 成本 ──
// payload = [u32 bytes][u16 iters][u16 mode]；bit0：0=fresh（含 sync）、1=hot；bit1=另一核持續 PSRAM copy。
#define NC4_CMD_STAGE_BENCH  0xF01E

typedef struct {
    uint32_t copy_us;
    uint32_t total_us;
    uint32_t max_us;
    uint32_t mbps;
} stage_result_t;

static void stage_sync(void *p, size_t bytes, int flags, esp_err_t *err)
{
    const esp_err_t e = esp_cache_msync(p, bytes, flags);
    if (*err == ESP_OK && e != ESP_OK) {
        *err = e;
    }
}

static stage_result_t stage_run(void *dst, const void *src, size_t bytes, int iters,
                                bool fresh, bool src_ext, bool dst_ext,
                                esp_err_t *sync_err)
{
    int64_t copy_total = 0;
    int64_t total = 0;
    uint32_t max_us = 0;
    for (int k = 0; k < iters; k++) {
        const int64_t begin = esp_timer_get_time();
        if (fresh && src_ext) {
            stage_sync((void *)src, bytes, ESP_CACHE_MSYNC_FLAG_DIR_M2C, sync_err);
        }
        const int64_t t0 = esp_timer_get_time();
        memcpy(dst, src, bytes);
        const int64_t t1 = esp_timer_get_time();
        if (fresh && dst_ext) {
            stage_sync(dst, bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M, sync_err);
        }
        const int64_t t2 = esp_timer_get_time();
        copy_total += t1 - t0;
        total += t2 - begin;
        if ((uint32_t)(t2 - begin) > max_us) {
            max_us = (uint32_t)(t2 - begin);
        }
    }
    return (stage_result_t){
        .copy_us = (uint32_t)(copy_total / iters),
        .total_us = (uint32_t)(total / iters),
        .max_us = max_us,
        .mbps = bench_mbps(bytes, iters, total),
    };
}

typedef struct {
    volatile bool stop;
    volatile bool started;
    TaskHandle_t done;
    uint8_t *src;
    uint8_t *dst;
} stage_competitor_t;

static void stage_competitor_task(void *arg)
{
    stage_competitor_t *c = arg;
    c->started = true;
    uint32_t rounds = 0;
    while (!c->stop) {
        memcpy(c->dst, c->src, 64 * 1024);
        if ((++rounds & 0xFF) == 0) {
            vTaskDelay(1);
        }
    }
    c->done = NULL;
    vTaskDelete(NULL);
}

static esp_err_t stage_competitor_begin(stage_competitor_t *c, uint8_t *src, uint8_t *dst)
{
    memset(c, 0, sizeof(*c));
    c->src = src;
    c->dst = dst;
    const int other_core = (int)xPortGetCoreID() ^ 1;
    const BaseType_t ok = xTaskCreatePinnedToCore(stage_competitor_task, "stage_competitor",
                                                  3072, c, uxTaskPriorityGet(NULL),
                                                  &c->done, other_core);
    if (ok != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    while (!c->started) {
        vTaskDelay(1);
    }
    return ESP_OK;
}

static void stage_competitor_end(stage_competitor_t *c)
{
    c->stop = true;
    while (c->done != NULL) {
        vTaskDelay(1);
    }
}

static void __attribute__((unused)) on_stage_bench(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    uint32_t bytes = 64 * 1024;
    uint16_t iters = 8;
    uint16_t mode = 0;
    if (f->len >= 4) {
        bytes = (uint32_t)f->data[0] | ((uint32_t)f->data[1] << 8) |
                ((uint32_t)f->data[2] << 16) | ((uint32_t)f->data[3] << 24);
    }
    if (f->len >= 6) {
        iters = (uint16_t)(f->data[4] | (f->data[5] << 8));
    }
    if (f->len >= 8) {
        mode = (uint16_t)(f->data[6] | (f->data[7] << 8));
    }
    if (bytes < 64) bytes = 64;
    if (bytes > 128 * 1024) bytes = 128 * 1024;
    bytes = (bytes + 63) & ~(uint32_t)63;
    if (iters < 1) iters = 1;
    if (iters > 32) iters = 32;

    const uint32_t internal_caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    const uint32_t psram_caps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
    uint8_t *is = heap_caps_aligned_alloc(64, bytes, internal_caps);
    uint8_t *id = heap_caps_aligned_alloc(64, bytes, internal_caps);
    uint8_t *ps = heap_caps_aligned_alloc(64, bytes, psram_caps);
    uint8_t *pd = heap_caps_aligned_alloc(64, bytes, psram_caps);
    if (is == NULL || id == NULL || ps == NULL || pd == NULL) {
        free(is); free(id); free(ps); free(pd);
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"nomem\"}");
        return;
    }

    memset(is, 0x11, bytes);
    memset(id, 0x22, bytes);
    memset(ps, 0x33, bytes);
    memset(pd, 0x44, bytes);
    esp_err_t sync_err = ESP_OK;
    stage_sync(ps, bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M, &sync_err);
    stage_sync(pd, bytes, ESP_CACHE_MSYNC_FLAG_DIR_C2M, &sync_err);

    const bool fresh = ((mode & 1) == 0);
    const bool contend = ((mode & 2) != 0);
    uint8_t *cs = NULL;
    uint8_t *cd = NULL;
    stage_competitor_t competitor;
    if (contend) {
        cs = heap_caps_aligned_alloc(64, 64 * 1024, psram_caps);
        cd = heap_caps_aligned_alloc(64, 64 * 1024, psram_caps);
        if (cs == NULL || cd == NULL) {
            free(is); free(id); free(ps); free(pd); free(cs); free(cd);
            reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"nomem_competitor\"}");
            return;
        }
        memset(cs, 0x55, 64 * 1024);
        if (stage_competitor_begin(&competitor, cs, cd) != ESP_OK) {
            free(is); free(id); free(ps); free(pd); free(cs); free(cd);
            reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"nomem_task\"}");
            return;
        }
    }

    const stage_result_t ss = stage_run(id, is, bytes, iters, fresh, false, false, &sync_err);
    const stage_result_t sp = stage_run(pd, is, bytes, iters, fresh, false, true, &sync_err);
    const stage_result_t ps2i = stage_run(id, ps, bytes, iters, fresh, true, false, &sync_err);
    const stage_result_t pp = stage_run(pd, ps, bytes, iters, fresh, true, true, &sync_err);
    if (contend) {
        stage_competitor_end(&competitor);
        free(cs);
        free(cd);
    }

    char json[700];
    snprintf(json, sizeof(json),
             "{\"bytes\":%u,\"iters\":%u,\"mode\":\"%s\",\"contend\":%u,\"sync_err\":\"%s\","
             "\"s2s\":{\"copy_us\":%u,\"total_us\":%u,\"max_us\":%u,\"mbps\":%u},"
             "\"s2p\":{\"copy_us\":%u,\"total_us\":%u,\"max_us\":%u,\"mbps\":%u},"
             "\"p2s\":{\"copy_us\":%u,\"total_us\":%u,\"max_us\":%u,\"mbps\":%u},"
             "\"p2p\":{\"copy_us\":%u,\"total_us\":%u,\"max_us\":%u,\"mbps\":%u}}",
             (unsigned)bytes, (unsigned)iters, fresh ? "fresh" : "hot",
             contend ? 1 : 0, esp_err_to_name(sync_err),
             (unsigned)ss.copy_us, (unsigned)ss.total_us, (unsigned)ss.max_us, (unsigned)ss.mbps,
             (unsigned)sp.copy_us, (unsigned)sp.total_us, (unsigned)sp.max_us, (unsigned)sp.mbps,
             (unsigned)ps2i.copy_us, (unsigned)ps2i.total_us, (unsigned)ps2i.max_us, (unsigned)ps2i.mbps,
             (unsigned)pp.copy_us, (unsigned)pp.total_us, (unsigned)pp.max_us, (unsigned)pp.mbps);
    free(is); free(id); free(ps); free(pd);
    reply_json(ctx, NC4_CMD_HUB_RSP, json);
}

// ── 0xF01F HUB_STRESS：雙核壓力測試 ──
// payload = [u32 iters]；依序跑 N=2 / N=3 / N=16 / N=16+慢讀者。
// 每個情境都檢查：torn、generation 對不對、序號是否連續、slot 是否洩漏、跨核違規。
#define NC4_CMD_HUB_STRESS  0xF01F
#define HUB_STRESS_ITERS_MAX 300000u

typedef struct {
    nc_hub_t *hub;
    uint32_t iters;
    volatile bool start;
    volatile bool writer_done;
    volatile uint32_t read_count;
    uint32_t torn;
    uint32_t seq_err;
    uint32_t gap;
    uint32_t dup;
    uint32_t w_full;
    uint32_t r_null;
    uint32_t w_exit;
    uint32_t r_exit;
    uint32_t yield_every;
    uint32_t prev_seq;      // 診斷：上一筆讀到的 seq
    uint32_t bad_prev;      // 診斷：第一次 gap/dup 的 (上一筆, 本筆)
    uint32_t bad_seq;
    int64_t deadline_us;
} hub_stress_t;

static void hub_stress_writer(void *arg)
{
    hub_stress_t *s = arg;
    while (!s->start) {
        if (esp_timer_get_time() > s->deadline_us) {
            s->w_exit = 2;
            vTaskDelete(NULL);
            return;
        }
        vTaskDelay(1);
    }
    const size_t sz = nc_hub_slot_size(s->hub);
    uint32_t seq = 1;
    uint32_t spins = 0;
    while (seq <= s->iters) {
        uint8_t *p = nc_hub_write_begin(s->hub);
        if (p == NULL) {
            s->w_full++;
            if (esp_timer_get_time() > s->deadline_us) {
                s->w_exit = 2;
                break;
            }
            // 不可純 taskYIELD：同核 idle（prio 0）永遠輪不到 → TWDT。
            if ((++spins & 0x3F) == 0) {
                vTaskDelay(1);
            } else {
                taskYIELD();
            }
            continue;
        }
        spins = 0;
        memcpy(p, &seq, sizeof(seq));
        memset(p + sizeof(seq), (uint8_t)seq, sz - sizeof(seq));
        nc_hub_write_commit(s->hub);
        seq++;
    }
    s->writer_done = true;
    if (s->w_exit == 0) {
        s->w_exit = 1;
    }
    vTaskDelete(NULL);
}

static void hub_stress_reader(void *arg)
{
    hub_stress_t *s = arg;
    while (!s->start) {
        if (esp_timer_get_time() > s->deadline_us) {
            s->r_exit = 2;
            vTaskDelete(NULL);
            return;
        }
        vTaskDelay(1);
    }
    const size_t sz = nc_hub_slot_size(s->hub);
    uint32_t expect = 1;
    uint32_t spins = 0;
    while (s->read_count < s->iters) {
        uint32_t gen = 0;
        uint8_t *p = nc_hub_read_begin_gen(s->hub, &gen);
        if (p == NULL) {
            s->r_null++;
            if (s->writer_done && !nc_hub_dirty(s->hub)) {
                s->r_exit = 1;
                break;
            }
            if (esp_timer_get_time() > s->deadline_us) {
                s->r_exit = 2;
                break;
            }
            if ((++spins & 0x0F) == 0) {
                vTaskDelay(1);
            } else {
                taskYIELD();
            }
            continue;
        }
        spins = 0;
        uint32_t seq = 0;
        memcpy(&seq, p, sizeof(seq));
        const uint8_t want = (uint8_t)seq;
        for (size_t k = sizeof(seq); k < sz; k++) {
            if (p[k] != want) {
                s->torn++;
                break;
            }
        }
        if (gen != seq) {
            s->seq_err++;
        }
        if (seq != expect && s->bad_prev == 0) {
            s->bad_prev = s->prev_seq;
            s->bad_seq = seq;
        }
        s->prev_seq = seq;
        if (seq == expect) {
            expect++;
        } else if (seq > expect) {
            s->gap++;
            expect = seq + 1;
        } else {
            s->dup++;
        }
        nc_hub_read_end(s->hub);
        s->read_count++;
        if (s->yield_every != 0 && (s->read_count % s->yield_every) == 0) {
            vTaskDelay(1);
        }
    }
    if (s->r_exit == 0) {
        s->r_exit = 1;
    }
    vTaskDelete(NULL);
}

// 跑完後每個 slot 都應回到 IDLE；拿不滿 N 格就代表有 slot 卡住。
static int hub_stress_leak(nc_hub_t *hub)
{
    const size_t n = nc_hub_depth(hub);
    size_t got = 0;
    while (got < n) {
        uint8_t *p = nc_hub_write_begin(hub);
        if (p == NULL) {
            break;
        }
        memset(p, 0xEE, nc_hub_slot_size(hub));
        nc_hub_write_commit(hub);
        got++;
    }
    while (nc_hub_read_begin(hub) != NULL) {
        nc_hub_read_end(hub);
    }
    return (int)(n - got);
}

static size_t hs_append(char *buf, size_t cap, size_t off, const char *fmt, ...)
{
    if (off + 1 >= cap) {
        return off;
    }
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf + off, cap - off, fmt, ap);
    va_end(ap);
    if (n <= 0) {
        return off;
    }
    const size_t next = off + (size_t)n;
    return next < cap ? next : cap - 1;   // 截斷時也要保持合法 C 字串
}

static bool hub_stress_case(hub_stress_t *s, uint32_t n, uint32_t iters,
                            uint32_t yield_every, char *json, size_t cap,
                            size_t *off, bool *first)
{
    memset(s, 0, sizeof(*s));
    s->hub = nc_hub_create("stress", 64, n, NC_HUB_SRAM, 32);
    if (s->hub == NULL) {
        *off = hs_append(json, cap, *off, "%s{\"n\":%u,\"err\":\"hub\"}",
                         *first ? "" : ",", (unsigned)n);
        *first = false;
        return false;
    }
    s->iters = iters;
    s->yield_every = yield_every;
    s->deadline_us = esp_timer_get_time() + 4 * 1000 * 1000;

    TaskHandle_t wr = NULL;
    TaskHandle_t rd = NULL;
    xTaskCreatePinnedToCore(hub_stress_writer, "st_w", 4096, s, 1, &wr, 1);
    xTaskCreatePinnedToCore(hub_stress_reader, "st_r", 4096, s, 1, &rd, 0);
    if (wr == NULL || rd == NULL) {
        *off = hs_append(json, cap, *off, "%s{\"n\":%u,\"err\":\"task\"}",
                         *first ? "" : ",", (unsigned)n);
        *first = false;
        nc_hub_destroy(s->hub);
        return false;
    }

    const int64_t t0 = esp_timer_get_time();
    s->start = true;
    while (s->read_count < iters && s->r_exit == 0) {
        vTaskDelay(1);
        if (esp_timer_get_time() - t0 > 5 * 1000 * 1000) {
            break;
        }
    }
    const int64_t us = esp_timer_get_time() - t0;

    // 必須等兩個 task 真正收手才能離開：s 在 stack 上，先返回會 use-after-free。
    while (s->w_exit == 0 || s->r_exit == 0) {
        vTaskDelay(1);
    }

    nc_hub_stats_t st;
    nc_hub_stats(s->hub, &st);
    const int leak = hub_stress_leak(s->hub);
    const uint32_t per_sec = us > 0
                                 ? (uint32_t)((uint64_t)s->read_count * 1000000u / (uint64_t)us)
                                 : 0;

    *off = hs_append(json, cap, *off,
                     "%s{\"n\":%u,\"ops\":%u,\"per_sec\":%u,\"us\":%lld,"
                     "\"torn\":%u,\"seq_err\":%u,\"gap\":%u,\"dup\":%u,"
                     "\"w_full\":%u,\"r_null\":%u,\"leak\":%d,\"viol\":%u,"
                     "\"bad\":[%u,%u],\"exit\":[%u,%u]}",
                     *first ? "" : ",", (unsigned)n, (unsigned)s->read_count,
                     (unsigned)per_sec, (long long)us,
                     (unsigned)s->torn, (unsigned)s->seq_err,
                     (unsigned)s->gap, (unsigned)s->dup,
                     (unsigned)s->w_full, (unsigned)s->r_null, leak,
                     (unsigned)st.core_violations,
                     (unsigned)s->bad_prev, (unsigned)s->bad_seq,
                     (unsigned)s->w_exit, (unsigned)s->r_exit);
    *first = false;
    nc_hub_destroy(s->hub);
    return true;
}

// 放 .bss，不放 decode 任務的 stack（1.8 KB 區域曾在板上造成溢位重啟）。
// 每核一份，避免兩核同時進來時共用同一塊。
static char s_hub_stress_json[2][1200];

static void __attribute__((unused)) on_hub_stress(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    static volatile bool busy;
    if (busy) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"busy\"}");
        return;
    }
    busy = true;

    uint32_t iters = 50000;
    if (f->len >= 4) {
        iters = (uint32_t)f->data[0] | ((uint32_t)f->data[1] << 8) |
                ((uint32_t)f->data[2] << 16) | ((uint32_t)f->data[3] << 24);
    }
    if (iters < 1000) {
        iters = 1000;
    }
    if (iters > HUB_STRESS_ITERS_MAX) {
        iters = HUB_STRESS_ITERS_MAX;
    }

    char *json = s_hub_stress_json[xPortGetCoreID() & 1];
    const size_t cap = sizeof(s_hub_stress_json[0]);
    size_t off = 0;
    bool first = true;
    off = hs_append(json, cap, off, "{\"iters\":%u,\"cases\":[", (unsigned)iters);

    hub_stress_t s;
    const uint32_t slow_iters = (iters / 4 < 1000) ? 1000 : iters / 4;
    bool ok = true;
    ok = ok && hub_stress_case(&s, 2, iters, 0, json, cap, &off, &first);
    ok = ok && hub_stress_case(&s, 3, iters, 0, json, cap, &off, &first);
    ok = ok && hub_stress_case(&s, 16, iters, 0, json, cap, &off, &first);
    ok = ok && hub_stress_case(&s, 16, slow_iters, 32, json, cap, &off, &first);
    (void)ok;

    off = hs_append(json, cap, off, "]}");
    reply_json(ctx, NC4_CMD_HUB_RSP, json);
    busy = false;
}

// ── 0xF020 HUB_DUPLEX：兩個常駐測試任務，雙向同時交換 ──
// payload = [u32 duration_ms]；core1 跑 A（tx=ab, rx=ba），core0 跑 B（tx=ba, rx=ab）。
// 兩個任務同時送／收，跑滿時間才停；停止後對帳 sent/recv、torn、順序、洩漏。
#define NC4_CMD_HUB_DUPLEX  0xF020

typedef struct {
    nc_hub_t *tx;
    nc_hub_t *rx;
    volatile bool start;
    volatile bool stop;
    volatile bool done;
    uint32_t sent;
    uint32_t recv;
    uint32_t full;
    uint32_t empty;
    uint32_t torn;
    uint32_t seq_err;
    uint32_t expect;
} duplex_ep_t;

static void hub_duplex_task(void *arg)
{
    duplex_ep_t *e = arg;
    while (!e->start) {
        vTaskDelay(1);
    }
    const size_t txs = nc_hub_slot_size(e->tx);
    const size_t rxs = nc_hub_slot_size(e->rx);
    uint32_t seq = 1;
    uint32_t spins = 0;
    while (!e->stop) {
        uint8_t *p = nc_hub_write_begin(e->tx);
        if (p != NULL) {
            memcpy(p, &seq, sizeof(seq));
            memset(p + sizeof(seq), (uint8_t)seq, txs - sizeof(seq));
            nc_hub_write_commit(e->tx);
            e->sent++;
            seq++;
        } else {
            e->full++;
        }

        uint8_t *q = nc_hub_read_begin(e->rx);
        if (q != NULL) {
            uint32_t v = 0;
            memcpy(&v, q, sizeof(v));
            const uint8_t want = (uint8_t)v;
            for (size_t k = sizeof(v); k < rxs; k++) {
                if (q[k] != want) {
                    e->torn++;
                    break;
                }
            }
            if (v != e->expect) {
                e->seq_err++;
            }
            e->expect = v + 1;
            nc_hub_read_end(e->rx);
            e->recv++;
        } else {
            e->empty++;
        }

        // 每 4096 圈讓出 1 tick：避免同核 idle 餓死 → TWDT。
        if ((++spins & 0xFFF) == 0) {
            vTaskDelay(1);
        }
    }
    e->done = true;
    vTaskDelete(NULL);
}

static char s_duplex_json[2][1200];
static char s_sweep_json[2][1400];
static volatile bool s_duplex_busy;

typedef struct {
    uint32_t a_sent, a_recv, a_full, a_empty, a_torn, a_seq_err;
    uint32_t b_sent, b_recv, b_full, b_empty, b_torn, b_seq_err;
    uint32_t drain_ab, drain_ba;
    int leak_ab, leak_ba;
    uint32_t us;
} duplex_result_t;

static bool duplex_run(uint32_t slot, uint32_t n, uint32_t ms, duplex_result_t *out)
{
    if (slot < 8) slot = 8;
    if (slot > 16384) slot = 16384;
    if (n < 2) n = 2;
    if (n > 16) n = 16;

    nc_hub_t *ab = nc_hub_create("d_ab", slot, n, NC_HUB_SRAM, 64);
    nc_hub_t *ba = nc_hub_create("d_ba", slot, n, NC_HUB_SRAM, 64);
    if (ab == NULL || ba == NULL) {
        if (ab != NULL) nc_hub_destroy(ab);
        if (ba != NULL) nc_hub_destroy(ba);
        return false;
    }

    duplex_ep_t a = { .tx = ab, .rx = ba, .expect = 1 };
    duplex_ep_t b = { .tx = ba, .rx = ab, .expect = 1 };

    TaskHandle_t ta = NULL;
    TaskHandle_t tb = NULL;
    xTaskCreatePinnedToCore(hub_duplex_task, "dpx_a", 4096, &a, 1, &ta, 1);
    xTaskCreatePinnedToCore(hub_duplex_task, "dpx_b", 4096, &b, 1, &tb, 0);
    if (ta == NULL || tb == NULL) {
        a.start = b.start = true;
        a.stop = b.stop = true;
        while (!a.done || !b.done) {
            vTaskDelay(1);
        }
        nc_hub_destroy(ab);
        nc_hub_destroy(ba);
        return false;
    }

    const int64_t t0 = esp_timer_get_time();
    a.start = b.start = true;
    vTaskDelay(pdMS_TO_TICKS(ms));
    a.stop = b.stop = true;
    const int64_t us = esp_timer_get_time() - t0;
    while (!a.done || !b.done) {
        vTaskDelay(1);
    }

    uint32_t drain_ab = 0;
    uint32_t drain_ba = 0;
    while (nc_hub_read_begin(ab) != NULL) {
        nc_hub_read_end(ab);
        drain_ab++;
    }
    while (nc_hub_read_begin(ba) != NULL) {
        nc_hub_read_end(ba);
        drain_ba++;
    }

    out->leak_ab = hub_stress_leak(ab);
    out->leak_ba = hub_stress_leak(ba);
    out->us = (uint32_t)us;
    out->a_sent = a.sent;
    out->a_recv = a.recv;
    out->a_full = a.full;
    out->a_empty = a.empty;
    out->a_torn = a.torn;
    out->a_seq_err = a.seq_err;
    out->b_sent = b.sent;
    out->b_recv = b.recv;
    out->b_full = b.full;
    out->b_empty = b.empty;
    out->b_torn = b.torn;
    out->b_seq_err = b.seq_err;
    out->drain_ab = drain_ab;
    out->drain_ba = drain_ba;

    nc_hub_destroy(ab);
    nc_hub_destroy(ba);
    return true;
}

static void __attribute__((unused)) on_hub_duplex(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (s_duplex_busy) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"busy\"}");
        return;
    }
    s_duplex_busy = true;

    uint32_t ms = 3000;
    if (f->len >= 4) {
        ms = (uint32_t)f->data[0] | ((uint32_t)f->data[1] << 8) |
             ((uint32_t)f->data[2] << 16) | ((uint32_t)f->data[3] << 24);
    }
    if (ms < 500) {
        ms = 500;
    }
    if (ms > 10000) {
        ms = 10000;
    }

    duplex_result_t r;
    if (!duplex_run(64, 8, ms, &r)) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"hub\"}");
        s_duplex_busy = false;
        return;
    }

    char *json = s_duplex_json[xPortGetCoreID() & 1];
    const size_t cap = sizeof(s_duplex_json[0]);
    const uint32_t a2b_ps = r.us ? (uint32_t)((uint64_t)r.b_recv * 1000000u / r.us) : 0;
    const uint32_t b2a_ps = r.us ? (uint32_t)((uint64_t)r.a_recv * 1000000u / r.us) : 0;

    size_t off = 0;
    off = hs_append(json, cap, off,
                    "{\"ms\":%u,\"slot\":64,\"n\":8,\"a2b\":{"
                    "\"sent\":%u,\"recv\":%u,\"per_sec\":%u,\"full\":%u,\"empty\":%u,"
                    "\"torn\":%u,\"seq_err\":%u,\"drain\":%u},"
                    "\"b2a\":{\"sent\":%u,\"recv\":%u,\"per_sec\":%u,\"full\":%u,\"empty\":%u,"
                    "\"torn\":%u,\"seq_err\":%u,\"drain\":%u},"
                    "\"leak\":[%d,%d],\"us\":%u}",
                    (unsigned)ms,
                    (unsigned)r.a_sent, (unsigned)r.b_recv, (unsigned)a2b_ps,
                    (unsigned)r.a_full, (unsigned)r.b_empty,
                    (unsigned)r.b_torn, (unsigned)r.b_seq_err, (unsigned)r.drain_ab,
                    (unsigned)r.b_sent, (unsigned)r.a_recv, (unsigned)b2a_ps,
                    (unsigned)r.b_full, (unsigned)r.a_empty,
                    (unsigned)r.a_torn, (unsigned)r.a_seq_err, (unsigned)r.drain_ba,
                    r.leak_ab, r.leak_ba, (unsigned)r.us);
    reply_json(ctx, NC4_CMD_HUB_RSP, json);
    s_duplex_busy = false;
}

// ── 0xF021 HUB_DUPLEX_SWEEP：尺寸／深度梯度（每個 case 重新建環）──
#define NC4_CMD_HUB_DUPLEX_SWEEP  0xF021

static const struct {
    uint16_t slot;
    uint16_t n;
} k_sweep_cases[] = {
    { 16, 8 },   { 64, 8 },  { 256, 8 },  { 1024, 8 }, { 4096, 8 },
    { 16384, 2 }, { 8192, 6 }, { 4096, 12 }, { 32768, 1 },
    { 64, 2 },   { 64, 3 },  { 64, 16 },
};

static void __attribute__((unused)) on_hub_sweep(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (s_duplex_busy) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"busy\"}");
        return;
    }
    s_duplex_busy = true;

    uint32_t ms = 800;
    if (f->len >= 4) {
        ms = (uint32_t)f->data[0] | ((uint32_t)f->data[1] << 8) |
             ((uint32_t)f->data[2] << 16) | ((uint32_t)f->data[3] << 24);
    }
    if (ms < 300) {
        ms = 300;
    }
    if (ms > 2000) {
        ms = 2000;
    }

    char *json = s_sweep_json[xPortGetCoreID() & 1];
    const size_t cap = sizeof(s_sweep_json[0]);
    size_t off = 0;
    bool first = true;
    off = hs_append(json, cap, off, "{\"ms\":%u,\"cases\":[", (unsigned)ms);

    const size_t ncases = sizeof(k_sweep_cases) / sizeof(k_sweep_cases[0]);
    for (size_t i = 0; i < ncases; i++) {
        const uint32_t slot = k_sweep_cases[i].slot;
        const uint32_t n = k_sweep_cases[i].n;
        duplex_result_t r;
        if (!duplex_run(slot, n, ms, &r)) {
            off = hs_append(json, cap, off, "%s{\"slot\":%u,\"n\":%u,\"err\":\"hub\"}",
                            first ? "" : ",", (unsigned)slot, (unsigned)n);
            first = false;
            continue;
        }
        const uint32_t a_ps = r.us ? (uint32_t)((uint64_t)r.b_recv * 1000000u / r.us) : 0;
        const uint32_t b_ps = r.us ? (uint32_t)((uint64_t)r.a_recv * 1000000u / r.us) : 0;
        off = hs_append(json, cap, off,
                        "%s{\"slot\":%u,\"n\":%u,\"a\":%u,\"b\":%u,"
                        "\"kb\":[%u,%u],\"torn\":[%u,%u],\"order\":[%u,%u],"
                        "\"leak\":[%d,%d]}",
                        first ? "" : ",", (unsigned)slot, (unsigned)n,
                        (unsigned)a_ps, (unsigned)b_ps,
                        (unsigned)((uint64_t)a_ps * slot / 1024u),
                        (unsigned)((uint64_t)b_ps * slot / 1024u),
                        (unsigned)r.b_torn, (unsigned)r.a_torn,
                        (unsigned)r.b_seq_err, (unsigned)r.a_seq_err,
                        r.leak_ab, r.leak_ba);
        first = false;
    }

    off = hs_append(json, cap, off, "]}");
    reply_json(ctx, NC4_CMD_HUB_RSP, json);
    s_duplex_busy = false;
}

// ── 0xF022 HUB_DUPLEX4：4 任務、純方向（tx 只送、rx 只收）──
// 每方向兩個任務，兩個方向同時跑；優先嘗試吃最多的內部 SRAM（16 KB × 3 × 2 環 = 96 KB）。
#define NC4_CMD_HUB_DUPLEX4  0xF022

typedef struct {
    nc_hub_t *hub;
    volatile bool *start;
    volatile bool *stop;
    volatile bool *done;
    bool is_tx;
    uint32_t sent, full, seq;
    uint32_t recv, empty, torn, seq_err, expect;
} d4_ep_t;

static void d4_tx_task(void *arg)
{
    d4_ep_t *e = arg;
    while (!*e->start) {
        vTaskDelay(1);
    }
    const size_t sz = nc_hub_slot_size(e->hub);
    uint32_t seq = 1;
    uint32_t spins = 0;
    while (!*e->stop) {
        uint8_t *p = nc_hub_write_begin(e->hub);
        if (p != NULL) {
            memcpy(p, &seq, sizeof(seq));
            memset(p + sizeof(seq), (uint8_t)seq, sz - sizeof(seq));
            nc_hub_write_commit(e->hub);
            e->sent++;
            seq++;
        } else {
            e->full++;
            taskYIELD();          // 讓同核的 rx 先跑，不要燒完整個 tick
        }
        if ((++spins & 0x1FF) == 0) {
            vTaskDelay(1);        // 10 s 長跑時確保 idle 定期執行（TWDT）
        }
    }
    *e->done = true;
    vTaskDelete(NULL);
}

static void d4_rx_task(void *arg)
{
    d4_ep_t *e = arg;
    while (!*e->start) {
        vTaskDelay(1);
    }
    const size_t sz = nc_hub_slot_size(e->hub);
    uint32_t expect = 1;
    uint32_t spins = 0;
    while (!*e->stop) {
        uint8_t *q = nc_hub_read_begin(e->hub);
        if (q != NULL) {
            uint32_t v = 0;
            memcpy(&v, q, sizeof(v));
            const uint32_t want32 = (uint32_t)(uint8_t)v * 0x01010101u;
            // q 是 64-byte 對齊、k 是 4 的倍數 → 直接 32-bit load，避免 memcpy 呼叫。
            for (size_t k = sizeof(v); k + sizeof(uint32_t) <= sz; k += sizeof(uint32_t)) {
                if (*(const uint32_t *)(const void *)(q + k) != want32) {
                    e->torn++;
                    break;
                }
            }
            if (v != expect) {
                e->seq_err++;
            }
            expect = v + 1;
            nc_hub_read_end(e->hub);
            e->recv++;
        } else {
            e->empty++;
            taskYIELD();
        }
        if ((++spins & 0x1FF) == 0) {
            vTaskDelay(1);        // 10 s 長跑時確保 idle 定期執行（TWDT）
        }
    }
    e->expect = expect;
    *e->done = true;
    vTaskDelete(NULL);
}

static char s_d4_json[2][1400];

static void __attribute__((unused)) on_hub_duplex4(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (s_duplex_busy) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"busy\"}");
        return;
    }
    s_duplex_busy = true;

    uint32_t ms = 3000;
    if (f->len >= 4) {
        ms = (uint32_t)f->data[0] | ((uint32_t)f->data[1] << 8) |
             ((uint32_t)f->data[2] << 16) | ((uint32_t)f->data[3] << 24);
    }
    if (ms < 500) {
        ms = 500;
    }
    if (ms > 15000) {
        ms = 15000;
    }

    // 由大到小嘗試；任何一組失敗就往下退，回報實際用到的組合。
    static const struct {
        uint32_t slot;
        uint32_t n;
    } tries[] = {
        { 32768, 2 }, { 32768, 1 }, { 16384, 3 }, { 16384, 2 },
        { 8192, 6 },  { 8192, 4 },  { 4096, 12 }, { 4096, 8 },
    };

    nc_hub_t *ab = NULL;
    nc_hub_t *ba = NULL;
    uint32_t slot = 0;
    uint32_t n = 0;
    for (size_t i = 0; i < sizeof(tries) / sizeof(tries[0]); i++) {
        ab = nc_hub_create("d4_ab", tries[i].slot, tries[i].n, NC_HUB_SRAM, 64);
        if (ab == NULL) {
            continue;
        }
        ba = nc_hub_create("d4_ba", tries[i].slot, tries[i].n, NC_HUB_SRAM, 64);
        if (ba == NULL) {
            nc_hub_destroy(ab);
            ab = NULL;
            continue;
        }
        slot = tries[i].slot;
        n = tries[i].n;
        break;
    }
    if (ab == NULL || ba == NULL) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"nomem\"}");
        s_duplex_busy = false;
        return;
    }

    volatile bool start = false;
    volatile bool stop = false;
    volatile bool done0 = false;
    volatile bool done1 = false;
    volatile bool done2 = false;
    volatile bool done3 = false;
    d4_ep_t atx = { .hub = ab, .start = &start, .stop = &stop, .done = &done0, .is_tx = true };
    d4_ep_t brx = { .hub = ab, .start = &start, .stop = &stop, .done = &done1 };
    d4_ep_t btx = { .hub = ba, .start = &start, .stop = &stop, .done = &done2, .is_tx = true };
    d4_ep_t arx = { .hub = ba, .start = &start, .stop = &stop, .done = &done3 };

    TaskHandle_t h0 = NULL, h1 = NULL, h2 = NULL, h3 = NULL;
    xTaskCreatePinnedToCore(d4_tx_task, "d4_atx", 4096, &atx, 1, &h0, 1);
    xTaskCreatePinnedToCore(d4_rx_task, "d4_brx", 4096, &brx, 1, &h1, 0);
    xTaskCreatePinnedToCore(d4_tx_task, "d4_btx", 4096, &btx, 1, &h2, 0);
    xTaskCreatePinnedToCore(d4_rx_task, "d4_arx", 4096, &arx, 1, &h3, 1);
    if (h0 == NULL || h1 == NULL || h2 == NULL || h3 == NULL) {
        start = true;
        stop = true;
        while (!done0 || !done1 || !done2 || !done3) {
            vTaskDelay(1);
        }
        nc_hub_destroy(ab);
        nc_hub_destroy(ba);
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"task\"}");
        s_duplex_busy = false;
        return;
    }

    const int64_t t0 = esp_timer_get_time();
    start = true;
    vTaskDelay(pdMS_TO_TICKS(ms));
    stop = true;
    const int64_t us = esp_timer_get_time() - t0;
    while (!done0 || !done1 || !done2 || !done3) {
        vTaskDelay(1);
    }

    uint32_t drain_ab = 0;
    uint32_t drain_ba = 0;
    while (nc_hub_read_begin(ab) != NULL) {
        nc_hub_read_end(ab);
        drain_ab++;
    }
    while (nc_hub_read_begin(ba) != NULL) {
        nc_hub_read_end(ba);
        drain_ba++;
    }
    const int leak_ab = hub_stress_leak(ab);
    const int leak_ba = hub_stress_leak(ba);

    const uint32_t a_ps = us > 0 ? (uint32_t)((uint64_t)brx.recv * 1000000u / (uint64_t)us) : 0;
    const uint32_t b_ps = us > 0 ? (uint32_t)((uint64_t)arx.recv * 1000000u / (uint64_t)us) : 0;

    char *json = s_d4_json[xPortGetCoreID() & 1];
    const size_t cap = sizeof(s_d4_json[0]);
    size_t off = 0;
    off = hs_append(json, cap, off,
                    "{\"ms\":%u,\"slot\":%u,\"n\":%u,\"sram\":%u,"
                    "\"a2b\":{\"sent\":%u,\"recv\":%u,\"per_sec\":%u,\"kb\":%u,"
                    "\"full\":%u,\"empty\":%u,\"torn\":%u,\"seq_err\":%u,\"drain\":%u},"
                    "\"b2a\":{\"sent\":%u,\"recv\":%u,\"per_sec\":%u,\"kb\":%u,"
                    "\"full\":%u,\"empty\":%u,\"torn\":%u,\"seq_err\":%u,\"drain\":%u},"
                    "\"leak\":[%d,%d],\"us\":%u}",
                    (unsigned)ms, (unsigned)slot, (unsigned)n,
                    (unsigned)(slot * n * 2),
                    (unsigned)atx.sent, (unsigned)brx.recv, (unsigned)a_ps,
                    (unsigned)((uint64_t)a_ps * slot / 1024u),
                    (unsigned)atx.full, (unsigned)brx.empty,
                    (unsigned)brx.torn, (unsigned)brx.seq_err, (unsigned)drain_ab,
                    (unsigned)btx.sent, (unsigned)arx.recv, (unsigned)b_ps,
                    (unsigned)((uint64_t)b_ps * slot / 1024u),
                    (unsigned)btx.full, (unsigned)arx.empty,
                    (unsigned)arx.torn, (unsigned)arx.seq_err, (unsigned)drain_ba,
                    leak_ab, leak_ba, (unsigned)us);
    reply_json(ctx, NC4_CMD_HUB_RSP, json);

    nc_hub_destroy(ab);
    nc_hub_destroy(ba);
    s_duplex_busy = false;
}

// ── 0xF023 HUB_SINGLE：單核（同一任務）交換，量 API 本身成本 ──
#define NC4_CMD_HUB_SINGLE  0xF023

static char s_single_json[2][1000];

static void __attribute__((unused)) on_hub_single(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (s_duplex_busy) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"busy\"}");
        return;
    }
    s_duplex_busy = true;

    uint32_t iters = 20000;
    if (f->len >= 4) {
        iters = (uint32_t)f->data[0] | ((uint32_t)f->data[1] << 8) |
                ((uint32_t)f->data[2] << 16) | ((uint32_t)f->data[3] << 24);
    }
    if (iters < 1000) {
        iters = 1000;
    }
    if (iters > 100000) {
        iters = 100000;
    }

    // mode bit0=1：純 copy；bit1=1：純位址交換（完全不搬資料，只寫/讀 4 B 序號）。
    uint16_t mode = 0;
    if (f->len >= 6) {
        mode = (uint16_t)(f->data[4] | (f->data[5] << 8));
    }

    static const uint16_t sizes[] = { 16, 64, 256, 1024, 4096, 16384, 32768 };
    char *json = s_single_json[xPortGetCoreID() & 1];
    const size_t cap = sizeof(s_single_json[0]);
    size_t off = 0;
    bool first = true;
    off = hs_append(json, cap, off, "{\"iters\":%u,\"mode\":\"%s\",\"cases\":[",
                    (unsigned)iters,
                    (mode & 2) ? "pointer" : ((mode & 1) ? "copy" : "fill+verify"));

    for (size_t c = 0; c < sizeof(sizes) / sizeof(sizes[0]); c++) {
        const uint32_t sz = sizes[c];
        nc_hub_t *h = nc_hub_create("sgl", sz, 2, NC_HUB_SRAM, 64);
        if (h == NULL) {
            off = hs_append(json, cap, off, "%s{\"slot\":%u,\"err\":\"hub\"}",
                            first ? "" : ",", (unsigned)sz);
            first = false;
            continue;
        }
        uint8_t *src = NULL;
        uint8_t *dst = NULL;
        if ((mode & 1) != 0 && (mode & 2) == 0) {
            const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA | MALLOC_CAP_8BIT;
            src = heap_caps_aligned_alloc(64, sz, caps);
            dst = heap_caps_aligned_alloc(64, sz, caps);
            if (src == NULL || dst == NULL) {
                free(src);
                free(dst);
                off = hs_append(json, cap, off, "%s{\"slot\":%u,\"err\":\"nomem\"}",
                                first ? "" : ",", (unsigned)sz);
                first = false;
                nc_hub_destroy(h);
                continue;
            }
            memset(src, 0xA5, sz);
        }

        uint32_t torn = 0;
        const int64_t t0 = esp_timer_get_time();
        for (uint32_t i = 1; i <= iters; i++) {
            uint8_t *p = nc_hub_write_begin(h);
            if (p == NULL) {
                torn++;
                continue;
            }
            if ((mode & 2) != 0) {
                memcpy(p, &i, sizeof(i));      // 只寫序號，不搬 payload
            } else if ((mode & 1) != 0) {
                memcpy(p, src, sz);
            } else {
                memcpy(p, &i, sizeof(i));
                memset(p + sizeof(i), (uint8_t)i, sz - sizeof(i));
            }
            nc_hub_write_commit(h);

            uint32_t gen = 0;
            uint8_t *q = nc_hub_read_begin_gen(h, &gen);
            if (q == NULL) {
                torn++;
                continue;
            }
            if ((mode & 2) != 0) {
                uint32_t v = 0;
                memcpy(&v, q, sizeof(v));
                if (v != i) {
                    torn++;
                }
            } else if ((mode & 1) != 0) {
                memcpy(dst, q, sz);
            } else {
                uint32_t v = 0;
                memcpy(&v, q, sizeof(v));
                const uint32_t w32 = (uint32_t)(uint8_t)v * 0x01010101u;
                for (size_t k = sizeof(v); k + sizeof(uint32_t) <= sz; k += sizeof(uint32_t)) {
                    if (*(const uint32_t *)(const void *)(q + k) != w32) {
                        torn++;
                        break;
                    }
                }
                if (gen != v) {
                    torn++;
                }
            }
            nc_hub_read_end(h);
            if ((i & 0x1FF) == 0) {
                vTaskDelay(1);   // 單核長跑也要餵 idle（TWDT）
            }
        }
        free(src);
        free(dst);
        const int64_t us = esp_timer_get_time() - t0;
        const uint32_t ps = us > 0 ? (uint32_t)((uint64_t)iters * 1000000u / (uint64_t)us) : 0;
        const uint32_t mbs = us > 0 ? (uint32_t)((uint64_t)iters * sz / (uint64_t)us) : 0;
        off = hs_append(json, cap, off,
                        "%s{\"slot\":%u,\"per_sec\":%u,\"mbps\":%u,\"us\":%u,\"torn\":%u}",
                        first ? "" : ",", (unsigned)sz, (unsigned)ps, (unsigned)mbs,
                        (unsigned)us, (unsigned)torn);
        first = false;
        nc_hub_destroy(h);
    }

    off = hs_append(json, cap, off, "]}");
    reply_json(ctx, NC4_CMD_HUB_RSP, json);
    s_duplex_busy = false;
}

// ── 0xF024 HUB_MESH：N 個任務 all-to-all，每對一條單向 hub ──
// payload = [u32 ms][u16 nodes][u16 slot]；nodes 2–6（6 → 30 條鏈）。
#define NC4_CMD_HUB_MESH  0xF024
#define MESH_MAX_NODES    6

typedef struct {
    nc_hub_t *out[MESH_MAX_NODES];
    nc_hub_t *in[MESH_MAX_NODES];
    uint32_t seq[MESH_MAX_NODES];
    uint32_t expect[MESH_MAX_NODES];
    uint32_t sent, recv, full, empty, torn, seq_err;
    uint32_t idx, nodes;
    volatile bool *start;
    volatile bool *stop;
    volatile bool *done;
} mesh_node_t;

static mesh_node_t s_mesh[MESH_MAX_NODES];
static nc_hub_t *s_mesh_hub[MESH_MAX_NODES][MESH_MAX_NODES];
static volatile bool s_mesh_done[MESH_MAX_NODES];
static char s_mesh_json[2][1000];

static void mesh_task(void *arg)
{
    mesh_node_t *e = arg;
    while (!*e->start) {
        vTaskDelay(1);
    }
    size_t sz = 0;
    for (uint32_t j = 0; j < e->nodes; j++) {
        if (j != e->idx) {
            sz = nc_hub_slot_size(e->out[j]);
            break;
        }
    }
    uint32_t spins = 0;
    while (!*e->stop) {
        for (uint32_t j = 0; j < e->nodes; j++) {
            if (j == e->idx) {
                continue;
            }
            uint8_t *p = nc_hub_write_begin(e->out[j]);
            if (p != NULL) {
                const uint32_t v = e->seq[j]++;
                memcpy(p, &v, sizeof(v));
                memset(p + sizeof(v), (uint8_t)v, sz - sizeof(v));
                nc_hub_write_commit(e->out[j]);
                e->sent++;
            } else {
                e->full++;
            }

            uint8_t *q = nc_hub_read_begin(e->in[j]);
            if (q != NULL) {
                uint32_t v = 0;
                memcpy(&v, q, sizeof(v));
                const uint32_t w32 = (uint32_t)(uint8_t)v * 0x01010101u;
                for (size_t k = sizeof(v); k + sizeof(uint32_t) <= sz; k += sizeof(uint32_t)) {
                    if (*(const uint32_t *)(const void *)(q + k) != w32) {
                        e->torn++;
                        break;
                    }
                }
                if (v != e->expect[j]) {
                    e->seq_err++;
                }
                e->expect[j] = v + 1;
                nc_hub_read_end(e->in[j]);
                e->recv++;
            } else {
                e->empty++;
            }
        }
        // 6 節點 = 每核 3 個 prio-1 任務；太晚讓出會餓死 idle → TWDT。
        if ((++spins & 0x3F) == 0) {
            vTaskDelay(1);
        }
    }
    *e->done = true;
    vTaskDelete(NULL);
}

static void __attribute__((unused)) on_hub_mesh(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (s_duplex_busy) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"busy\"}");
        return;
    }
    s_duplex_busy = true;

    uint32_t ms = 2000;
    uint32_t nodes = 4;
    uint32_t slot = 256;
    if (f->len >= 4) {
        ms = (uint32_t)f->data[0] | ((uint32_t)f->data[1] << 8) |
             ((uint32_t)f->data[2] << 16) | ((uint32_t)f->data[3] << 24);
    }
    if (f->len >= 6) {
        nodes = (uint16_t)(f->data[4] | (f->data[5] << 8));
    }
    if (f->len >= 8) {
        slot = (uint16_t)(f->data[6] | (f->data[7] << 8));
    }
    if (ms < 500) ms = 500;
    if (ms > 15000) ms = 15000;
    if (nodes < 2) nodes = 2;
    if (nodes > MESH_MAX_NODES) nodes = MESH_MAX_NODES;
    if (slot < 64) slot = 64;
    if (slot > 2048) slot = 2048;

    memset(s_mesh_hub, 0, sizeof(s_mesh_hub));
    bool ok = true;
    for (uint32_t i = 0; i < nodes && ok; i++) {
        for (uint32_t j = i + 1; j < nodes; j++) {
            s_mesh_hub[i][j] = nc_hub_create("mesh", slot, 4, NC_HUB_SRAM, 64);
            s_mesh_hub[j][i] = nc_hub_create("mesh", slot, 4, NC_HUB_SRAM, 64);
            if (s_mesh_hub[i][j] == NULL || s_mesh_hub[j][i] == NULL) {
                ok = false;
                break;
            }
        }
    }
    if (!ok) {
        for (uint32_t i = 0; i < MESH_MAX_NODES; i++) {
            for (uint32_t j = 0; j < MESH_MAX_NODES; j++) {
                if (s_mesh_hub[i][j] != NULL) {
                    nc_hub_destroy(s_mesh_hub[i][j]);
                    s_mesh_hub[i][j] = NULL;
                }
            }
        }
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"nomem\"}");
        s_duplex_busy = false;
        return;
    }

    volatile bool start = false;
    volatile bool stop = false;
    TaskHandle_t th[MESH_MAX_NODES] = { 0 };
    for (uint32_t i = 0; i < nodes; i++) {
        memset(&s_mesh[i], 0, sizeof(s_mesh[i]));
        s_mesh[i].idx = i;
        s_mesh[i].nodes = nodes;
        s_mesh[i].start = &start;
        s_mesh[i].stop = &stop;
        s_mesh[i].done = &s_mesh_done[i];
        s_mesh_done[i] = false;
        for (uint32_t j = 0; j < nodes; j++) {
            if (j == i) {
                continue;
            }
            s_mesh[i].out[j] = s_mesh_hub[i][j];
            s_mesh[i].in[j] = s_mesh_hub[j][i];
            s_mesh[i].seq[j] = 1;
            s_mesh[i].expect[j] = 1;
        }
        // prio 0（與 idle 同級）：多任務時仍能靠 time slicing 保證 idle 執行，
        // 避免 6 節點長跑時 TWDT 餓死。
        xTaskCreatePinnedToCore(mesh_task, "mesh", 4096, &s_mesh[i], 0, &th[i], (int)(i & 1));
        if (th[i] == NULL) {
            s_mesh_done[i] = true;   // 建立失敗：不要讓 handler 等不到 done
        }
    }

    const int64_t t0 = esp_timer_get_time();
    start = true;
    vTaskDelay(pdMS_TO_TICKS(ms));
    stop = true;
    const int64_t us = esp_timer_get_time() - t0;
    for (uint32_t i = 0; i < nodes; i++) {
        while (!s_mesh_done[i]) {
            vTaskDelay(1);
        }
    }

    uint32_t sent = 0, recv = 0, full = 0, empty = 0, torn = 0, order = 0;
    for (uint32_t i = 0; i < nodes; i++) {
        sent += s_mesh[i].sent;
        recv += s_mesh[i].recv;
        full += s_mesh[i].full;
        empty += s_mesh[i].empty;
        torn += s_mesh[i].torn;
        order += s_mesh[i].seq_err;
    }
    int leak = 0;
    for (uint32_t i = 0; i < nodes; i++) {
        for (uint32_t j = 0; j < nodes; j++) {
            if (i == j || s_mesh_hub[i][j] == NULL) {
                continue;
            }
            while (nc_hub_read_begin(s_mesh_hub[i][j]) != NULL) {
                nc_hub_read_end(s_mesh_hub[i][j]);
            }
            leak += hub_stress_leak(s_mesh_hub[i][j]);
        }
    }

    const uint32_t ps = us > 0 ? (uint32_t)((uint64_t)recv * 1000000u / (uint64_t)us) : 0;
    const uint32_t mbs = us > 0 ? (uint32_t)((uint64_t)recv * slot / (uint64_t)us) : 0;

    char *json = s_mesh_json[xPortGetCoreID() & 1];
    const size_t cap = sizeof(s_mesh_json[0]);
    size_t off = 0;
    off = hs_append(json, cap, off,
                    "{\"ms\":%u,\"nodes\":%u,\"slot\":%u,\"links\":%u,"
                    "\"sent\":%u,\"recv\":%u,\"per_sec\":%u,\"mbps\":%u,"
                    "\"full\":%u,\"empty\":%u,\"torn\":%u,\"order\":%u,"
                    "\"leak\":%d,\"us\":%u}",
                    (unsigned)ms, (unsigned)nodes, (unsigned)slot,
                    (unsigned)(nodes * (nodes - 1)),
                    (unsigned)sent, (unsigned)recv, (unsigned)ps, (unsigned)mbs,
                    (unsigned)full, (unsigned)empty, (unsigned)torn, (unsigned)order,
                    leak, (unsigned)us);
    reply_json(ctx, NC4_CMD_HUB_RSP, json);

    for (uint32_t i = 0; i < MESH_MAX_NODES; i++) {
        for (uint32_t j = 0; j < MESH_MAX_NODES; j++) {
            if (s_mesh_hub[i][j] != NULL) {
                nc_hub_destroy(s_mesh_hub[i][j]);
                s_mesh_hub[i][j] = NULL;
            }
        }
    }
    s_duplex_busy = false;
}

// ── 0xF025–0xF027：執行期 GPIO 設定／讀寫（兩板接線測試用）──
//
// 為什麼要這幾支：板子接好之後 GPIO0/EN 可能被拉住，重燒要拔線；
// 有了這幾支就可以經 USB 直接配置／讀寫任何 GPIO，唔使改 hardware.json 再 reboot。
// payload：
//   CFG  [pin:u8][mode:u8 0=out 1=in][pull:u8 0=none 1=up 2=down][level:u8]
//   SET  [pin:u8][level:u8]
//   GET  [n:u8][pin:u8 ...]  → {"levels":[...]}
#define NC4_CMD_GPIO_CFG  0xF025
#define NC4_CMD_GPIO_SET  0xF026
#define NC4_CMD_GPIO_GET  0xF027

static bool gpio_pin_ok(int pin)
{
    // 19/20 = USB D-/D+；唔好碰。其餘 0..48 留給測試。
    return pin >= 0 && pin <= 48 && pin != 19 && pin != 20;
}

// ── 0xF050 CPU_BURN：native C 版本的 LCG 迴圈 ──
// 用嚟同外掛 wasm 模組做「同 workload」對照（見 docs/03_notes/module-adoption.md）。
// payload: iters(u32)；回 0xF004 {"iters":N,"us":X,"sum":Y}
#define NC4_CMD_CPU_BURN 0xF050
// ── 0xF05E SD_ID：卡身份＋能力（CID／CSD／SSR；診斷「卡體質」）──
#define NC4_CMD_SD_ID 0xF05E
static void __attribute__((unused)) on_sd_id(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    nc_drv_sd_id_t id;
    if (!nc_drv_sd_id(&id)) {
        reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"sd not mounted\"}");
        return;
    }
    // CID 產品名 8 chars（可能含空格）；只保留 printable ASCII 落 JSON。
    char name[9];
    for (int i = 0; i < 8; i++) {
        const char c = id.name[i];
        name[i] = (c >= 0x20 && c <= 0x7E && c != '"' && c != '\\') ? c : '?';
    }
    name[8] = 0;
    const int month = id.date & 0x0F;            // SD_CID_MDT: [11:8] month
    const int year = 2000 + (id.date >> 4);      //             [19:12] year-2000
    char js[448];
    snprintf(js, sizeof(js),
             "{\"mfg\":%d,\"oem\":%d,\"name\":\"%s\",\"rev\":%d,\"serial\":%d,"
             "\"mfg_date\":\"%04d-%02d\",\"tr_speed\":%d,\"cmd_class\":%d,"
             "\"csd_ver\":%d,\"max_freq_khz\":%d,\"real_freq_khz\":%d,"
             "\"uhs1\":%d,\"bus_log2\":%d,"
             "\"ssr\":{\"au_kb\":%u,\"erase_au\":%u,\"erase_to_s\":%u,"
             "\"erase_off_s\":%u,\"discard\":%d,\"fule\":%d}}",
             id.mfg_id, id.oem_id, name, id.revision, id.serial,
             year, month, id.tr_speed, id.cmd_class, id.csd_ver,
             id.max_freq_khz, id.real_freq_khz, id.is_uhs1 ? 1 : 0,
             id.log_bus_width, (unsigned)id.ssr_alloc_unit_kb,
             (unsigned)id.ssr_erase_size_au, (unsigned)id.ssr_erase_timeout,
             (unsigned)id.ssr_erase_offset, id.ssr_discard ? 1 : 0,
             id.ssr_fule ? 1 : 0);
    reply_json(ctx, NC4_CMD_DEV_RSP, js);
}

// ── 0xF05F CPU_LOAD：背景 spinner 搶 CPU（量「資源被搶」對 SD 速度嘅影響）──
// payload（全部可省）：[core:u8 0/1][secs:u8][duty_pct:u8 1-100]
// 用嚟回答「SD 慢係唔係有其他 task 搶資源」：故意喺指定 core 加負載再量 SD。
// 唔會霸死 IDLE（每 ~1 ms 讓一次），避免 TWDT panic；到時自動刪 task。
#define NC4_CMD_CPU_LOAD 0xF05F
static volatile bool     s_load_run;
static volatile int      s_load_core = 1;
static volatile int64_t  s_load_end_us;

static void cpu_load_task(void *arg)
{
    const uint32_t duty = (uint32_t)(uintptr_t)arg;   // 1..100
    const int64_t busy_us = (int64_t)duty * 10;       // duty% of 1 ms
    volatile uint32_t v = 1;
    while (s_load_run) {
        if (esp_timer_get_time() >= s_load_end_us) {
            break;
        }
        const int64_t t0 = esp_timer_get_time();
        while (s_load_run && (esp_timer_get_time() - t0) < busy_us) {
            v = v * 1664525u + 1013904223u;
            __asm__ volatile("" : "+r"(v));
        }
        vTaskDelay(1);           // 每 1 ms 讓一次，唔好霸死 IDLE（撞 TWDT）
    }
    s_load_run = false;
    vTaskDelete(NULL);
}

static void __attribute__((unused)) on_cpu_load(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    const int core = (f->len >= 1) ? (f->data[0] ? 1 : 0) : 1;
    const uint32_t secs = (f->len >= 2 && f->data[1] > 0) ? f->data[1] : 5u;
    const uint32_t duty = (f->len >= 3 && f->data[2] >= 1 && f->data[2] <= 100)
                              ? f->data[2] : 80u;
    s_load_run = false;
    vTaskDelay(pdMS_TO_TICKS(3));    // 等上一個 spinner 收工
    s_load_run = true;
    s_load_core = core;
    s_load_end_us = esp_timer_get_time() + (int64_t)secs * 1000000;
    BaseType_t ok = xTaskCreatePinnedToCore(cpu_load_task, "cpuload", 4096,
                                            (void *)(uintptr_t)duty, 9, NULL, core);
    if (ok != pdPASS) {
        s_load_run = false;
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"task\"}");
        return;
    }
    char js[96];
    snprintf(js, sizeof(js), "{\"started\":1,\"core\":%d,\"secs\":%u,\"duty\":%u}",
             core, (unsigned)secs, (unsigned)duty);
    reply_json(ctx, NC4_CMD_HUB_RSP, js);
}

static void __attribute__((unused)) on_cpu_burn(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    uint32_t iters = 50000;
    if (f->len >= 4) {
        iters = (uint32_t)f->data[0] | ((uint32_t)f->data[1] << 8) |
                ((uint32_t)f->data[2] << 16) | ((uint32_t)f->data[3] << 24);
    }
    if (iters == 0) {
        iters = 1;
    }
    if (iters > 5000000u) {
        iters = 5000000u;
    }
    // 同 wasm 版公平對照：v 留在 register（wasm locals 都係 register/stack），
    // 用 empty asm 阻止編譯器把整個迴圈收成 closed-form。
    uint32_t v = 1;
    const int64_t t0 = esp_timer_get_time();
    for (uint32_t i = 0; i < iters; i++) {
        v = v * 1664525u + 1013904223u;
        __asm__ volatile("" : "+r"(v));
    }
    const int64_t us = esp_timer_get_time() - t0;
    char json[128];
    snprintf(json, sizeof(json), "{\"iters\":%u,\"us\":%lld,\"sum\":%u}",
             (unsigned)iters, (long long)us, (unsigned)v);
    reply_json(ctx, NC4_CMD_HUB_RSP, json);
}

static void __attribute__((unused)) on_gpio_cfg(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (f->len < 4) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"args\"}");
        return;
    }
    const int pin = f->data[0];
    const int mode = f->data[1];
    const int pull = f->data[2];
    const int level = f->data[3];
    if (!gpio_pin_ok(pin) || mode > 1 || pull > 2) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"pin\"}");
        return;
    }
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << pin),
        .mode = mode ? GPIO_MODE_INPUT : GPIO_MODE_OUTPUT,
        .pull_up_en = (pull == 1) ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,
        .pull_down_en = (pull == 2) ? GPIO_PULLDOWN_ENABLE : GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    const esp_err_t e = gpio_config(&io);
    if (e == ESP_OK && mode == 0) {
        gpio_set_level(pin, level ? 1 : 0);
    }
    char json[96];
    snprintf(json, sizeof(json),
             "{\"pin\":%d,\"mode\":\"%s\",\"pull\":%d,\"level\":%d,\"err\":\"%s\"}",
             pin, mode ? "in" : "out", pull, gpio_get_level(pin), esp_err_to_name(e));
    reply_json(ctx, NC4_CMD_HUB_RSP, json);
}

static void __attribute__((unused)) on_gpio_set(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (f->len < 2) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"args\"}");
        return;
    }
    const int pin = f->data[0];
    const int level = f->data[1];
    if (!gpio_pin_ok(pin)) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"pin\"}");
        return;
    }
    gpio_set_level(pin, level ? 1 : 0);
    char json[64];
    snprintf(json, sizeof(json), "{\"pin\":%d,\"level\":%d}", pin, gpio_get_level(pin));
    reply_json(ctx, NC4_CMD_HUB_RSP, json);
}

static void __attribute__((unused)) on_gpio_get(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (f->len < 1) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"args\"}");
        return;
    }
    const int n = f->data[0];
    if (n < 1 || n > 16 || (int)f->len < 1 + n) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"args\"}");
        return;
    }
    char json[256];
    size_t off = 0;
    off += snprintf(json + off, sizeof(json) - off, "{\"n\":%d,\"levels\":[", n);
    for (int i = 0; i < n; i++) {
        const int pin = f->data[1 + i];
        if (!gpio_pin_ok(pin)) {
            off += snprintf(json + off, sizeof(json) - off, "%s-1", i ? "," : "");
        } else {
            off += snprintf(json + off, sizeof(json) - off, "%s%d", i ? "," : "",
                            gpio_get_level(pin));
        }
    }
    snprintf(json + off, sizeof(json) - off, "]}");
    reply_json(ctx, NC4_CMD_HUB_RSP, json);
}

// ── 0xF037：nc_hw 的 resource/claim 表（hw_gpio owner 已喺 2026-12-18 退役；
// 舊 0xF03E GPIO command／0xF036 snapshot 一併移除，唔再扮有 gpio owner）──
#define NC4_CMD_HW_INFO  0xF037

static void __attribute__((unused)) on_hw_info(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    char j[768];
    (void)nc_hw_json(j, sizeof(j));
    reply_json(ctx, NC4_CMD_HUB_RSP, j);
}

// nc_wifi 在 main 元件；test_action 不 reverse-depend main，所以這裡只宣告用到的介面。
// 未編入 WiFi 時 nc_wifi.c 仍有同名 stub（回 not_supported），所以不用 #if。
int       nc_wifi_cred_count(void);
esp_err_t nc_wifi_cred_add(const char *ssid, const char *pw);
esp_err_t nc_wifi_cred_remove(const char *ssid);
esp_err_t nc_wifi_cred_clear(void);
size_t    nc_wifi_cred_json(char *buf, size_t cap);

#define NC4_CMD_PWM_STAY  0xF03C
#define NC4_CMD_PWM_ZERO  0xF03D

static void pwm_report(nc4_ctx_t *ctx, int idx, esp_err_t e)
{
    char j[128];
    snprintf(j, sizeof(j), "{\"idx\":%d,\"duty\":%u,\"err\":\"%s\"}",
             idx, (unsigned)nc_pwm_drv_get(idx), esp_err_to_name(e));
    reply_json(ctx, NC4_CMD_HUB_RSP, j);
}

static void __attribute__((unused)) on_pwm_stay(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (f->len < 1) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"args\"}");
        return;
    }
    const int idx = f->data[0];
    pwm_report(ctx, idx, nc_pwm_drv_stay(idx));
}

static void __attribute__((unused)) on_pwm_zero(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (f->len < 1) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"args\"}");
        return;
    }
    const int idx = f->data[0];
    pwm_report(ctx, idx, nc_pwm_drv_zero(idx));
}

#define NC4_CMD_UART_INFO 0xF03B

static void __attribute__((unused)) on_uart_info(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    char j[160];
    snprintf(j, sizeof(j), "{\"ready\":%d,\"port\":%d,\"baud\":%u}",
             nc_uart_drv_ready() ? 1 : 0, nc_uart_drv_port(),
             (unsigned)nc_uart_drv_baud());
    reply_json(ctx, NC4_CMD_HUB_RSP, j);
}

// ── 0xF040／0xF041 NETBENCH：網絡 RX 真實統計 ──
//
// 主機連續送 [seq u32] + payload；每幀 handler 只記帳，不假裝成功：
//   frames／bytes／seq_max／lost／ooo／elapsed
// 主機最後送 op=2 取 result，跟實際送出的 seq 對照。
#define NC4_CMD_NETBENCH        0xF040
#define NC4_CMD_NETBENCH_RESULT 0xF041

static struct {
    bool     active;
    uint32_t frames;
    uint32_t bytes;
    uint32_t seq_max;
    uint32_t last_seq;
    uint32_t lost;
    uint32_t ooo;
    int64_t  t0_us;
    int64_t  t1_us;
} s_nb;

static uint32_t nb_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void __attribute__((unused)) on_netbench(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (f->len < 1) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"args\"}");
        return;
    }
    const uint8_t op = f->data[0];
    if (op == 0) {
        memset(&s_nb, 0, sizeof(s_nb));
        s_nb.active = true;
        s_nb.t0_us = esp_timer_get_time();
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"started\":1}");
        return;
    }
    if (op == 1 || op == 3) {
        if (f->len < 5) {
            reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"seq\"}");
            return;
        }
        if (!s_nb.active) {
            s_nb.active = true;
            s_nb.t0_us = esp_timer_get_time();
        }
        const uint32_t seq = nb_u32(&f->data[1]);
        if (s_nb.frames == 0) {
            s_nb.seq_max = seq;
            s_nb.last_seq = seq;
        } else if (seq > s_nb.last_seq + 1u) {
            s_nb.lost += seq - s_nb.last_seq - 1u;
            s_nb.last_seq = seq;
        } else if (seq <= s_nb.last_seq) {
            s_nb.ooo++;
        } else {
            s_nb.last_seq = seq;
        }
        if (seq > s_nb.seq_max) {
            s_nb.seq_max = seq;
        }
        s_nb.frames++;
        s_nb.bytes += (uint32_t)(f->len - 5u);
        s_nb.t1_us = esp_timer_get_time();
        if (op == 1) {
            char j[80];
            snprintf(j, sizeof(j), "{\"seq\":%u,\"n\":%u}", (unsigned)seq,
                     (unsigned)s_nb.frames);
            reply_json(ctx, NC4_CMD_HUB_RSP, j);
        }
        return;
    }
    if (op == 2) {
        s_nb.active = false;
        const uint64_t us = (s_nb.t1_us > s_nb.t0_us) ?
                            (uint64_t)(s_nb.t1_us - s_nb.t0_us) : 0;
        const uint32_t expected = s_nb.seq_max + 1u;
        const uint32_t missing = (expected > s_nb.frames) ? expected - s_nb.frames : 0;
        const double rate = (us != 0) ? (double)s_nb.frames * 1000000.0 / (double)us : 0.0;
        const double kbps = (us != 0) ? (double)s_nb.bytes * 1000000.0 / (double)us / 1024.0 : 0.0;
        char j[320];
        snprintf(j, sizeof(j),
                 "{\"frames\":%u,\"bytes\":%u,\"seq_max\":%u,\"expected\":%u,"
                 "\"lost\":%u,\"missing\":%u,\"ooo\":%u,\"us\":%llu,"
                 "\"rate\":%.1f,\"kbps\":%.2f}",
                 (unsigned)s_nb.frames, (unsigned)s_nb.bytes, (unsigned)s_nb.seq_max,
                 (unsigned)expected, (unsigned)s_nb.lost, (unsigned)missing,
                 (unsigned)s_nb.ooo, (unsigned long long)us, rate, kbps);
        reply_json(ctx, NC4_CMD_HUB_RSP, j);
        return;
    }
    reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"op\"}");
}

// ── 0xF039–0xF03A：PWM（LEDC）測試 ──
#define NC4_CMD_PWM_SET   0xF039
#define NC4_CMD_PWM_INFO  0xF03A

static void __attribute__((unused)) on_pwm_set(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (f->len < 4) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"args\"}");
        return;
    }
    const int idx = f->data[0];
    const uint32_t duty = (uint32_t)f->data[1] | ((uint32_t)f->data[2] << 8) |
                          ((uint32_t)f->data[3] << 16);
    const esp_err_t e = nc_pwm_drv_set(idx, duty);
    char j[128];
    snprintf(j, sizeof(j), "{\"idx\":%d,\"count\":%d,\"duty\":%u,\"err\":\"%s\"}",
             idx, nc_pwm_drv_count(), (unsigned)nc_pwm_drv_get(idx),
             esp_err_to_name(e));
    reply_json(ctx, NC4_CMD_HUB_RSP, j);
}

static void __attribute__((unused)) on_pwm_info(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    char j[256];
    int off = snprintf(j, sizeof(j), "{\"count\":%d,\"duty\":[", nc_pwm_drv_count());
    for (int i = 0; i < nc_pwm_drv_count() && off > 0 && (size_t)off < sizeof(j); i++) {
        off += snprintf(j + off, sizeof(j) - (size_t)off, "%s%u", i ? "," : "",
                        (unsigned)nc_pwm_drv_get(i));
    }
    if (off > 0 && (size_t)off + 2 < sizeof(j)) {
        j[off++] = ']';
        j[off++] = '}';
        j[off] = '\0';
    }
    reply_json(ctx, NC4_CMD_HUB_RSP, j);
}

// ── 0xF038：Wi-Fi 憑證管理（最多 10 組；只回 SSID，不回密碼）──
//   [0] list
//   [1][ssid_len][ssid][pw_len][pw] add/update
//   [2][ssid_len][ssid] remove
//   [3] clear
#define NC4_CMD_WIFI_CRED  0xF038

static void __attribute__((unused)) on_wifi_cred(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (f->len < 1) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"args\"}");
        return;
    }
    const uint8_t op = f->data[0];
    esp_err_t e = ESP_OK;
    if (op == 0) {
        /* list */
    } else if (op == 1) {
        if (f->len < 3) {
            reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"args\"}");
            return;
        }
        const int sl = f->data[1];
        if (sl < 1 || sl > 32 || 2 + sl >= f->len) {
            reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"ssid\"}");
            return;
        }
        char ssid[33];
        memcpy(ssid, f->data + 2, (size_t)sl);
        ssid[sl] = '\0';
        const int off = 2 + sl;
        const int pl = f->data[off];
        if (pl < 0 || pl > 64 || off + 1 + pl > f->len) {
            reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"pw\"}");
            return;
        }
        char pw[65];
        memcpy(pw, f->data + off + 1, (size_t)pl);
        pw[pl] = '\0';
        e = nc_wifi_cred_add(ssid, pw);
    } else if (op == 2) {
        if (f->len < 3) {
            reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"args\"}");
            return;
        }
        const int sl = f->data[1];
        if (sl < 1 || sl > 32 || 2 + sl > f->len) {
            reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"ssid\"}");
            return;
        }
        char ssid[33];
        memcpy(ssid, f->data + 2, (size_t)sl);
        ssid[sl] = '\0';
        e = nc_wifi_cred_remove(ssid);
    } else if (op == 3) {
        e = nc_wifi_cred_clear();
    } else {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"op\"}");
        return;
    }
    // 唔好 j[512] + out[640] 兩份同時上棧：decode 任務棧只有幾 KB。
    char out[640];
    const int pre = snprintf(out, sizeof(out), "{\"err\":\"%s\",\"cred\":",
                             esp_err_to_name(e));
    if (pre < 0 || (size_t)pre >= sizeof(out) - 2) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"trunc\"}");
        return;
    }
    size_t n = nc_wifi_cred_json(out + pre, sizeof(out) - (size_t)pre - 2);
    if (n == 0) {
        n = (size_t)snprintf(out + pre, sizeof(out) - (size_t)pre,
                             "{\"count\":0,\"ssids\":[]}");
    }
    if (pre + (int)n + 1 < (int)sizeof(out)) {
        out[pre + (int)n] = '}';
        out[pre + (int)n + 1] = '\0';
    }
    reply_json(ctx, NC4_CMD_HUB_RSP, out);
}

// ── 0xF028–0xF02A：ESP-NOW 測試（S3 WiFi；P4 冇 radio）──
//
// 為什麼要有這幾支：ESP-NOW 唔需要連 AP，但需要 WiFi radio 起來、固定頻道。
// 兩端要同頻道；broadcast peer 用 FF:FF:FF:FF:FF:FF。
// payload：
//   INIT  [ch:u8]（0 → 1）
//   SEND  [len:u8][data]（1..250）
//   STATS 無
#if NC_HAVE_ESPNOW
#define NC4_CMD_ESPNOW_INIT   0xF028
#define NC4_CMD_ESPNOW_SEND   0xF029
#define NC4_CMD_ESPNOW_STATS  0xF02A
#define NC4_CMD_ESPNOW_INJECT 0xF02B
#define NC4_CMD_ESPNOW_PEER   0xF02F

static bool s_now_ready;
static uint8_t s_now_ch;
static volatile uint32_t s_now_rx, s_now_tx_ok, s_now_tx_fail, s_now_bad;
static volatile int s_now_last_len, s_now_last_rssi;
static uint8_t s_now_last_mac[6];
static uint8_t s_now_last[32];
static volatile int s_now_last_n;
static nc4_parser_t *s_now_parser;
static uint8_t s_now_ring[64];

#define NOW_MTU       250
#define NOW_Q_LEN     8
#define NOW_TXQ_LEN   16
#define NOW_PEER_MAX  4
#define NOW_DEDUP_N   8
#define NOW_DEDUP_MS  20

typedef struct {
    uint8_t src[6];                 // 來自邊個 MAC（reply 要單播返佢）
    uint16_t len;
    uint8_t data[NOW_MTU];
} now_msg_t;

typedef struct {
    uint8_t dst[6];
    uint16_t len;
    uint8_t data[NOW_MTU];
} now_txmsg_t;

static QueueHandle_t s_now_q;       // RX：Wi-Fi callback → now_task
static QueueHandle_t s_now_txq;     // TX：任何 context → now_tx_task
static TaskHandle_t s_now_task;
static TaskHandle_t s_now_tx_task;
static volatile uint32_t s_now_drop;      // RX queue 滿
static volatile uint32_t s_now_parse;     // nc4_parser_frame 次數（診斷風暴）
static volatile uint32_t s_now_link_calls, s_now_reply_calls;  // 兩個出口各被叫幾次
static volatile uint32_t s_now_hello_rx, s_now_hello_tx;  // LAB hello（學 peer MAC）
static volatile void *s_now_reply_ra;   // 最後一次 now_reply_write 的呼叫者（診斷）
static volatile uint32_t s_now_txq_drop;  // TX queue 滿
static volatile uint32_t s_now_dup;       // 去重丟棄
static uint8_t s_now_peer[6];             // 最後 sender
static volatile bool s_now_peer_ok;
static volatile uint16_t s_now_peer_cid;  // 最後 sender 報上來的 cid（hello），0xFFFF=未知
static volatile uint16_t s_now_own_cid;   // 自己 cid（hello 用）
static uint8_t s_now_peers[NOW_PEER_MAX][6];
static uint16_t s_now_peers_cid[NOW_PEER_MAX];
static volatile uint32_t s_now_n_peers;

static const uint8_t k_now_bcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

// 去重：同樣內容嘅幀喺 20 ms 內只送一次（回覆風暴／重播保護）。
// 唯一 TX 出口係 now_tx_task，所以呢張表只有一個 writer。
static struct {
    uint32_t crc;
    TickType_t tick;
    uint8_t dst[6];
} s_now_sent[NOW_DEDUP_N];
static uint32_t s_now_sent_n;

static bool now_is_bcast(const uint8_t *mac)
{
    for (int i = 0; i < 6; i++) {
        if (mac[i] != 0xFF) {
            return false;
        }
    }
    return true;
}

// 記住 sender，reply 可以單播返佢（unicast 有 ACK/retry，broadcast 冇）。
static void now_note_peer(const uint8_t *mac)
{
    if (mac == NULL || now_is_bcast(mac)) {
        return;
    }
    memcpy(s_now_peer, mac, 6);
    s_now_peer_ok = true;
}

// 需要 unicast 之前先加 peer；一張細表避免重複 add（add 太多次會食 peer 額度）。
static void now_peer_ensure(const uint8_t *mac, uint16_t cid)
{
    if (mac == NULL || now_is_bcast(mac) || s_now_n_peers >= NOW_PEER_MAX) {
        return;
    }
    const uint32_t n = s_now_n_peers;
    for (uint32_t i = 0; i < n; i++) {
        if (memcmp(s_now_peers[i], mac, 6) == 0) {
            if (cid != 0xFFFF) {
                s_now_peers_cid[i] = cid;
            }
            return;
        }
    }
    esp_now_peer_info_t p;
    memset(&p, 0, sizeof(p));
    memcpy(p.peer_addr, mac, 6);
    p.channel = 0;
    p.ifidx = WIFI_IF_STA;
    p.encrypt = false;
    const esp_err_t e = esp_now_add_peer(&p);
    if (e == ESP_OK || e == ESP_ERR_ESPNOW_EXIST) {
        memcpy(s_now_peers[n], mac, 6);
        s_now_peers_cid[n] = cid;
        s_now_n_peers = n + 1;
    } else {
        ESP_LOGW(TAG, "esp_now_add_peer(%02x:%02x:%02x:%02x:%02x:%02x): %s",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], esp_err_to_name(e));
    }
}

// 唯一 TX 出口：任何 context 都只 enqueue，由 now_tx_task 做 esp_now_send。
// 舊版喺 RX task 的 handler 回覆路徑直接 call esp_now_send，實測一個 request
// 會放大幾百次 send callback（回覆風暴）；集中一個 TX 任務＋去重就唔會。
static int now_enqueue(const uint8_t *dst, const uint8_t *frame, size_t len)
{
    if (!s_now_ready || s_now_txq == NULL || dst == NULL || frame == NULL ||
        len == 0 || len > NOW_MTU) {
        return -1;
    }
    const uint32_t crc = esp_rom_crc32_le(0, frame, len);
    const TickType_t now = xTaskGetTickCount();
    for (uint32_t i = 0; i < s_now_sent_n && i < NOW_DEDUP_N; i++) {
        const uint32_t k = (s_now_sent_n - 1 - i) % NOW_DEDUP_N;
        if (s_now_sent[k].crc == crc && memcmp(s_now_sent[k].dst, dst, 6) == 0 &&
            (now - s_now_sent[k].tick) < pdMS_TO_TICKS(NOW_DEDUP_MS)) {
            s_now_dup++;
            return (int)len;        // 當成功（呼叫端唔需要重試），實際丟棄
        }
    }
    now_txmsg_t m;
    memcpy(m.dst, dst, 6);
    m.len = (uint16_t)len;
    memcpy(m.data, frame, len);
    if (xQueueSend(s_now_txq, &m, 0) != pdTRUE) {
        s_now_txq_drop++;
        return -1;
    }
    s_now_sent[s_now_sent_n % NOW_DEDUP_N].crc = crc;
    s_now_sent[s_now_sent_n % NOW_DEDUP_N].tick = now;
    memcpy(s_now_sent[s_now_sent_n % NOW_DEDUP_N].dst, dst, 6);
    s_now_sent_n++;
    return (int)len;
}

// 轉寄出口（router 用）：**有 peer 就逐個 unicast**（有 ACK／retry，可靠）；
// 未學到 peer 之前 fallback broadcast。兩隻 slave 就各送一份（另一隻會按
// ADDR 過濾丟棄），帶寬換可靠性。
static int now_link_write(void *arg, const uint8_t *frame, size_t len)
{
    (void)arg;
    __atomic_add_fetch(&s_now_link_calls, 1, __ATOMIC_RELAXED);
    const uint32_t n = s_now_n_peers;
    const uint16_t addr = (len >= 5) ? (uint16_t)(frame[3] | (frame[4] << 8)) : 0xFFFF;
    if (n == 0) {
        return now_enqueue(k_now_bcast, frame, len);
    }
    if (addr == 0xFFFF) {
        int rc = -1;
        for (uint32_t i = 0; i < n && i < NOW_PEER_MAX; i++) {
            if (now_enqueue(s_now_peers[i], frame, len) >= 0) {
                rc = (int)len;
            }
        }
        return rc;
    }
    // 單播：只送 cid 對得上的 peer（避免重複 airtime／撞 ACK）；冇就 broadcast
    //（舊映像／未報 cid 的 slave 仍然收得到）。
    for (uint32_t i = 0; i < n && i < NOW_PEER_MAX; i++) {
        if (s_now_peers_cid[i] == addr) {
            return now_enqueue(s_now_peers[i], frame, len);
        }
    }
    return now_enqueue(k_now_bcast, frame, len);
}

// 回覆出口（parser 用）：**一定要 esp_err_t**（nc4_send_fn 的契約）。
//   以前用 now_link_write（int 回 bytes）直接塞畀 parser → main.c 的
//   reply_send_tail() 把 200 幾 bytes 當成「非 ESP_OK」→ status 分頁
//   while(serr != ESP_OK) 重試 2 秒（每 1 ms 一次）→ 回覆風暴（真兇）。
static esp_err_t now_send_reply(void *arg, const uint8_t *frame, size_t len)
{
    (void)arg;
    s_now_reply_ra = __builtin_return_address(0);
    __atomic_add_fetch(&s_now_reply_calls, 1, __ATOMIC_RELAXED);
    const int n = now_enqueue(s_now_peer_ok ? s_now_peer : k_now_bcast, frame, len);
    return (n >= 0) ? ESP_OK : ESP_FAIL;
}

// 不在 Wi-Fi receive callback 裡 parse／send：callback 只 copy 入 queue；
// now_task 解析＋handler；handler 的回覆經 now_reply_write 入 TX queue。
static void now_task(void *arg)
{
    (void)arg;
    now_msg_t m;
    for (;;) {
        if (xQueueReceive(s_now_q, &m, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        now_note_peer(m.src);
        now_peer_ensure(m.src, (uint16_t)s_now_peer_cid);
        if (s_now_parser != NULL) {
            __atomic_add_fetch(&s_now_parse, 1, __ATOMIC_RELAXED);
            // 讓 core 喺 handler 內查「呢一幀的射頻來源 MAC」（FF 節流鍵用）。
            nc4_note_rx_source_mac(m.src);
            const esp_err_t e = nc4_parser_frame(s_now_parser, m.data, m.len);
            if (e != ESP_OK) {
                s_now_bad++;
            }
        }
    }
}

// TX 任務：逐幀送出（1 ms pacing ≈ 1000 幀/s；細 chunk OTA 夠用）。
static void now_tx_task(void *arg)
{
    (void)arg;
    now_txmsg_t m;
    const uint8_t hello[4] = { 'L', 'A', (uint8_t)(s_now_own_cid & 0xFF),
                               (uint8_t)(s_now_own_cid >> 8) };
    TickType_t last_hello = 0;
    for (;;) {
        // 定期廣播 hello：master 靠佢學 peer MAC；未學之前 forward 只能 broadcast，
        // hello 令新 slave 一上線就可以被 unicast 轉寄（收 ACK／retry）。
        const TickType_t now_tick = xTaskGetTickCount();
        if ((now_tick - last_hello) >= pdMS_TO_TICKS(1500)) {
            last_hello = now_tick;
            if (now_enqueue(k_now_bcast, hello, sizeof(hello)) >= 0) {
                s_now_hello_tx++;
            }
        // hello 收到嘅 peer 喺 TX task 補 add（WiFi callback context 唔可以 add_peer）
        if (s_now_peer_ok) {
            now_peer_ensure(s_now_peer, (uint16_t)s_now_peer_cid);
        }
        }
        if (xQueueReceive(s_now_txq, &m, pdMS_TO_TICKS(50)) != pdTRUE) {
            continue;
        }
        (void)esp_now_send(m.dst, m.data, m.len);
        vTaskDelay(1);
    }
}

static void now_start_tasks(void)
{
    if (s_now_q == NULL) {
        s_now_q = xQueueCreate(NOW_Q_LEN, sizeof(now_msg_t));
        if (s_now_q != NULL) {
            xTaskCreatePinnedToCore(now_task, "espnow_rx", 4096, NULL, 5, &s_now_task, 0);
        }
    }
    if (s_now_txq == NULL) {
        s_now_txq = xQueueCreate(NOW_TXQ_LEN, sizeof(now_txmsg_t));
        if (s_now_txq != NULL) {
            xTaskCreatePinnedToCore(now_tx_task, "espnow_tx", 4096, NULL, 5, &s_now_tx_task, 0);
        }
    }
}

static void now_recv_cb(const esp_now_recv_info_t *info, const uint8_t *data, int len)
{
    __atomic_add_fetch(&s_now_rx, 1, __ATOMIC_RELAXED);
    // LAB hello（4 B：'L','A',0x4C,0x41）：只學 peer MAC，唔入 parser／唔轉寄。
    if (data != NULL && len >= 2 && data[0] == 'L' && data[1] == 'A') {
        if (info != NULL && info->src_addr != NULL) {
            now_note_peer(info->src_addr);
            if (len >= 4) {
                s_now_peer_cid = (uint16_t)(data[2] | (data[3] << 8));
            }
        }
        __atomic_add_fetch(&s_now_hello_rx, 1, __ATOMIC_RELAXED);
        return;
    }
    s_now_last_len = len;
    if (info != NULL && info->rx_ctrl != NULL) {
        s_now_last_rssi = info->rx_ctrl->rssi;
    }
    if (info != NULL && info->src_addr != NULL) {
        memcpy(s_now_last_mac, info->src_addr, 6);
    }
    const int n = (len < (int)sizeof(s_now_last)) ? len : (int)sizeof(s_now_last);
    if (n > 0 && data != NULL) {
        memcpy(s_now_last, data, (size_t)n);
    }
    s_now_last_n = n;

    // 收到的是 NC4 幀就 copy 入 queue；由 now_task 解析。
    if (s_now_q != NULL && s_now_parser != NULL && data != NULL &&
        len >= NC4_HDR_LEN && len <= NOW_MTU &&
        data[0] == NC4_SOF_0 && data[1] == NC4_SOF_1) {
        now_msg_t m;
        memset(&m, 0, sizeof(m));
        if (info != NULL && info->src_addr != NULL) {
            memcpy(m.src, info->src_addr, 6);
        }
        m.len = (uint16_t)len;
        memcpy(m.data, data, (size_t)len);
        if (xQueueSend(s_now_q, &m, 0) != pdTRUE) {
            s_now_drop++;
        }
    }
}

static void now_send_cb(const esp_now_send_info_t *tx_info, esp_now_send_status_t status)
{
    (void)tx_info;
    if (status == ESP_NOW_SEND_SUCCESS) {
        __atomic_add_fetch(&s_now_tx_ok, 1, __ATOMIC_RELAXED);
    } else {
        __atomic_add_fetch(&s_now_tx_fail, 1, __ATOMIC_RELAXED);
    }
}

static esp_err_t now_ensure(uint8_t ch, nc4_decoder_t *dec)
{
    if (dec != NULL) {
        s_now_own_cid = nc4_decoder_cid(dec);
    }
    if (s_now_ready) {
        if (ch != 0 && ch != s_now_ch) {
            const esp_err_t e = esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
            if (e == ESP_OK) {
                s_now_ch = ch;
            }
        }
        // 已經 init 過（例如 boot 自動 init）但 parser 未建立：補建。
        if (s_now_parser == NULL && dec != NULL) {
            s_now_parser = nc4_parser_create_in(s_now_ring, sizeof(s_now_ring), dec,
                                                now_send_reply, NULL, "ESPNOW");
            ESP_LOGI(TAG, "ESP-NOW parser late create: %s", s_now_parser ? "ok" : "fail");
        }
        now_start_tasks();
        return ESP_OK;
    }
    esp_err_t e = esp_netif_init();
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) {
        return e;
    }
    e = esp_event_loop_create_default();
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) {
        return e;
    }
    wifi_mode_t mode;
    if (esp_wifi_get_mode(&mode) == ESP_ERR_WIFI_NOT_INIT) {
        wifi_init_config_t ic = WIFI_INIT_CONFIG_DEFAULT();
        e = esp_wifi_init(&ic);
        if (e != ESP_OK) {
            return e;
        }
    }
    e = esp_wifi_set_mode(WIFI_MODE_STA);
    if (e != ESP_OK) {
        return e;
    }
    e = esp_wifi_start();
    if (e != ESP_OK) {
        // 已經 start 過會回錯誤；下面 set_channel 會是最終判斷。
        ESP_LOGW(TAG, "esp_wifi_start: %s（繼續）", esp_err_to_name(e));
    }
    if (ch != 0) {
        e = esp_wifi_set_channel(ch, WIFI_SECOND_CHAN_NONE);
        if (e != ESP_OK) {
            return e;
        }
    } else {
        // 0 = 沿用目前 channel（STA 連 AP 時由 AP 決定）
        uint8_t cur = 1;
        wifi_second_chan_t sec;
        if (esp_wifi_get_channel(&cur, &sec) == ESP_OK) {
            ch = cur;
        } else {
            ch = 1;
        }
    }
    e = esp_now_init();
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "esp_now_init: %s", esp_err_to_name(e));
        return e;
    }
    esp_now_register_recv_cb(now_recv_cb);
    esp_now_register_send_cb(now_send_cb);
    esp_now_peer_info_t peer;
    memset(&peer, 0, sizeof(peer));
    memset(peer.peer_addr, 0xFF, 6);
    peer.channel = 0;   // 跟隨目前 channel（STA 連 AP 後由 AP 決定）
    peer.ifidx = WIFI_IF_STA;
    peer.encrypt = false;
    e = esp_now_add_peer(&peer);
    if (e != ESP_OK && e != ESP_ERR_ESPNOW_EXIST) {
        ESP_LOGE(TAG, "esp_now_add_peer(broadcast): %s", esp_err_to_name(e));
        return e;
    }
    s_now_ch = ch;
    s_now_ready = true;

    // 轉寄出口 + 接收 parser（frame mode，不需要 ring）。
    (void)nc4_link_register("ESPNOW", now_link_write, NULL);
    if (s_now_parser == NULL && dec != NULL) {
        s_now_parser = nc4_parser_create_in(s_now_ring, sizeof(s_now_ring), dec,
                                            now_send_reply, NULL, "ESPNOW");
        if (s_now_parser == NULL) {
            ESP_LOGE(TAG, "ESP-NOW parser 建立失敗");
        }
    }
    now_start_tasks();
    return ESP_OK;
}

static void __attribute__((unused)) on_espnow_init(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    const uint8_t ch = (f->len >= 1) ? f->data[0] : 1;
    const esp_err_t e = now_ensure(ch, ctx->decoder);
    uint8_t mac[6] = {0};
    esp_wifi_get_mac(WIFI_IF_STA, mac);
    char json[160];
    snprintf(json, sizeof(json),
             "{\"init\":%d,\"ch\":%u,\"mac\":\"%02x:%02x:%02x:%02x:%02x:%02x\","
             "\"err\":\"%s\"}",
             s_now_ready ? 1 : 0, (unsigned)s_now_ch,
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5], esp_err_to_name(e));
    reply_json(ctx, NC4_CMD_HUB_RSP, json);
}

static void __attribute__((unused)) on_espnow_send(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (!s_now_ready) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"not_init\"}");
        return;
    }
    if (f->len < 1 || f->data[0] == 0 || f->data[0] > 250) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"args\"}");
        return;
    }
    const uint8_t n = f->data[0];
    if ((int)f->len < 1 + n) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"args\"}");
        return;
    }
    static const uint8_t bcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    const esp_err_t e = esp_now_send(bcast, f->data + 1, n);
    char json[96];
    snprintf(json, sizeof(json), "{\"len\":%u,\"queued\":%d,\"err\":\"%s\"}",
             (unsigned)n, e == ESP_OK ? 1 : 0, esp_err_to_name(e));
    reply_json(ctx, NC4_CMD_HUB_RSP, json);
}

// 0xF02B ESP-NOW INJECT：把一個 NC4 幀直接餵入 ESPNOW parser（唔經 air）。
// 單板驗證 handler 回覆路徑（回覆風暴修復）：
//   payload = [len:u8][frame...]；回 0xF004 {"inject":len,"err":"..."}。
// 用 0xF02A 前後差睇：注入 N 次 → tx_ok/tx_fail 應該 ≈ N（舊版會放大幾百倍）。
static void __attribute__((unused)) on_espnow_inject(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (!s_now_ready || s_now_parser == NULL) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"not_init\"}");
        return;
    }
    if (f->len < 1 || f->data[0] == 0 || f->data[0] > NOW_MTU ||
        (int)f->len < 1 + f->data[0]) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"args\"}");
        return;
    }
    const uint8_t n = f->data[0];
    // 唔可以喺 handler（decode task、decoder lock 已持有）直接 call
    // nc4_parser_frame()：parser_dispatch 會再 lock decoder → 遞歸死鎖（實測 hang 死
    // decode task）。所以照 RX 路徑：入 RX queue，由 now_task 解析。
    now_msg_t m;
    memset(&m, 0, sizeof(m));
    memset(m.src, 0xFF, 6);     // 當 broadcast：回覆 fallback broadcast，唔會加自己做 peer
    m.len = n;
    memcpy(m.data, f->data + 1, n);
    const bool queued = (xQueueSend(s_now_q, &m, 0) == pdTRUE);
    char json[96];
    snprintf(json, sizeof(json), "{\"inject\":%u,\"queued\":%d}",
             (unsigned)n, queued ? 1 : 0);
    reply_json(ctx, NC4_CMD_HUB_RSP, json);
}

// 0xF02F ESP-NOW PEER：手動加一個 unicast peer（6-byte MAC）。
// 用途：舊映像／未支援 hello 的 slave（例如未更新嘅 Slave B）一樣收得到 unicast 轉寄。
static void __attribute__((unused)) on_espnow_peer(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (!s_now_ready) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"not_init\"}");
        return;
    }
    if (f->len < 6) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"args\"}");
        return;
    }
    const uint16_t cid = (f->len >= 8) ? (uint16_t)(f->data[6] | (f->data[7] << 8)) : 0xFFFF;
    now_peer_ensure(f->data, cid);
    char json[128];
    snprintf(json, sizeof(json),
             "{\"ok\":1,\"peers\":%u,\"mac\":\"%02x:%02x:%02x:%02x:%02x:%02x\"}",
             (unsigned)s_now_n_peers, f->data[0], f->data[1], f->data[2],
             f->data[3], f->data[4], f->data[5]);
    reply_json(ctx, NC4_CMD_HUB_RSP, json);
}

static void __attribute__((unused)) on_espnow_stats(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    char hex[2 * 16 + 1];
    size_t off = 0;
    const int n = s_now_last_n;
    for (int i = 0; i < n && i < 16; i++) {
        off += (size_t)snprintf(hex + off, sizeof(hex) - off, "%02x", s_now_last[i]);
    }
    if (n == 0) {
        hex[0] = '\0';
    }
    char json[420];
    snprintf(json, sizeof(json),
             "{\"init\":%d,\"ch\":%u,\"rx\":%u,\"tx_ok\":%u,\"tx_fail\":%u,\"bad\":%u,\"drop\":%u,"
             "\"txq_drop\":%u,\"dup\":%u,\"peers\":%u,\"own_cid\":%u,\"peer_cid\":%u,\"parse\":%u,\"link\":%u,\"reply\":%u,\"hello_rx\":%u,\"hello_tx\":%u,\"ra\":\"%p\",\"rlen\":%u,"
             "\"parser\":%d,\"last_len\":%d,\"last_rssi\":%d,"
             "\"last_mac\":\"%02x:%02x:%02x:%02x:%02x:%02x\",\"last_hex\":\"%s\"}",
             s_now_ready ? 1 : 0, (unsigned)s_now_ch,
             (unsigned)s_now_rx, (unsigned)s_now_tx_ok, (unsigned)s_now_tx_fail,
             (unsigned)s_now_bad, (unsigned)s_now_drop, (unsigned)s_now_txq_drop,
             (unsigned)s_now_dup, (unsigned)s_now_n_peers,
             (unsigned)s_now_own_cid, (unsigned)s_now_peer_cid,
             (unsigned)s_now_parse, (unsigned)s_now_link_calls, (unsigned)s_now_reply_calls, (unsigned)s_now_hello_rx, (unsigned)s_now_hello_tx, s_now_reply_ra, (unsigned)s_now_last_len,
             s_now_parser ? 1 : 0,
             s_now_last_len, s_now_last_rssi,
             s_now_last_mac[0], s_now_last_mac[1], s_now_last_mac[2],
             s_now_last_mac[3], s_now_last_mac[4], s_now_last_mac[5], hex);
    reply_json(ctx, NC4_CMD_HUB_RSP, json);
}
#endif  // CONFIG_NETCORE_WIFI

void nc_test_action_espnow_boot(nc4_decoder_t *decoder)
{
#if NC_HAVE_ESPNOW
    if (decoder == NULL) {
        return;
    }
    const esp_err_t e = now_ensure(0, decoder);
    ESP_LOGI(TAG, "ESP-NOW boot init: %s", esp_err_to_name(e));
#else
    (void)decoder;
#endif
}

// ── 0xF02C–0xF02E：Wi-Fi STA / AP / INFO（測試用；憑證只在命令裡，不落檔案）──
#if CONFIG_NETCORE_WIFI
#define NC4_CMD_WIFI_STA   0xF02C
#define NC4_CMD_WIFI_AP    0xF02D
#define NC4_CMD_WIFI_INFO  0xF02E

static esp_netif_t *s_sta_netif;
static esp_netif_t *s_ap_netif;
static volatile bool s_sta_got_ip;
static uint32_t s_sta_ip_addr;

static void wifi_ip_cb(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = (const ip_event_got_ip_t *)data;
        s_sta_ip_addr = e->ip_info.ip.addr;
        s_sta_got_ip = true;
        ESP_LOGI(TAG, "Wi-Fi STA IP: " IPSTR, IP2STR(&e->ip_info.ip));
    }
}

static void wifi_ensure_netif_sta(void)
{
    if (s_sta_netif == NULL) {
        s_sta_netif = esp_netif_create_default_wifi_sta();
    }
    static bool reg;
    if (!reg) {
        esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_ip_cb, NULL);
        reg = true;
    }
}

// Wi-Fi 只初始化一次。S3（真 radio）走 now_ensure（它同時處理 ESP-NOW）；
// P4（Wi-Fi 在外掛協處理器）冇 esp_now，所以只做通用初始化。
static esp_err_t wifi_bringup_once(nc4_decoder_t *dec)
{
#if NC_HAVE_ESPNOW
    return now_ensure(0, dec);
#else
    (void)dec;
    static bool done;
    if (done) {
        return ESP_OK;
    }
    esp_err_t e = esp_netif_init();
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) {
        return e;
    }
    e = esp_event_loop_create_default();
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) {
        return e;
    }
    wifi_mode_t mode;
    if (esp_wifi_get_mode(&mode) == ESP_ERR_WIFI_NOT_INIT) {
        wifi_init_config_t ic = WIFI_INIT_CONFIG_DEFAULT();
        e = esp_wifi_init(&ic);
        if (e != ESP_OK) {
            return e;
        }
    }
    done = true;
    return ESP_OK;
#endif
}

static void __attribute__((unused)) on_wifi_sta(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (f->len < 2) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"args\"}");
        return;
    }
    const int sl = f->data[0];
    if (sl < 1 || sl > 32 || 1 + sl >= f->len) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"ssid\"}");
        return;
    }
    char ssid[33]; memcpy(ssid, f->data + 1, sl); ssid[sl] = '\0';
    const int off = 1 + sl;
    const int pl = f->data[off];
    if (pl < 0 || pl > 64 || off + 1 + pl > f->len) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"pw\"}");
        return;
    }
    char pw[65]; memcpy(pw, f->data + off + 1, pl); pw[pl] = '\0';

    esp_err_t e = wifi_bringup_once(ctx->decoder);
    if (e != ESP_OK) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"wifi_init\"}");
        return;
    }
    wifi_ensure_netif_sta();
    wifi_config_t wc; memset(&wc, 0, sizeof(wc));
    memcpy(wc.sta.ssid, ssid, strnlen(ssid, sizeof(wc.sta.ssid)));
    memcpy(wc.sta.password, pw, strnlen(pw, sizeof(wc.sta.password)));
    wc.sta.threshold.authmode = (pw[0] != '\0') ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    e = esp_wifi_set_mode(WIFI_MODE_STA);
    if (e == ESP_OK) e = esp_wifi_set_config(WIFI_IF_STA, &wc);
    if (e == ESP_OK) e = esp_wifi_connect();
    if (s_sta_netif != NULL) {
        (void)esp_netif_dhcpc_start(s_sta_netif);   // 明確啟動 DHCP（避免 netif 建立時序）
    }

    char json[160];
    snprintf(json, sizeof(json), "{\"sta\":1,\"ssid\":\"%s\",\"err\":\"%s\"}",
             ssid, esp_err_to_name(e));
    reply_json(ctx, NC4_CMD_HUB_RSP, json);
}

static void __attribute__((unused)) on_wifi_ap(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (f->len < 3) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"args\"}");
        return;
    }
    const int sl = f->data[0];
    if (sl < 1 || sl > 32 || 1 + sl >= f->len) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"ssid\"}");
        return;
    }
    char ssid[33]; memcpy(ssid, f->data + 1, sl); ssid[sl] = '\0';
    const int off = 1 + sl;
    const int pl = f->data[off];
    if (pl < 8 || pl > 64 || off + 1 + pl >= f->len) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"pw\"}");
        return;
    }
    char pw[65]; memcpy(pw, f->data + off + 1, pl); pw[pl] = '\0';
    const int ch = f->data[off + 1 + pl];

    esp_err_t e = wifi_bringup_once(ctx->decoder);
    if (e != ESP_OK) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"wifi_init\"}");
        return;
    }
    if (s_ap_netif == NULL) {
        s_ap_netif = esp_netif_create_default_wifi_ap();
    }
    wifi_config_t wc; memset(&wc, 0, sizeof(wc));
    memcpy(wc.ap.ssid, ssid, strnlen(ssid, sizeof(wc.ap.ssid)));
    wc.ap.ssid_len = (uint8_t)strlen(ssid);
    memcpy(wc.ap.password, pw, strnlen(pw, sizeof(wc.ap.password)));
    wc.ap.channel = (ch >= 1 && ch <= 13) ? ch : 6;
    wc.ap.max_connection = 4;
    wc.ap.authmode = WIFI_AUTH_WPA2_PSK;
    e = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (e == ESP_OK) e = esp_wifi_set_config(WIFI_IF_AP, &wc);
    if (e == ESP_OK) e = esp_wifi_start();

    char json[160];
    snprintf(json, sizeof(json), "{\"ap\":1,\"ssid\":\"%s\",\"ch\":%d,\"err\":\"%s\"}",
             ssid, wc.ap.channel, esp_err_to_name(e));
    reply_json(ctx, NC4_CMD_HUB_RSP, json);
}

static void __attribute__((unused)) on_wifi_info(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    esp_netif_ip_info_t ip4; memset(&ip4, 0, sizeof(ip4));
    if (s_sta_netif != NULL) {
        esp_netif_get_ip_info(s_sta_netif, &ip4);
    }
    esp_netif_ip_info_t ap4; memset(&ap4, 0, sizeof(ap4));
    if (s_ap_netif != NULL) {
        esp_netif_get_ip_info(s_ap_netif, &ap4);
    }
    int rssi = 0;
    esp_wifi_sta_get_rssi(&rssi);
    char json[256];
    snprintf(json, sizeof(json),
             "{\"sta\":%d,\"ip\":\"" IPSTR "\",\"ap\":%d,\"ap_ip\":\"" IPSTR "\",\"rssi\":%d}",
             s_sta_got_ip ? 1 : 0, IP2STR(&ip4.ip),
             s_ap_netif ? 1 : 0, IP2STR(&ap4.ip), rssi);
    reply_json(ctx, NC4_CMD_HUB_RSP, json);
}
#endif  // CONFIG_NETCORE_WIFI

// ── 0xF031 STRESS：另一核負載（CPU / PSRAM），配合 I80 bench 看 render 核是否被影響 ──
#define NC4_CMD_STRESS  0xF031
static volatile bool s_stress_run;
static volatile uint32_t s_stress_ops;
static volatile uint8_t s_stress_mode;
static TaskHandle_t s_stress_task;

static void stress_task(void *arg)
{
    (void)arg;
    uint8_t *a = heap_caps_malloc(32 * 1024, MALLOC_CAP_SPIRAM);
    uint8_t *b = heap_caps_malloc(32 * 1024, MALLOC_CAP_SPIRAM);
    if (a == NULL || b == NULL) {
        free(a); free(b);
        s_stress_run = false;
        vTaskDelete(NULL);
        return;
    }
    memset(a, 0x5a, 32 * 1024);
    while (s_stress_run) {
        if (s_stress_mode == 1) {
            memcpy(b, a, 32 * 1024);
        } else {
            volatile uint32_t x = 0;
            for (uint32_t i = 0; i < 100000; i++) x += i;
        }
        s_stress_ops++;
    }
    free(a); free(b);
    s_stress_task = NULL;
    vTaskDelete(NULL);
}

static void __attribute__((unused)) on_stress(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (f->len < 1) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"args\"}");
        return;
    }
    const uint8_t start = f->data[0];
    if (start) {
        if (s_stress_task == NULL) {
            s_stress_mode = (f->len >= 2) ? f->data[1] : 0;
            s_stress_ops = 0;
            s_stress_run = true;
            if (xTaskCreatePinnedToCore(stress_task, "stress", 4096, NULL, 4, &s_stress_task, 1) != pdPASS) {
                s_stress_run = false;
                reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"task\"}");
                return;
            }
        }
    } else {
        s_stress_run = false;
    }
    char j[128];
    snprintf(j, sizeof(j), "{\"run\":%d,\"mode\":%u,\"ops\":%u}",
             s_stress_run ? 1 : 0, (unsigned)s_stress_mode, (unsigned)s_stress_ops);
    reply_json(ctx, NC4_CMD_HUB_RSP, j);
}

// ── 0xF033／0xF034 RX_BENCH：板內最高速的收／解析量測（**完全唔經 USB**）──
//
// 為什麼要這支：主機量到的 RTT 一定夾住 USB（1 ms 幀 ＋ OS 驅動），睇唔到 firmware 的成本。
// 這裡建一個**專用 parser**（send 用假 sink），一次過灌 N 幀，量「解析 + dispatch + handler」。
//
// ⚠️ **一定要用獨立任務跑**：handler 內再 feed → dispatch 會重入同一把 decoder 互斥鎖
// （非遞迴）→ 自我死鎖。2026-11-10 實際撞到，板子要人手復位。
//
// 0xF033 [u16 frames][u16 payload_bytes] → 起一次 bench（回 started／busy）
// 0xF034 → 上一次的結果
#define NC4_CMD_RX_BENCH  0xF033
#define NC4_CMD_RX_RESULT 0xF034
#define NC4_CMD_RX_NOOP   0xF035

static volatile uint32_t s_rxb_noop;
static volatile uint32_t s_rxb_sent;
static volatile int      s_rxb_busy;
static struct {
    volatile int done;
    uint32_t frames, psize, plen, us, noop, send;
} s_rxb;

static esp_err_t rxb_sink(void *arg, const uint8_t *frame, size_t len)
{
    (void)arg;
    (void)frame;
    (void)len;
    s_rxb_sent++;
    return ESP_OK;
}

static void __attribute__((unused)) on_rx_noop(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)ctx;
    (void)f;
    s_rxb_noop++;
}

static void rxb_task(void *arg)
{
    nc4_decoder_t *dec = (nc4_decoder_t *)arg;
    const uint32_t frames = s_rxb.frames;
    const uint32_t psize = s_rxb.psize;
    const size_t total = NC4_HDR_LEN + psize + NC4_CRC_LEN;

    nc4_parser_t *p = nc4_parser_create(dec, rxb_sink, NULL, "rbench", total + 64);
    uint8_t *fr = malloc(total);
    uint8_t *pl = malloc(psize ? psize : 1);
    if (p != NULL && fr != NULL && pl != NULL) {
        memset(pl, 0x5A, psize ? psize : 1);
        const int plen = nc4_pack_into(fr, total, NC4_CMD_RX_NOOP, NC4_ADDR_BROADCAST,
                                       pl, psize);
        if (plen > 0) {
            s_rxb_noop = 0;
            s_rxb_sent = 0;
            const int64_t t0 = esp_timer_get_time();
            for (uint32_t i = 0; i < frames; i++) {
                nc4_parser_feed(p, fr, (size_t)plen);
            }
            const int64_t t1 = esp_timer_get_time();
            s_rxb.plen = (uint32_t)plen;
            s_rxb.us = (uint32_t)(t1 - t0);
            s_rxb.noop = s_rxb_noop;
            s_rxb.send = s_rxb_sent;
            s_rxb.done = 1;
        }
    }
    free(fr);
    free(pl);
    nc4_parser_destroy(p);      // 順便驗 runtime release（環會除名）
    s_rxb_busy = 0;
    vTaskDelete(NULL);
}

static void __attribute__((unused)) on_rx_bench(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (s_rxb_busy) {
        reply_json(ctx, NC4_CMD_RX_BENCH, "{\"err\":\"busy\"}");
        return;
    }
    uint32_t frames = 1000;
    uint32_t psize = 8;
    if (f->len >= 2) {
        frames = (uint32_t)(f->data[0] | (f->data[1] << 8));
    }
    if (f->len >= 4) {
        psize = (uint32_t)(f->data[2] | (f->data[3] << 8));
    }
    if (frames == 0 || frames > 20000) {
        frames = 20000;
    }
    if (psize > NC4_MAX_PAYLOAD) {
        psize = NC4_MAX_PAYLOAD;
    }

    s_rxb.done = 0;
    s_rxb.frames = frames;
    s_rxb.psize = psize;
    s_rxb_busy = 1;
    if (xTaskCreatePinnedToCore(rxb_task, "rxbench", 4096, ctx->decoder, 2, NULL, 0) != pdPASS) {
        s_rxb_busy = 0;
        reply_json(ctx, NC4_CMD_RX_BENCH, "{\"err\":\"task\"}");
        return;
    }
    char js[80];
    snprintf(js, sizeof(js), "{\"started\":1,\"n\":%u,\"payload\":%u}",
             (unsigned)frames, (unsigned)psize);
    reply_json(ctx, NC4_CMD_RX_BENCH, js);
}

static void __attribute__((unused)) on_rx_result(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    const uint64_t us = s_rxb.us;
    const double per = (s_rxb.frames != 0) ? (double)us / (double)s_rxb.frames : 0.0;
    const double mbps = (us != 0) ? ((double)s_rxb.frames * (double)s_rxb.plen) / (double)us : 0.0;
    char js[220];
    snprintf(js, sizeof(js),
             "{\"done\":%d,\"n\":%u,\"frame_b\":%u,\"us\":%u,\"us_frame\":%.2f,"
             "\"mbps\":%.2f,\"noop\":%u,\"send\":%u}",
             s_rxb.done, (unsigned)s_rxb.frames, (unsigned)s_rxb.plen, (unsigned)us,
             per, mbps, (unsigned)s_rxb.noop, (unsigned)s_rxb.send);
    reply_json(ctx, NC4_CMD_RX_RESULT, js);
}

// ── 0xF032 BUF_TEST：統一緩衝（nc_buf）的上板自測 ──
//
// 為什麼要有這支：host 測試（tools/hosttest/buf_test）只能證明「邏輯對」，
// 只有上板才證明得到這四件事：
//   ① PSRAM 的 buffer 真的拿得到、而且 64 B 對齊（DMA／cache line）
//   ② S→P、P→S、P→P、S→S 四條 copy 路徑都通（PSRAM 寫入後的內容正確）
//   ③ reserve（自己放表頭）之後 off/len 仍然對
//   ④ 換手（handover）在真 buffer 上會成功、記憶體位置不變
//
// **唔 destroy**：正常路徑冇 destroy（見 docs/03_notes/buffers.md 的鐵律），
// 測試都唔例外 —— 兩條測試 buffer 只建一次，之後每次重跑都重用。
#define NC4_CMD_BUF_TEST 0xF032

static nc_buf_t *s_t_sram;
static nc_buf_t *s_t_psram;
static nc_buf_t *s_t_stream;

// 抽乾一條 buffer（測試用；正常路徑冇這個動作）
static void buf_drain(nc_buf_t *b)
{
    for (int guard = 0; guard < 64; guard++) {
        void *p = nc_buf_get(b, NULL, NULL);
        if (p == NULL) {
            return;
        }
        nc_buf_get_end(b);
    }
}

static void __attribute__((unused)) on_buf_test(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    nc4_reply_t r;
    char *js = reply_open(&r, ctx, NC4_CMD_BUF_TEST);
    if (js == NULL) {
        return;
    }

    // 只建一次（registry 有上限；而且冇 destroy 這回事）
    if (s_t_sram == NULL) {
        s_t_sram = nc_buf_find("t.sram");
    }
    if (s_t_psram == NULL) {
        s_t_psram = nc_buf_find("t.psram");
    }
    if (s_t_sram == NULL) {
        s_t_sram = nc_buf_create("t.sram", NC_BUF_SRAM, 256, 4, NC_BUF_F_FIFO);
    }
    if (s_t_psram == NULL) {
        s_t_psram = nc_buf_create("t.psram", NC_BUF_PSRAM, 1024, 2, NC_BUF_F_FIFO);
    }
    if (s_t_stream == NULL) {
        s_t_stream = nc_buf_find("t.stream");
    }
    if (s_t_stream == NULL) {
        s_t_stream = nc_buf_create("t.stream", NC_BUF_SRAM, 1024, 1, NC_BUF_F_STREAM);
    }

    int ok_align = 0, ok_fifo = 0, ok_full = 0, ok_res = 0;
    int ok_s2s = 0, ok_s2p = 0, ok_p2s = 0, ok_p2p = 0, ok_ho = 0;
    int ok_stream = 0, ok_abort = 0;
    // 冇 PSRAM 的板（例如 4 MB 的 S3-Matrix）：只跳過三條 PSRAM 路徑，
    // SRAM／FIFO／STREAM／換手照跑。以前整個測試掛在 t.psram != NULL，
    // 結果 11 項一齊報 FAIL。
    const int has_ps = (s_t_psram != NULL);

    uint8_t v[512];
    if (s_t_sram != NULL) {
        buf_drain(s_t_sram);
        if (has_ps) {
            buf_drain(s_t_psram);
        }

        // ① 對齊（64 B；有 PSRAM 就兩條都驗）
        ok_align = (((uintptr_t)nc_buf_raw(s_t_sram, 0) % NC_BUF_ALIGN) == 0);
        if (has_ps) {
            ok_align = ok_align &&
                       (((uintptr_t)nc_buf_raw(s_t_psram, 0) % NC_BUF_ALIGN) == 0);
        }

        // ② FIFO 次序 ＋ 滿了回 NULL
        for (int i = 0; i < 4; i++) {
            memset(v, i + 1, 256);
            nc_buf_put(s_t_sram, v, 256);
        }
        ok_full = (nc_buf_put(s_t_sram, v, 256) == ESP_ERR_NO_MEM);
        ok_fifo = 1;
        for (int i = 0; i < 4; i++) {
            uint32_t len = 0;
            const uint8_t *p = nc_buf_get(s_t_sram, &len, NULL);
            if (p == NULL || len != 256 || p[0] != (uint8_t)(i + 1)) {
                ok_fifo = 0;
                break;
            }
            nc_buf_get_end(s_t_sram);
        }
        buf_drain(s_t_sram);

        // ③ reserve（表頭在前）＋ len（實際用量）
        uint8_t *base = nc_buf_put_begin(s_t_sram, 16);
        if (base != NULL) {
            *(uint32_t *)(base - 16) = 0xB0F0B0F0u;
            memset(base, 0x5A, 100);
            nc_buf_put_end(s_t_sram, 100);
            uint32_t len = 0, off = 0;
            uint8_t *p = nc_buf_get(s_t_sram, &len, &off);
            ok_res = (p != NULL) && (off == 16) && (len == 100) &&
                     (p[0] == 0x5A) && (*(uint32_t *)(p - 16) == 0xB0F0B0F0u);
            nc_buf_get_end(s_t_sram);
        }
        buf_drain(s_t_sram);

        // ④ 空間路徑：S→S 永遠測；S→P／P→P／P→S 只有 PSRAM 板才測
        memset(v, 0x11, sizeof(v));
        ok_s2s = (nc_buf_put(s_t_sram, v, 128) == ESP_OK);                        // S → S
        if (has_ps) {
            ok_s2p = (nc_buf_put(s_t_psram, v, sizeof(v)) == ESP_OK);            // S → P
            if (ok_s2p) {
                uint32_t len = 0;
                const uint8_t *p = nc_buf_get(s_t_psram, &len, NULL);
                ok_s2p = (p != NULL) && (len == sizeof(v)) && (p[0] == 0x11) && (p[511] == 0x11);
                nc_buf_get_end(s_t_psram);
            }
            ok_p2p = (nc_buf_put(s_t_psram, nc_buf_raw(s_t_psram, 0), 64) == ESP_OK);  // P → P
            ok_p2s = (nc_buf_put(s_t_sram, nc_buf_raw(s_t_psram, 0), 128) == ESP_OK);  // P → S
        }

        // ⑤ P→S 的內容要真的一樣（copy 之後讀返出嚟對）
        if (ok_p2s) {
            uint32_t len = 0;
            const uint8_t *p = nc_buf_get(s_t_sram, &len, NULL);
            ok_p2s = (p != NULL) && (len == 128) && (p[0] == 0x11);
            nc_buf_get_end(s_t_sram);
        }
        buf_drain(s_t_sram);
        if (has_ps) {
            buf_drain(s_t_psram);
        }

        // ⑥ 串流：部分寫、部分讀、壓實、滿了部分寫入（總線的 parser 環用這個模式）
        if (s_t_stream != NULL) {
            nc_buf_skip(s_t_stream, nc_buf_pending(s_t_stream));
            uint8_t sv[600];
            memset(sv, 0x7E, sizeof(sv));
            ok_stream = (nc_buf_write(s_t_stream, sv, 600) == 600) &&
                        (nc_buf_pending(s_t_stream) == 600);
            nc_buf_skip(s_t_stream, 100);
            ok_stream = ok_stream && (nc_buf_pending(s_t_stream) == 500) &&
                        (nc_buf_space(s_t_stream) == 524);
            // 尾部只淨 524 → 寫 400 要壓實
            ok_stream = ok_stream && (nc_buf_write(s_t_stream, sv, 400) == 400) &&
                        (nc_buf_pending(s_t_stream) == 900);
            uint32_t slen = 0;
            const uint8_t *sp = nc_buf_read_ptr(s_t_stream, &slen);
            ok_stream = ok_stream && (sp != NULL) && (slen == 900) && (sp[0] == 0x7E);
            // 只剩 124 → 部分寫入，唔覆蓋未讀
            ok_stream = ok_stream && (nc_buf_write(s_t_stream, sv, 600) == 124) &&
                        (nc_buf_pending(s_t_stream) == 1024);
            ok_stream = ok_stream && (nc_buf_write(s_t_stream, sv, 8) == 0);
            nc_buf_skip(s_t_stream, 1024);
            ok_stream = ok_stream && (nc_buf_pending(s_t_stream) == 0);
        }

        // ⑦ 中途放棄：唔會卡死環（nc4_bus 刻意唔標 writing，這裡跟同一個語義）
        buf_drain(s_t_sram);
        if (nc_buf_put_begin(s_t_sram, 0) != NULL) {
            // 唔好喺上板測試撞 handover（會令 viol +1，污染診斷）；host test 已覆蓋。
            ok_abort = (nc_buf_put_begin(s_t_sram, 0) == NULL) &&   // 一次只揸一格
                       (nc_buf_put_abort(s_t_sram) == ESP_OK);
            if (nc_buf_put_begin(s_t_sram, 0) != NULL) {
                ok_abort = ok_abort && (nc_buf_put_end(s_t_sram, 8) == ESP_OK);
            } else {
                ok_abort = 0;
            }
        }
        buf_drain(s_t_sram);

        // ⑧ 換手：全部空 → 成功；位置不變
        const void *before = nc_buf_raw(s_t_sram, 0);
        ok_ho = (nc_buf_handover(s_t_sram, "t.hand") == ESP_OK) &&
                (nc_buf_raw(s_t_sram, 0) == before) &&
                (nc_buf_handover(s_t_sram, "t.sram") == ESP_OK);
    }

    // 有 PSRAM = 11 項；冇 PSRAM = 8 項（s2p／p2p／p2s 跳過）
    const int total = has_ps ? 11 : 8;
    const int bad = total - (ok_align + ok_fifo + ok_full + ok_res + ok_s2s + ok_s2p +
                             ok_p2s + ok_p2p + ok_ho + ok_stream + ok_abort);

    size_t off = 0;
    jappend(js, NC4_REPLY_JSON_MAX + 1, &off,
            "{\"ok\":%d,\"fail\":%d,\"total\":%d,\"psram\":%d,\"align\":%d,\"fifo\":%d,\"full\":%d,"
            "\"reserve\":%d,\"s2s\":%d,\"s2p\":%d,\"p2s\":%d,\"p2p\":%d,"
            "\"handover\":%d,\"stream\":%d,\"abort\":%d,\"buf\":",
            bad == 0, bad, total, has_ps, ok_align, ok_fifo, ok_full, ok_res,
            ok_s2s, ok_s2p, ok_p2s, ok_p2p, ok_ho, ok_stream, ok_abort);
    jchain(js, NC4_REPLY_JSON_MAX + 1, &off, nc_buf_json);
    jappend(js, NC4_REPLY_JSON_MAX + 1, &off, "}");

    if (bad != 0) {
        ESP_LOGW(TAG, "BUF_TEST %d/%d 項失敗（psram=%d align=%d fifo=%d full=%d res=%d "
                      "s2s=%d s2p=%d p2s=%d p2p=%d ho=%d stream=%d abort=%d）",
                 bad, total, has_ps, ok_align, ok_fifo, ok_full, ok_res, ok_s2s, ok_s2p,
                 ok_p2s, ok_p2p, ok_ho, ok_stream, ok_abort);
    }
    reply_send(&r, off);
}


// ── 0xF042 MUTEX_BENCH：無競爭 mutex fast path（測試用）──
// payload [iters:u32]（預設 1,000,000）→ ns_pair = take+give 一對
#define NC4_CMD_MUTEX_BENCH 0xF042

static void __attribute__((unused)) on_mutex_bench(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    uint32_t iters = 1000000;
    if (f->len >= 4) {
        iters = nb_u32(f->data);
    }
    if (iters < 1000) {
        iters = 1000;
    }
    if (iters > 5000000) {
        iters = 5000000;
    }

    static SemaphoreHandle_t s_mb;
    if (s_mb == NULL) {
        s_mb = xSemaphoreCreateMutex();
    }
    if (s_mb == NULL) {
        reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"no_mutex\"}");
        return;
    }

    for (int i = 0; i < 1000; i++) {          // warmup
        xSemaphoreTake(s_mb, portMAX_DELAY);
        xSemaphoreGive(s_mb);
    }
    const int64_t t0 = esp_timer_get_time();
    for (uint32_t i = 0; i < iters; i++) {
        xSemaphoreTake(s_mb, portMAX_DELAY);
        xSemaphoreGive(s_mb);
    }
    const int64_t dt = esp_timer_get_time() - t0;
    char j[160];
    snprintf(j, sizeof(j),
             "{\"iters\":%u,\"us\":%lld,\"ns_pair\":%lld,\"ns_op\":%lld}",
             (unsigned)iters, (long long)dt,
             (long long)(dt * 1000 / (int64_t)iters),
             (long long)(dt * 1000 / (int64_t)(iters * 2)));
    reply_json(ctx, NC4_CMD_DEV_RSP, j);
}

// ── 0xF060 MATRIX：像素渲染器的「內建效果生產者」（舊 rgbmatrix 的命令面，一個都唔改）──
// 這條命令動的是**生產者**（畫面內容）；送燈的事在 0xF061 RENDER（Kconfig NETCORE_PIXEL）。
// 保號原因：主機側（WebMaster／既有腳本）已經照這份 op 表寫好，換任務名不應該換命令。
// payload [op:u8][args]
//   0 STATS                       → 完整狀態 JSON
//   1 EFFECT  [eff:u8]            → 切效果（0 熄 1 第一區 2 呼吸 3 波浪 4 單色 5 色階）
//   2 DITHER  [on:u8]             → 抖動開／關（A/B 用）
//   3 COLOR   [r][g][b]           → SOLID 顏色
//   4 GAIN    [gain:u8]           → 整體亮度 0..255
//   5 FPS     [fps:u16 LE]        → 幀率（上限 460）
//   6 ZONE    [idx][rate][phase]  → 某一區的抖動週期／相位
//   7 ZMASK   [mask:u8]           → bit k = 第 k 區輸出
//   8 BITS    [bits:u8]           → 全域模擬位數 8..16（12 = 每級 1/16）
//   9 SPEED   [ms:u16 LE]         → 呼吸每段毫秒（預設 4000）
//  10 ZBITS   [8 × bits]          → 一次過設 8 區的模擬位數（並排比較用）
//  11 ZEFF    [idx][eff]          → 單區效果（0xFF＝跟全域）
//  12 ZEFFS   [8 × eff]           → 8 區效果一次過
//  15 ZDITHER [8 × mode]          → 8 區抖動模式（0 off / 1 temporal / 2 spatial / 255 跟全域）
//  16 FRAC    [frac:u8]           → SOLID 再加幾多 1/256 級（0..255）
//  14 WSPEED  [ms:u16 LE]         → 波浪掃一個週期幾多 ms（預設 3000）
//  13 DEMO    [on]                → 開／關自動 demo（10 段循環，任何手動 setter 會熄）
#if CONFIG_NETCORE_PIXEL
#define NC4_CMD_MATRIX 0xF060

#if defined(NC_TEST_ALLOW_3) && NC_TEST_ALLOW_3
static void __attribute__((unused)) on_matrix(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    static char j[900];
    if (f->len < 1) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"args\"}");
        return;
    }
    const uint8_t op = f->data[0];
    switch (op) {
    case 0:                                    // STATS：只是讀
        break;
    case 1:
        if (f->len < 2) { goto bad_args; }
        nc_px_engine_set_effect(f->data[1]);
        break;
    case 2:
        if (f->len < 2) { goto bad_args; }
        nc_px_engine_set_dither_mode(f->data[1]);
        break;
    case 3:
        if (f->len < 4) { goto bad_args; }
        nc_px_engine_set_color(f->data[1], f->data[2], f->data[3]);
        break;
    case 4:
        if (f->len < 2) { goto bad_args; }
        nc_px_engine_set_gain(f->data[1]);
        break;
    case 5:
        // 2026-11-29：fps 已唔係系統概念（效果逐格推進）→ 呢個子命令保留做 no-op，
        // 舊主機送過嚟唔會壞，但唔會改變任何嘢。
        if (f->len < 3) { goto bad_args; }
        break;
    case 6:                                    // 第 idx 區：rate、phase、[bits]
        if (f->len < 4) { goto bad_args; }
        nc_px_engine_set_zone((int)f->data[1], f->data[2], f->data[3]);
        if (f->len >= 5) {
            nc_px_engine_set_zone_bits((int)f->data[1], f->data[4]);
        }
        break;
    case 8:                                    // 全域模擬位數 8..16（12 = 預設）
        if (f->len < 2) { goto bad_args; }
        nc_px_engine_set_bits(f->data[1]);
        break;
    case 15:                                   // 8 區抖動模式一次過（8 bytes；0/1/2/255）
        if (f->len < 9) { goto bad_args; }
        nc_px_engine_set_zone_dither_all(&f->data[1]);
        break;
    case 16:                                   // 純色再加 1/256 級：[frac]
        if (f->len < 2) { goto bad_args; }
        nc_px_engine_set_fraction(f->data[1]);
        break;
    case 14:                                   // 波浪速度：[ms u16]（掃一個週期）
        if (f->len < 3) { goto bad_args; }
        nc_px_engine_set_wave_speed((uint16_t)((uint16_t)f->data[1] | ((uint16_t)f->data[2] << 8)));
        break;
    case 13:                                   // 自動 demo：[on]
        if (f->len < 2) { goto bad_args; }
        nc_px_engine_demo(f->data[1] != 0);
        break;
    case 11:                                   // 單區效果：[idx, eff]（0xFF＝跟全域）
        if (f->len < 3) { goto bad_args; }
        nc_px_engine_set_zone_effect((int)f->data[1], f->data[2]);
        break;
    case 12:                                   // 8 區效果一次過（8 個 bytes）
        if (f->len < 9) { goto bad_args; }
        nc_px_engine_set_zone_effects_all(&f->data[1]);
        break;
    case 10:                                   // 8 區模擬位數一次過（8 個 bytes）
        if (f->len < 9) { goto bad_args; }
        nc_px_engine_set_zone_bits_all(&f->data[1]);
        break;
    case 9:                                    // 呼吸每段毫秒（u16 LE）
        if (f->len < 3) { goto bad_args; }
        nc_px_engine_set_speed((uint16_t)((uint16_t)f->data[1] | ((uint16_t)f->data[2] << 8)));
        break;
    case 7:
        if (f->len < 2) { goto bad_args; }
        nc_px_engine_set_zone_mask(f->data[1]);
        break;
    default:
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"op\"}");
        return;
    }
    if (nc_px_engine_json(j, sizeof(j)) == 0) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"size\"}");
        return;
    }
    reply_json(ctx, NC4_CMD_HUB_RSP, j);
    return;

bad_args:
    reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"args\"}");
}

// ── 0xF061 RENDER：渲染任務的狀態（送燈那一側）──
// 0xF060 動的是「畫面內容」（生產者），這條只讀「送得出幾快」（渲染器）。
// payload [op:u8]
//   0 STATS  → {"producer":{...},"render":{...}}（兩份都在同一個回覆裡，方便前端一次畫完）
//   1 RESET  → 清渲染器計數（frames/holds/starved…），不動設定
// 為什麼要分兩條：0xF060 自己已經有一份 JSON（舊格式，主機照它解析），
// 把渲染器欄位塞進去會破壞那份；分開之後各自可以加欄位。
#define NC4_CMD_RENDER 0xF061

static void __attribute__((unused)) on_render(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    // 兩份 JSON 各自可達 600–800 B，合起來連鍵名要 ~1.6 KB
    static char pj[900];
    static char rj[1000];
    static char out[2000];
    const uint8_t op = (f->len >= 1) ? f->data[0] : 0;
    if (op > 1) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"op\"}");
        return;
    }
    if (op == 1) {
        // 只清渲染器的「最近一秒」類計數：由渲染器自己的 API 做，這裡不直接碰它的狀態
        nc_px_stat_t st0;
        nc_render_get_stats(&st0);
        (void)st0;                  // 目前沒有 reset API：保留 op 給未來，先回 ok
    }
    if (nc_px_engine_json(pj, sizeof(pj)) == 0) {
        (void)snprintf(pj, sizeof(pj), "{}");
    }
    if (nc_render_json(rj, sizeof(rj)) == 0) {
        (void)snprintf(rj, sizeof(rj), "{}");
    }
    const int n = snprintf(out, sizeof(out), "{\"producer\":%s,\"render\":%s}", pj, rj);
    if (n <= 0 || (size_t)n >= sizeof(out)) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"size\"}");
        return;
    }
    reply_json(ctx, NC4_CMD_HUB_RSP, out);
}

// ── 0xF063 SINBENCH：正弦的**實機**成本＋最大誤差（唔需要燈板）──
// payload [iters:u16 LE]（可省；預設 50000，夾到 100..500000）
//   引擎**只有一個正弦**：nc_px_engine_sin_lin（256 錨點混合＋線性插值，514 B 表）。
//   舊的 1024 點 Q15 查表同 MP 多項式已刪除（見 nc_px_engine.h 的說明）。
//   相位序列 = LCG 高位（唔會被常數折疊，亦唔會同一個相位重複命中 cache）。
//   誤差 = 對 double `sin()` 的最大差（**65536 個相位全掃**、0..4095 域、milli-LSB = ×100）。
#define NC4_CMD_SINBENCH 0xF063

static volatile uint32_t s_sinbench_sink;      // 讀走累加值，防止整個 loop 被優化掉

static uint32_t sinbench_loop(uint32_t iters)
{
    uint32_t acc = 0;
    for (uint32_t i = 0; i < iters; i++) {
        acc += nc_px_engine_sin_lin((i * 2654435761u) >> 16);
    }
    return acc;
}

// 3 次取最小（單次量容易被中斷／tick 拉高；ns 解析度 1 µs ÷ iters）。
static uint32_t sinbench_ns(uint32_t iters)
{
    uint32_t best = 0xFFFFFFFFu;
    for (int r = 0; r < 3; r++) {
        const int64_t t0 = esp_timer_get_time();
        const uint32_t acc = sinbench_loop(iters);
        const int64_t dt = esp_timer_get_time() - t0;
        s_sinbench_sink += acc;
        const uint32_t ns = (uint32_t)(((dt > 0) ? dt : 1) * 1000 / (int64_t)iters);
        if (ns < best) {
            best = ns;
        }
    }
    return best;
}

// 全相位掃描（65536 點）。**必須逐相位**：實測 step=16 會漏掉峰值。
// 參考值 = double `sin()`。回傳 milli-LSB（×100）。
static uint32_t sinbench_err(void)
{
    double m = 0.0;
    for (uint32_t p = 0; p < 65536u; p++) {
        double ideal = 2048.0 + 2048.0 *
            sin(2.0 * 3.141592653589793 * (double)p / 65536.0);
        if (ideal > 4095.0) {                 // 12-bit 表示不到 4096（峰值）
            ideal = 4095.0;
        } else if (ideal < 0.0) {
            ideal = 0.0;
        }
        const double e = fabs((double)nc_px_engine_sin_lin(p) - ideal);
        if (e > m) {
            m = e;
        }
    }
    return (uint32_t)(m * 100.0 + 0.5);
}

static void __attribute__((unused)) on_sinbench(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    static char j[160];
    uint32_t iters = 50000;
    if (f->len >= 2) {
        iters = (uint32_t)f->data[0] | ((uint32_t)f->data[1] << 8);
    }
    if (iters < 100) {
        iters = 100;
    }
    if (iters > 500000u) {
        iters = 500000u;
    }
    // 表係 lazily 建（tables_init）。呢個映像可能冇開 pixel 任務，所以自己確保建好，
    // 否則 sin_lin 讀到全 0 錨點 → 永遠回 2048（誤差 2048 LSB）。
    nc_px_engine_tables_init();
    const uint32_t lin_ns = sinbench_ns(iters);
    const uint32_t lin_err = sinbench_err();
    (void)snprintf(j, sizeof(j),
                   "{\"n\":%u,\"smp\":65536,\"lin\":{\"ns\":%u,\"err\":%u}}",
                   (unsigned)iters, (unsigned)lin_ns, (unsigned)lin_err);
    reply_json(ctx, NC4_CMD_HUB_RSP, j);
}

// ── 0xF064 PROGBENCH：畫波（七工具）＋ plan／scatter 的**實機**成本 ──
// payload [px:u16]（可省，預設 960）→ 回 JSON：
//   {"px":N,"val_ns":{"keep":..,"math_now":..,...},"plan_us":..,"frame_us":..,"sram":0/1}
// 「一個 LED 一個值」＝ val_ns 那組（每型別 10,000 次取 min）；frame 包 vals＋scatter。
#define NC4_CMD_PROGBENCH 0xF064

static volatile uint32_t s_prog_sink;
static nc_px_asset_t     s_bpa;
static nc_px_plan_t      s_bpp;
static nc_px_job_t       s_bpp_job[NC_PX_LEGACY_JOB_MAX];

static void prog_fill_asset(nc_px_asset_t *a, uint8_t type)
{
    memset(a, 0, sizeof(*a));
    a->name_id = NC_PX_NAME_DICT_BAD_ID;
    a->name = "bench";
    a->kind = NC_PX_ASSET_PROGRAM;
    a->pixel_hint = 64;
    a->speed = 1;
    // 2026-11-28：program 段改全域 pool（seg 唔再 inline）—— 追加一段再填。
    nc_px_seg_t *seg = nc_px_asset_seg_add(a);
    if (seg == NULL) {
        return;
    }
    seg->type = type;
    seg->f = 10;
    seg->l_max = 4095;
    seg->l_lim = 100;
    seg->phi = 0;
    seg->end_f = 100;
    seg->pulse = 2047;
}

static uint32_t prog_value_ns(uint8_t type, uint32_t iters)
{
    prog_fill_asset(&s_bpa, type);
    nc_px_prog_t p;
    if (nc_px_engine_program_compile(&s_bpa, &p) != ESP_OK) {
        return 0;
    }
    uint32_t best = 0xFFFFFFFFu;
    for (int r = 0; r < 3; r++) {
        uint32_t acc = 0;
        const int64_t t0 = esp_timer_get_time();
        for (uint32_t i = 0; i < iters; i++) {
            acc += nc_px_engine_program_value(&p, (i * 2654435761u) >> 16);
        }
        const int64_t dt = esp_timer_get_time() - t0;
        s_prog_sink += acc;
        const uint32_t ns = (uint32_t)(((dt > 0 ? dt : 1) * 1000) / (int64_t)iters);
        if (ns < best) {
            best = ns;
        }
    }
    return best;
}

// 2026-12-21：SRAM／PSRAM buffer placement microbench。
// 同一算法、同一 n 值，只係輸出／輸入 buffer 嘅 heap class 唔同。
static uint32_t prog_buffer_ns(const nc_px_prog_t *p, uint16_t *dst, uint32_t n,
                               uint32_t frames)
{
    static const nc_px_prog_play_t pl = {
        .step = 1, .spacing = 0, .offset = 0, .speed = 1, .reverse = false,
    };
    uint32_t best = 0xFFFFFFFFu;
    for (int r = 0; r < 3; r++) {
        const int64_t t0 = esp_timer_get_time();
        for (uint32_t f = 0; f < frames; f++) {
            if ((f & 15u) == 0u) nc_task_beat();   // TWDT：decode0 有訂閱（7.876）
            nc_px_engine_program_levels(p, &pl, f, dst, n);
        }
        const uint32_t ns = (uint32_t)((esp_timer_get_time() - t0) * 1000LL /
                                       (int64_t)frames);
        if (ns < best) {
            best = ns;
        }
    }
    return best;
}

static uint32_t pair_buffer_ns(const nc_px_job_t *job, const uint16_t *vals,
                               uint32_t nv, uint16_t *dst, uint32_t frames)
{
    uint32_t best = 0xFFFFFFFFu;
    for (int r = 0; r < 3; r++) {
        const int64_t t0 = esp_timer_get_time();
        for (uint32_t f = 0; f < frames; f++) {
            if ((f & 15u) == 0u) nc_task_beat();   // TWDT：decode0 有訂閱（7.876）
            nc_px_pair_apply12(job, vals, (uint16_t)nv, dst);
        }
        const uint32_t ns = (uint32_t)((esp_timer_get_time() - t0) * 1000LL /
                                       (int64_t)frames);
        if (ns < best) {
            best = ns;
        }
    }
    return best;
}

static uint32_t layout_buffer_ns(const nc_px_layout_t *l, uint16_t *vals,
                                 uint32_t px, uint8_t *dst, uint32_t frames)
{
    uint16_t *vp[1] = { vals };
    uint32_t best = 0xFFFFFFFFu;
    for (int r = 0; r < 3; r++) {
        const int64_t t0 = esp_timer_get_time();
        for (uint32_t f = 0; f < frames; f++) {
            if ((f & 15u) == 0u) nc_task_beat();   // TWDT：decode0 有訂閱（7.876）
            nc_px_layout_apply_range(l, vp, dst, 0, px);
        }
        const uint32_t ns = (uint32_t)((esp_timer_get_time() - t0) * 1000LL /
                                       (int64_t)frames);
        if (ns < best) {
            best = ns;
        }
    }
    return best;
}

static uint32_t wave_buffer_ns(uint16_t *dst, uint32_t px, uint32_t frames)
{
    const nc_px_engine_desc_t *d = nc_px_engine_find(NC_PX_EFF_WAVE);
    if (d == NULL || d->render == NULL) {
        return 0;
    }
    nc_px_engine_params_t ep;
    memset(&ep, 0, sizeof(ep));
    ep.gain = 255;
    ep.breath_ms = 400;
    ep.wave_ms = 300;
    nc_px_engine_in_t in;
    memset(&in, 0, sizeof(in));
    in.px = px;
    in.w = px;
    in.h = 1;
    in.zone = 0;
    in.params = &ep;
    uint32_t best = 0xFFFFFFFFu;
    for (int r = 0; r < 3; r++) {
        const int64_t t0 = esp_timer_get_time();
        for (uint32_t f = 0; f < frames; f++) {
            if ((f & 15u) == 0u) nc_task_beat();   // TWDT：decode0 有訂閱（7.876）
            in.now_us = (int64_t)f * 20000LL;
            d->render(NULL, &in, dst);
        }
        const uint32_t ns = (uint32_t)((esp_timer_get_time() - t0) * 1000LL /
                                       (int64_t)frames);
        if (ns < best) {
            best = ns;
        }
    }
    return best;
}

static void __attribute__((unused)) on_progbench(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    static char j[2048];
    uint16_t px = 960;
    if (f->len >= 2) {
        px = (uint16_t)(f->data[0] | ((uint16_t)f->data[1] << 8));
    }
    const uint8_t flags = (f->len >= 3) ? f->data[2] : 0;
    const bool per_led = (flags & 0x01) != 0;      // 每顆 LED 一個值
    const bool use_psram = (flags & 0x02) != 0;    // 12-bit 畫布放 PSRAM
    if (px < 8) { px = 8; }
    if (px > 16384) { px = 16384; }

    // [1] 七個工具：逐值成本（10,000 次取 min）
    const uint32_t iters = 10000;
    const uint32_t v_keep = prog_value_ns(NC_PX_SEG_KEEP, iters);
    const uint32_t v_math = prog_value_ns(NC_PX_SEG_MATH_NOW, iters);
    const uint32_t v_sq = prog_value_ns(NC_PX_SEG_SQUARE_WAVE_NOW, iters);
    const uint32_t v_tri = prog_value_ns(NC_PX_SEG_TRI_NOW, iters);
    const uint32_t v_pw = prog_value_ns(NC_PX_SEG_PULSE_WAVE, iters);
    const uint32_t v_pu = prog_value_ns(NC_PX_SEG_PULSE, iters);
    const uint32_t v_st = prog_value_ns(NC_PX_SEG_STARTER, iters);

    // [2] plan ＋ frame：一個 job（RGB）覆蓋 px 顆
    uint8_t *canvas = heap_caps_malloc((size_t)px * 4u,
                                       MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const int sram = (canvas != NULL) ? 1 : 0;
    if (canvas == NULL) {
        canvas = heap_caps_malloc((size_t)px * 4u, MALLOC_CAP_SPIRAM);
    }
    uint32_t plan_us = 0, frame_us = 0;
    if (canvas != NULL) {
        prog_fill_asset(&s_bpa, NC_PX_SEG_MATH_NOW);
        if (per_led) {
            s_bpa.pixel_hint = px;          // 極限：每顆 LED 都算一個值
        }
        memset(&s_bpp, 0, sizeof(s_bpp));
        s_bpp.job = s_bpp_job;          // job 陣列由呼叫端提供（唔再固定 8 條）
        s_bpp.jobcap = NC_PX_LEGACY_JOB_MAX;
        const int64_t p0 = esp_timer_get_time();
        s_bpp.njobs = 1;
        s_bpp.job[0].asset = &s_bpa;
        s_bpp.job[0].write = NC_PX_WRITE_RGB;
        s_bpp.job[0].nranges = 1;
        s_bpp.job[0].rng[0].base = 0;
        s_bpp.job[0].rng[0].count = px;
        s_bpp.job[0].nled = px;
        (void)nc_px_engine_program_compile(&s_bpa, &s_bpp.job[0].prog);
        plan_us = (uint32_t)(esp_timer_get_time() - p0);
        s_bpp.px = px;

        const uint32_t frames = (px > 2000) ? 100 : 500;
        memset(canvas, 0, (size_t)px * 4u);
        const int64_t t0 = esp_timer_get_time();
        for (uint32_t i = 0; i < frames; i++) {
            if ((i & 15u) == 0u) nc_task_beat();
            nc_px_show_frame(&s_bpp, i, canvas);
        }
        const int64_t dt = esp_timer_get_time() - t0;
        frame_us = (uint32_t)((dt * 1000) / (int64_t)frames);   // ns → 用 ns 回
        heap_caps_free(canvas);
    }

    // [3] 12-bit 畫布：pair_apply12（internal vs PSRAM）＋ 12→8（有／冇抖動）
    uint32_t pair12_ns = 0, conv_ns = 0, dither_ns = 0;
    int canvas_kind = 0;                             // 0=internal 1=psram
    uint16_t *c12 = heap_caps_malloc((size_t)px * 4u * sizeof(uint16_t),
                                     use_psram ? MALLOC_CAP_SPIRAM
                                               : (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    canvas_kind = use_psram ? 1 : 0;
    if (c12 == NULL && !use_psram) {
        c12 = heap_caps_malloc((size_t)px * 4u * sizeof(uint16_t), MALLOC_CAP_SPIRAM);
        canvas_kind = 1;
    }
    uint8_t *c8 = heap_caps_malloc((size_t)px * 4u, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (c12 != NULL && c8 != NULL) {
        memset(c12, 0, (size_t)px * 4u * sizeof(uint16_t));
        prog_fill_asset(&s_bpa, NC_PX_SEG_MATH_NOW);
        memset(&s_bpp, 0, sizeof(s_bpp));
        s_bpp.job = s_bpp_job;
        s_bpp.jobcap = NC_PX_LEGACY_JOB_MAX;
        s_bpp.njobs = 1;
        s_bpp.job[0].asset = &s_bpa;
        s_bpp.job[0].write = NC_PX_WRITE_RGB;
        s_bpp.job[0].nranges = 1;
        s_bpp.job[0].rng[0].base = 0;
        s_bpp.job[0].rng[0].count = px;
        s_bpp.job[0].nled = px;
        (void)nc_px_engine_program_compile(&s_bpa, &s_bpp.job[0].prog);

        const uint32_t frames = (px > 2000) ? 50 : 300;
        uint16_t vals[256];
        const uint16_t nv = nc_px_job_vals(&s_bpp.job[0], 0, vals, 256);
        int64_t t0 = esp_timer_get_time();
        for (uint32_t i = 0; i < frames; i++) {
            if ((i & 15u) == 0u) nc_task_beat();
            nc_px_pair_apply12(&s_bpp.job[0], vals, nv, c12);
        }
        pair12_ns = (uint32_t)((esp_timer_get_time() - t0) * 1000 / (int64_t)frames);

        int32_t err[4] = { 0, 0, 0, 0 };
        t0 = esp_timer_get_time();
        for (uint32_t i = 0; i < frames; i++) {
            if ((i & 15u) == 0u) nc_task_beat();
            nc_px_canvas12_to_8(c12, c8, px * 4u, false, err);
        }
        conv_ns = (uint32_t)((esp_timer_get_time() - t0) * 1000 / (int64_t)frames);

        int32_t err2[4] = { 0, 0, 0, 0 };
        t0 = esp_timer_get_time();
        for (uint32_t i = 0; i < frames; i++) {
            if ((i & 15u) == 0u) nc_task_beat();
            nc_px_canvas12_to_8(c12, c8, px * 4u, true, err2);
        }
        dither_ns = (uint32_t)((esp_timer_get_time() - t0) * 1000 / (int64_t)frames);
    }
    if (c12 != NULL) {
        heap_caps_free(c12);
    }
    if (c8 != NULL) {
        heap_caps_free(c8);
    }

    // [4] 同算法、同 n=px 值：buffer 放 SRAM vs PSRAM。
    // valw = program_levels 寫出值（generator 核心）；pair = pair_apply12 讀 values；
    // wave = builtin_c render_wave 寫 px*3 values；prog = compiled seg table 放 SRAM vs PSRAM
    // （輸出固定用 v_sram，隔離 table 影響）。
    uint32_t valw_sram = 0, valw_ps = 0, pair_sram = 0, pair_ps = 0;
    uint32_t wave_sram = 0, wave_ps = 0, prog_sram = 0, prog_ps = 0;
    uint32_t layout_sram = 0, layout_ps = 0;
    uint32_t gen_s[7] = {0}, gen_p[7] = {0};
    {
        nc_pixel_effects_register();
        const uint32_t n = (uint32_t)px;
        uint16_t *v_sram = heap_caps_malloc((size_t)n * sizeof(uint16_t),
                                            MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        uint16_t *v_ps = heap_caps_malloc((size_t)n * sizeof(uint16_t),
                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        uint16_t *dst12 = heap_caps_malloc((size_t)px * 4u * sizeof(uint16_t),
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        const uint32_t frames = (px >= 3000) ? 30u : 150u;
        if (v_sram != NULL && v_ps != NULL) {
            memset(v_sram, 0, (size_t)n * sizeof(uint16_t));
            memset(v_ps, 0, (size_t)n * sizeof(uint16_t));
            valw_sram = prog_buffer_ns(&s_bpp.job[0].prog, v_sram, n, frames);
            valw_ps = prog_buffer_ns(&s_bpp.job[0].prog, v_ps, n, frames);
            // 逐個數值產生器：同一個 output n=9600，buffer 放 SRAM vs PSRAM。
            // 順序同 val_ns 相同：keep, math_now, square_wave_now, tri_now,
            // pulse_wave, pulse, starter（prog_fill_asset 各自 compile 一次）。
            const uint8_t gtypes[7] = {
                NC_PX_SEG_KEEP, NC_PX_SEG_MATH_NOW, NC_PX_SEG_SQUARE_WAVE_NOW,
                NC_PX_SEG_TRI_NOW, NC_PX_SEG_PULSE_WAVE, NC_PX_SEG_PULSE,
                NC_PX_SEG_STARTER,
            };
            for (int gi = 0; gi < 7; gi++) {
                nc_px_prog_t gp;
                prog_fill_asset(&s_bpa, gtypes[gi]);
                if (nc_px_engine_program_compile(&s_bpa, &gp) == ESP_OK) {
                    gen_s[gi] = prog_buffer_ns(&gp, v_sram, n, frames);
                    gen_p[gi] = prog_buffer_ns(&gp, v_ps, n, frames);
                    nc_px_engine_program_free(&gp);
                }
                // 7 個 generator ×2 buffer ×3 repeat ×30 frames 可能超過 5 s task WDT；
                // 7.876 後 decode0 有訂閱 TWDT → 要 nc_task_beat()（vTaskDelay 唔會 reset）。
                vTaskDelay(pdMS_TO_TICKS(1));
                nc_task_beat();
            }
            if (dst12 != NULL) {
                pair_sram = pair_buffer_ns(&s_bpp.job[0], v_sram, n, dst12, frames);
                pair_ps = pair_buffer_ns(&s_bpp.job[0], v_ps, n, dst12, frames);
            }
            const uint32_t wn = (n / 3u) * 3u;
            if (wn >= 3u) {
                wave_sram = wave_buffer_ns(v_sram, wn / 3u, frames);
                wave_ps = wave_buffer_ns(v_ps, wn / 3u, frames);
            }
            // 真正 production 嘅 layout_apply_range（flat RGB hot path）讀 vals：
            // flat 表固定喺 PSRAM，dst 固定喺 PSRAM；只係 vals 放 SRAM／PSRAM。
            if (px <= 16384u && dst12 != NULL) {
                nc_px_flat6_t *flat = heap_caps_malloc(
                    (size_t)px * sizeof(*flat), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
                if (flat != NULL) {
                    nc_px_aprog_t ap;
                    memset(&ap, 0, sizeof(ap));
                    ap.nv = (uint32_t)px;
                    for (uint32_t i = 0; i < px; i++) {
                        flat[i].dst = (uint16_t)i;
                        flat[i].src = (uint16_t)((3u * i) % (uint32_t)px);
                        flat[i].write = NC_PX_WRITE_RGB;
                        flat[i].aprog = 0;
                    }
                    nc_px_layout_t lay;
                    memset(&lay, 0, sizeof(lay));
                    lay.px = (uint32_t)px;
                    lay.naprog = 1;
                    lay.aprog = &ap;
                    lay.nflat = (uint32_t)px;
                    lay.flat = flat;
                    lay.flat_uniform = NC_PX_WRITE_RGB;
                    lay.flat_psram = true;
                    lay.excl = true;
                    layout_sram = layout_buffer_ns(&lay, v_sram, (uint32_t)px,
                                                   (uint8_t *)dst12, frames);
                    layout_ps = layout_buffer_ns(&lay, v_ps, (uint32_t)px,
                                                 (uint8_t *)dst12, frames);
                    heap_caps_free(flat);
                }
            }
        }
        // program metadata（compiled segments）：正常 compile PSRAM 優先；copy 一份落 SRAM。
        const nc_px_prog_t *p = &s_bpp.job[0].prog;
        if (v_sram != NULL && p->seg != NULL && p->n > 0) {
            nc_px_prog_seg_t *segs = heap_caps_malloc(
                (size_t)p->n * sizeof(*segs), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
            if (segs != NULL) {
                memcpy(segs, p->seg, (size_t)p->n * sizeof(*segs));
                nc_px_prog_t ps = *p;
                ps.seg = segs;
                prog_sram = prog_buffer_ns(&ps, v_sram, n, frames);
                prog_ps = prog_buffer_ns(p, v_sram, n, frames);
                heap_caps_free(segs);
            }
        }
        if (v_sram != NULL) {
            heap_caps_free(v_sram);
        }
        if (v_ps != NULL) {
            heap_caps_free(v_ps);
        }
        if (dst12 != NULL) {
            heap_caps_free(dst12);
        }
    }

    (void)snprintf(j, sizeof(j),
                   "{\"px\":%u,\"val_ns\":{\"keep\":%u,\"math_now\":%u,"
                   "\"square\":%u,\"tri_now\":%u,\"pulse_wave\":%u,\"pulse\":%u,\"starter\":%u},"
                   "\"plan_us\":%u,\"frame_ns\":%u,\"sram\":%d,\"per_led\":%d,"
                   "\"canvas\":%d,\"pair12_ns\":%u,\"conv_ns\":%u,\"dither_ns\":%u,"
                   "\"valw_sram_ns\":%u,\"valw_ps_ns\":%u,"
                   "\"genbuf_s\":[%u,%u,%u,%u,%u,%u,%u],"
                   "\"genbuf_p\":[%u,%u,%u,%u,%u,%u,%u],"
                   "\"pair_sram_ns\":%u,\"pair_ps_ns\":%u,"
                   "\"layout_sram_ns\":%u,\"layout_ps_ns\":%u,"
                   "\"wave_sram_ns\":%u,\"wave_ps_ns\":%u,"
                   "\"prog_sram_ns\":%u,\"prog_ps_ns\":%u}",
                   (unsigned)px, (unsigned)v_keep, (unsigned)v_math, (unsigned)v_sq,
                   (unsigned)v_tri,
                   (unsigned)v_pw, (unsigned)v_pu, (unsigned)v_st,
                   (unsigned)plan_us, (unsigned)frame_us, sram, per_led ? 1 : 0,
                   canvas_kind, (unsigned)pair12_ns, (unsigned)conv_ns, (unsigned)dither_ns,
                   (unsigned)valw_sram, (unsigned)valw_ps,
                   (unsigned)gen_s[0], (unsigned)gen_s[1], (unsigned)gen_s[2],
                   (unsigned)gen_s[3], (unsigned)gen_s[4], (unsigned)gen_s[5],
                   (unsigned)gen_s[6], (unsigned)gen_p[0], (unsigned)gen_p[1],
                   (unsigned)gen_p[2], (unsigned)gen_p[3], (unsigned)gen_p[4],
                   (unsigned)gen_p[5], (unsigned)gen_p[6],
                   (unsigned)pair_sram, (unsigned)pair_ps,
                   (unsigned)layout_sram, (unsigned)layout_ps,
                   (unsigned)wave_sram, (unsigned)wave_ps,
                   (unsigned)prog_sram, (unsigned)prog_ps);
    reply_json(ctx, NC4_CMD_HUB_RSP, j);
}
#endif  // NC_TEST_ALLOW_3（pixel 測試組）
#endif  // CONFIG_NETCORE_PIXEL

#if CONFIG_NETCORE_PIXEL
// 0xF089 NCE 隔離測試：唔經 NCM 開機掃描，直接由測試 command load 一個 .nce，
// 設 params、tick、讀 OUT region。payload 係 ASCII：
//   "<absolute path> name=<module name> key=value ..."
// 用於 debug tests-image NCM crash 之前，先獨立驗 plugin/WAMR + NCE 輸出。
#define NC4_CMD_NCETEST 0xF089
static bool nce_test_cat_lookup(const char *name, nc_px_cat_head_t *head,
                                nc_px_cat_param_t *param, uint8_t cap)
{
    uint32_t px = 0;
    bool ok = false;
    uint8_t n = 0;
    if (!nc_mod_param_head(name, &px, &ok, &n)) {
        return false;
    }
    if (head != NULL) {
        head->ok = ok;
        head->px = (uint16_t)((px > 0xFFFFu) ? 0xFFFFu : px);
        head->nparam = n;
    }
    if (param == NULL || cap == 0) {
        return true;
    }
    for (uint8_t i = 0; i < n && i < cap; i++) {
        nc_mod_param_t p;
        if (!nc_mod_param_at(name, i, &p)) {
            break;
        }
        param[i].slot = i;
        param[i].type = (p.type == NC_PX_CAT_TYPE_COLOR || p.type <= NC_PX_CAT_TYPE_BOOL)
                            ? p.type : NC_PX_CAT_TYPE_U16;
        param[i].min = p.min;
        param[i].max = p.max;
        param[i].def = p.def;
        memcpy(param[i].key, p.key, sizeof(param[i].key));
    }
    return true;
}

static void on_ncetest(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    static char j[1536];
    static void *arena;
    static bool ready;
    char in[128];
    if (f->len == 0 || f->len >= sizeof(in)) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"ok\":0,\"err\":\"payload\"}");
        return;
    }
    memcpy(in, f->data, f->len);
    in[f->len] = '\0';
    if (!ready) {
        const nc_plugin_backend_t *be = nc_plugin_wamr_backend();
        esp_err_t e = (be != NULL) ? nc_plugin_set_backend(be) : ESP_ERR_NOT_SUPPORTED;
        if (e == ESP_OK) {
            arena = heap_caps_malloc(65536, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (arena == NULL) {
                arena = heap_caps_malloc(65536, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
            }
            e = (arena != NULL) ? nc_mod_init(arena, 65536) : ESP_ERR_NO_MEM;
        }
        if (e != ESP_OK) {
            (void)snprintf(j, sizeof(j), "{\"ok\":0,\"stage\":\"init\",\"err\":%d}", (int)e);
            reply_json(ctx, NC4_CMD_HUB_RSP, j);
            return;
        }
        ready = true;
    }
    char *save = NULL;
    char *path = strtok_r(in, " ", &save);
    if (path == NULL) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"ok\":0,\"err\":\"path\"}");
        return;
    }
    char name[24] = "";
    const char *base = strrchr(path, '/');
    base = (base != NULL) ? base + 1 : path;
    (void)snprintf(name, sizeof(name), "%s", base);
    char *dot = strrchr(name, '.');
    if (dot != NULL) {
        *dot = '\0';
    }
    char *tok;
    while ((tok = strtok_r(NULL, " ", &save)) != NULL) {
        if (strncmp(tok, "name=", 5) == 0) {
            (void)snprintf(name, sizeof(name), "%s", tok + 5);
            break;
        }
    }
    esp_err_t e = nc_mod_load(path);
    if (e != ESP_OK) {
        (void)snprintf(j, sizeof(j), "{\"ok\":0,\"stage\":\"load\",\"err\":%d,\"nerr\":\"%s\"}",
                       (int)e, nc_plugin_wamr_last_error());
        reply_json(ctx, NC4_CMD_HUB_RSP, j);
        return;
    }
    e = nc_mod_select(name);
    if (e != ESP_OK) {
        (void)snprintf(j, sizeof(j), "{\"ok\":0,\"stage\":\"select\",\"err\":%d,\"name\":\"%s\"}",
                       (int)e, name);
        reply_json(ctx, NC4_CMD_HUB_RSP, j);
        return;
    }
    // first pass: name= token (the tokenizer consumed it); second pass: params from a copy.
    // Reconstruct params from f->data directly (skip path/name tokens).
    char params[128];
    memcpy(params, f->data, f->len);
    params[f->len] = '\0';
    char *psave = NULL;
    char *p = strtok_r(params, " ", &psave);
    p = strtok_r(NULL, " ", &psave);
    bool reg = false;
    for (; p != NULL; p = strtok_r(NULL, " ", &psave)) {
        if (strncmp(p, "name=", 5) == 0) {
            continue;
        }
        if (strcmp(p, "reg=1") == 0) {
            reg = true;
            continue;
        }
        char *eq = strchr(p, '=');
        if (eq == NULL) {
            continue;
        }
        *eq = '\0';
        (void)nc_mod_set_param(name, p, (uint32_t)strtoul(eq + 1, NULL, 0));
    }
    (void)nc_mod_tick();
    (void)nc_mod_tick();
    const uint8_t *out = NULL;
    uint32_t bytes = 0;
    e = nc_mod_region_ptr(name, 0, &out, &bytes);
    if (e != ESP_OK || out == NULL) {
        (void)snprintf(j, sizeof(j), "{\"ok\":0,\"stage\":\"out\",\"err\":%d}", (int)e);
        reply_json(ctx, NC4_CMD_HUB_RSP, j);
        return;
    }
    if (reg) {
        // isolated verified module → simulate NCM's post-scan registry write.
        // Use the loaded module's own params schema via nc_mod_param_*.
        const esp_err_t re = nc_px_registry_write_scan("/data/cache/effect_registry.ncst",
                                                       nce_test_cat_lookup);
        ESP_LOGI("nce.test", "registry scan+nce schema → %s（asset count %d）",
                 esp_err_to_name(re), nc_px_asset_count());
    }
    if (bytes > 256) {
        bytes = 256;
    }
    size_t off = (size_t)snprintf(j, sizeof(j),
                                  "{\"ok\":1,\"name\":\"%s\",\"bytes\":%u,\"hex\":\"",
                                  name, (unsigned)bytes);
    for (uint32_t i = 0; i < bytes && off + 2 < sizeof(j); i++) {
        off += (size_t)snprintf(j + off, sizeof(j) - off, "%02x", out[i]);
    }
    if (off + 2 < sizeof(j)) {
        j[off++] = '"';
        j[off++] = '}';
        j[off] = '\0';
    }
    reply_json(ctx, NC4_CMD_HUB_RSP, j);
}
#endif  // CONFIG_NETCORE_PIXEL（NCE test 要 pixel registry／plugin headers）
// ── 註冊 ──


// ── 0xF050 TCP_SEND：主動連 peer，送一批 NETBENCH 幀（量**單向**吞吐）──
// payload: [ip:4][port:u16 LE][frames:u16 LE][size:u16 LE][flags:u8]
//   flags bit0 = 送完之後問 peer 的 0xF040 op=2 取統計（peer 要係 Net-Core）
// 回覆：{"sent":N,"bytes":B,"ms":T,"kbps":K,"rx":{...}|null}
#define NC4_CMD_TCP_SEND 0xF050

static int nc_tcp_dial(const uint8_t ip[4], uint16_t port, int timeout_ms)
{
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    memcpy(&a.sin_addr.s_addr, ip, 4);

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    int fl = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    int r = connect(fd, (struct sockaddr *)&a, sizeof(a));
    if (r != 0) {
        fd_set wf;
        FD_ZERO(&wf);
        FD_SET(fd, &wf);
        struct timeval tv = { .tv_sec = timeout_ms / 1000,
                              .tv_usec = (timeout_ms % 1000) * 1000 };
        r = select(fd + 1, NULL, &wf, NULL, &tv);
        if (r <= 0) {
            close(fd);
            return -1;
        }
        int err = 0;
        socklen_t el = sizeof(err);
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &el);
        if (err != 0) {
            close(fd);
            return -1;
        }
    }
    fcntl(fd, F_SETFL, fl);
    struct timeval tv = { .tv_sec = 5, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    return fd;
}

// 送 frames 幀、每幀 size bytes 的 NETBENCH payload；回傳實際送出 bytes。
static int64_t nc_tcp_blast(int fd, uint16_t frames, uint16_t size)
{
    const size_t cap = (size_t)size + 64;
    uint8_t *buf = heap_caps_malloc(cap, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        return -1;
    }
    uint8_t *pl = heap_caps_malloc((size_t)size + 5, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (pl == NULL) {
        free(buf);
        return -1;
    }
    memset(pl, 0x5A, (size_t)size + 5);
    pl[0] = 0x03;    // NETBENCH op=3：只記帳、不回覆

    // 先清對方的帳（op=0），否則 stats 係累加的
    {
        uint8_t r[16];
        const int rn = nc4_pack_into(r, sizeof(r), 0xF040, 0xFFFF,
                                     (const uint8_t *)"\x00", 1);
        if (rn > 0) {
            (void)send(fd, r, (size_t)rn, 0);
        }
    }

    int64_t total = 0;
    for (uint16_t i = 0; i < frames; i++) {
        const uint32_t sq = i;
        memcpy(pl + 1, &sq, sizeof(sq));
        const int n = nc4_pack_into(buf, cap, 0xF040, 0xFFFF, pl, (size_t)size + 5);
        if (n <= 0) {
            break;
        }
        int off = 0;
        while (off < n) {
            const int w = send(fd, buf + off, (size_t)(n - off), 0);
            if (w <= 0) {
                goto done;
            }
            off += w;
        }
        total += n;
    }
done:
    free(pl);
    free(buf);
    return total;
}

// 送 op=2，讀回 peer 的統計 JSON（找 "NC" + 0xF004 + CRC 不驗，測試用）
static size_t nc_tcp_fetch_stats(int fd, char *out, size_t cap)
{
    uint8_t q[16];
    const int n = nc4_pack_into(q, sizeof(q), 0xF040, 0xFFFF, (const uint8_t *)"\x02", 1);
    if (n <= 0 || send(fd, q, (size_t)n, 0) != n) {
        return 0;
    }
    uint8_t *rb = heap_caps_malloc(1024, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (rb == NULL) {
        return 0;
    }
    size_t got = 0, off = 0;
    const int64_t deadline = esp_timer_get_time() + 2000000;
    while (esp_timer_get_time() < deadline && got < 1024) {
        const int r = recv(fd, rb + got, 1024 - got, 0);
        if (r <= 0) {
            break;
        }
        got += (size_t)r;
        while (off + 9 <= got) {
            if (rb[off] != 'N' || rb[off + 1] != 'C') {
                off++;
                continue;
            }
            const uint16_t cmd = (uint16_t)(rb[off + 5] | (rb[off + 6] << 8));
            const uint16_t len = (uint16_t)(rb[off + 7] | (rb[off + 8] << 8));
            if (cmd != 0xF004 || off + 9 + len > got) {
                off++;
                continue;
            }
            const uint8_t *d = rb + off + 9;
            size_t dl = len;
            if (dl >= 2 && ((size_t)d[0] | ((size_t)d[1] << 8)) == dl - 2) {
                d += 2;
                dl -= 2;
            }
            if (dl >= cap) {
                dl = cap - 1;
            }
            memcpy(out, d, dl);
            out[dl] = '\0';
            free(rb);
            return dl;
        }
    }
    free(rb);
    return 0;
}

static void __attribute__((unused)) on_tcp_send(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (f->len < 11) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"args\"}");
        return;
    }
    uint8_t ip[4];
    memcpy(ip, f->data, 4);
    uint16_t port, frames, size;
    memcpy(&port, f->data + 4, 2);
    memcpy(&frames, f->data + 6, 2);
    memcpy(&size, f->data + 8, 2);
    const uint8_t flags = f->data[10];
    if (frames == 0 || frames > 4096 || size > NC4_MAX_PAYLOAD - 16) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"range\"}");
        return;
    }

    const int fd = nc_tcp_dial(ip, port, 5000);
    if (fd < 0) {
        reply_json(ctx, NC4_CMD_HUB_RSP, "{\"err\":\"connect\"}");
        return;
    }
    const int64_t t0 = esp_timer_get_time();
    const int64_t sent = nc_tcp_blast(fd, frames, size);
    const int64_t us = esp_timer_get_time() - t0;

    char rx[512];
    size_t rxn = 0;
    if (flags & 1) {
        rxn = nc_tcp_fetch_stats(fd, rx, sizeof(rx));
    }
    close(fd);

    const double kbps = (us > 0 && sent > 0)
                        ? (double)sent * 1000000.0 / (double)us / 1024.0 : 0.0;
    char j[900];
    snprintf(j, sizeof(j),
             "{\"sent\":%lld,\"frames\":%u,\"size\":%u,\"us\":%lld,\"kbps\":%.0f,\"rx\":%s%s%s}",
             (long long)sent, (unsigned)frames, (unsigned)size, (long long)us, kbps,
             rxn ? "" : "null", rxn ? "" : "", rxn ? rx : "");
    reply_json(ctx, NC4_CMD_HUB_RSP, j);
}

// P4 開機自動掃描：等 Wi-Fi 連上之後，對 peer 逐個 size 跑一次。
// peer 寫死 192.168.4.1:6000（S3 的 AP + NC4 TCP listener），純測試用。
#if CONFIG_IDF_TARGET_ESP32P4
#define NETAUTO_PEER  "192.168.4.1"
#define NETAUTO_PORT  6000

static void netauto_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(25000));      // 等 Wi-Fi 連上
    static const uint16_t sizes[] = { 512, 1024, 2048, 4096, 8192 };
    const uint8_t ip[4] = { 192, 168, 4, 1 };
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        const int fd = nc_tcp_dial(ip, NETAUTO_PORT, 5000);
        if (fd < 0) {
            ESP_LOGE(TAG, "NETAUTO size=%u connect 失敗", (unsigned)sizes[i]);
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        const int64_t t0 = esp_timer_get_time();
        const int64_t sent = nc_tcp_blast(fd, 100, sizes[i]);
        const int64_t us = esp_timer_get_time() - t0;
        char rx[512];
        const size_t rxn = nc_tcp_fetch_stats(fd, rx, sizeof(rx));
        close(fd);
        ESP_LOGW(TAG, "NETAUTO size=%u sent=%lld us=%lld kbps=%.0f rx=%s",
                 (unsigned)sizes[i], (long long)sent, (long long)us,
                 (us > 0) ? (double)sent * 1e6 / (double)us / 1024.0 : 0.0,
                 rxn ? rx : "-");
        vTaskDelay(pdMS_TO_TICKS(1500));
    }
    ESP_LOGW(TAG, "NETAUTO 完成");
    vTaskDelete(NULL);
}

void nc_test_action_netauto_boot(void)
{
    xTaskCreatePinnedToCore(netauto_task, "netauto", 6144, NULL, 3, NULL, 1);
}
#else
void nc_test_action_netauto_boot(void) { }
#endif


// ── 0xF02B BUF_BENCH：nc_buf 現況 vs（mask＋barrier）vs kfifo 式 ring ──
//
// 同一輪、同一塊板、同一個 task 內跑完，避免跨 build／跨板比較。
// 每個 test 都做「寫入 1,024 B → 消費」的完整循環，量 us／ns·frame／MB·s⁻¹。
//   fifo_real    nc_buf FIFO（現況：% n、state machine、零複製交格）
//   slot_pct     同一種格算法的最小實作，% n
//   slot_mask    同上，n 是 2 的冪 → & (n-1)
//   slot_mask_f  同 slot_mask，publish／consume 加 release／acquire fence
//   kfifo_frame  kfifo 式 byte ring（mask、in/out、fence、copy in＋copy out）
//   stream_real  nc_buf STREAM（線性＋memmove 壓實）
//   stream_kf    kfifo 式 byte ring 的串流版（copy in、原地掃描 consume）
//
// 注意：slot 系是**零複製**（consumer 直接讀格）；kfifo 系是 copy out。
// 這個差別就是兩邊最大的語義差異，不是量測誤差。
#define NC4_CMD_BUF_BENCH 0xF02B

#define BB_SLOT   1024u
#define BB_SLOTS  8u

static uint8_t s_bb_src[BB_SLOT] __attribute__((aligned(64)));
static uint8_t s_bb_slot_mem[BB_SLOT * BB_SLOTS] __attribute__((aligned(64)));
static uint8_t s_bb_stream[8192] __attribute__((aligned(64)));
static uint8_t s_bb_kf[8192] __attribute__((aligned(64)));
static uint8_t s_bb_scratch[BB_SLOT] __attribute__((aligned(64)));
static bool s_bb_src_ready;

static void bb_src_init(void)
{
    if (s_bb_src_ready) {
        return;
    }
    for (uint32_t i = 0; i < BB_SLOT; i++) {
        s_bb_src[i] = (uint8_t)(i * 31u + 7u);
    }
    s_bb_src_ready = true;
}

// 最小格環：同 nc_buf FIFO 同一種索引寫法，但沒有 descriptor／state machine 開銷。
typedef struct {
    uint8_t *mem;
    uint16_t n, mask;
    uint16_t w, r;
    uint8_t  ready[BB_SLOTS];
} bb_slot_t;

static void bb_slot_ring(uint32_t iters, int mode, uint64_t *us, uint32_t *chk)
{
    bb_slot_t s = { .mem = s_bb_slot_mem, .n = (uint16_t)BB_SLOTS,
                    .mask = (uint16_t)(BB_SLOTS - 1u), .w = 0, .r = 0 };
    memset(s.ready, 0, sizeof(s.ready));
    uint32_t c = 0;
    const int64_t t0 = esp_timer_get_time();
    for (uint32_t i = 0; i < iters; i++) {
        memcpy(s.mem + (size_t)s.w * BB_SLOT, s_bb_src, BB_SLOT);
        if (mode == 2) {
            __atomic_thread_fence(__ATOMIC_RELEASE);
        }
        s.ready[s.w] = 1u;
        s.w = (mode == 0) ? (uint16_t)((s.w + 1u) % s.n)
                          : (uint16_t)((s.w + 1u) & s.mask);
        if (mode == 2) {
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
        }
        if (s.ready[s.r]) {
            c ^= ((const uint32_t *)(s.mem + (size_t)s.r * BB_SLOT))[0];
            s.ready[s.r] = 0u;
            s.r = (mode == 0) ? (uint16_t)((s.r + 1u) % s.n)
                              : (uint16_t)((s.r + 1u) & s.mask);
        }
    }
    *us = (uint64_t)(esp_timer_get_time() - t0);
    *chk = c;
}

// kfifo 式 byte ring：in/out 單調計數、size 2 的冪、mask 繞回、release/acquire。
typedef struct {
    uint8_t *mem;
    uint32_t size, mask;
    uint32_t in, out;
} bb_kf_t;

static inline uint32_t bb_kf_put(bb_kf_t *f, const void *src, uint32_t len)
{
    const uint32_t in = f->in, out = f->out;
    uint32_t space = f->size - (in - out);
    if (len > space) {
        len = space;
    }
    uint32_t off = in & f->mask;
    uint32_t first = f->size - off;
    if (first > len) {
        first = len;
    }
    memcpy(f->mem + off, src, first);
    if (len > first) {
        memcpy(f->mem, (const uint8_t *)src + first, len - first);
    }
    __atomic_thread_fence(__ATOMIC_RELEASE);
    f->in = in + len;
    return len;
}

static inline uint32_t bb_kf_get(bb_kf_t *f, void *dst, uint32_t len)
{
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    const uint32_t in = f->in, out = f->out;
    const uint32_t used = in - out;
    if (len > used) {
        len = used;
    }
    uint32_t off = out & f->mask;
    uint32_t first = f->size - off;
    if (first > len) {
        first = len;
    }
    memcpy(dst, f->mem + off, first);
    if (len > first) {
        memcpy((uint8_t *)dst + first, f->mem, len - first);
    }
    f->out = out + len;
    return len;
}


// 線性 STREAM 的最小實作：同 nc_buf STREAM 一樣「尾巴唔夠位就 memmove 壓實」。
typedef struct {
    uint8_t *mem;
    uint32_t cap, off, end;
} bb_lin_t;

static inline uint32_t bb_lin_write(bb_lin_t *s, const void *src, uint32_t len)
{
    if (s->end + len > s->cap) {
        const uint32_t used = s->end - s->off;
        if (s->off > 0) {
            memmove(s->mem, s->mem + s->off, used);
            s->off = 0;
            s->end = used;
        }
        if (len > s->cap - s->end) {
            len = s->cap - s->end;
        }
    }
    memcpy(s->mem + s->end, src, len);
    s->end += len;
    return len;
}

static inline void bb_lin_skip(bb_lin_t *s, uint32_t n)
{
    const uint32_t used = s->end - s->off;
    if (n > used) {
        n = used;
    }
    s->off += n;
    if (s->off == s->end) {
        s->off = s->end = 0;
    }
}

static void bb_lin_wrap(uint32_t iters, uint64_t *us, uint32_t *chk)
{
    bb_lin_t s = { .mem = s_bb_stream, .cap = sizeof(s_bb_stream), .off = 0, .end = 0 };
    uint32_t c = 0;
    const int64_t t0 = esp_timer_get_time();
    for (uint32_t i = 0; i < iters; i++) {
        if (s.end - s.off > s.cap / 2u) {
            bb_lin_skip(&s, BB_SLOT);
        }
        (void)bb_lin_write(&s, s_bb_src, BB_SLOT);
        c ^= s.mem[s.off];
    }
    *us = (uint64_t)(esp_timer_get_time() - t0);
    *chk = c;
}

static void bb_ncbuf_stream_wrap(uint32_t iters, uint64_t *us, uint32_t *chk)
{
    nc_buf_t *b = nc_buf_create("bb.swrap", NC_BUF_SRAM, sizeof(s_bb_stream), 1,
                                NC_BUF_F_RUNTIME | NC_BUF_F_STREAM);
    if (b == NULL) {
        *us = 0;
        *chk = 0;
        return;
    }
    uint32_t c = 0;
    const int64_t t0 = esp_timer_get_time();
    for (uint32_t i = 0; i < iters; i++) {
        if (nc_buf_pending(b) > sizeof(s_bb_stream) / 2u) {
            (void)nc_buf_skip(b, BB_SLOT);
        }
        (void)nc_buf_write(b, s_bb_src, BB_SLOT);
        uint32_t len = 0;
        const uint8_t *p = nc_buf_read_ptr(b, &len);
        if (p != NULL) {
            c ^= p[0];
        }
    }
    *us = (uint64_t)(esp_timer_get_time() - t0);
    *chk = c;
    (void)nc_buf_release(b);
}

static void bb_kf_stream_wrap(uint32_t iters, uint64_t *us, uint32_t *chk)
{
    bb_kf_t f = { .mem = s_bb_kf, .size = sizeof(s_bb_kf),
                  .mask = (uint32_t)(sizeof(s_bb_kf) - 1u), .in = 0, .out = 0 };
    uint32_t c = 0;
    const int64_t t0 = esp_timer_get_time();
    for (uint32_t i = 0; i < iters; i++) {
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (f.in - f.out > f.size / 2u) {
            f.out += BB_SLOT;
        }
        (void)bb_kf_put(&f, s_bb_src, BB_SLOT);
        c ^= f.mem[f.out & f.mask];
    }
    *us = (uint64_t)(esp_timer_get_time() - t0);
    *chk = c;
}


static void bb_lin_nowrap(uint32_t iters, uint64_t *us, uint32_t *chk)
{
    bb_lin_t s = { .mem = s_bb_stream, .cap = sizeof(s_bb_stream), .off = 0, .end = 0 };
    uint32_t c = 0;
    const int64_t t0 = esp_timer_get_time();
    for (uint32_t i = 0; i < iters; i++) {
        (void)bb_lin_write(&s, s_bb_src, BB_SLOT);
        c ^= s.mem[s.off];
        bb_lin_skip(&s, BB_SLOT);
    }
    *us = (uint64_t)(esp_timer_get_time() - t0);
    *chk = c;
}

static void bb_ncbuf_ring(uint32_t iters, uint64_t *us, uint32_t *chk, bool wrap)
{
    nc_buf_t *b = nc_buf_create("bb.ring", NC_BUF_SRAM, sizeof(s_bb_stream), 1,
                                NC_BUF_F_RUNTIME | NC_BUF_F_STREAM | NC_BUF_F_RING);
    if (b == NULL) {
        *us = 0;
        *chk = 0;
        return;
    }
    uint32_t c = 0;
    const int64_t t0 = esp_timer_get_time();
    for (uint32_t i = 0; i < iters; i++) {
        if (wrap && nc_buf_pending(b) > sizeof(s_bb_stream) / 2u) {
            (void)nc_buf_skip(b, BB_SLOT);
        }
        (void)nc_buf_write(b, s_bb_src, BB_SLOT);
        const uint8_t *p0 = NULL, *p1 = NULL;
        uint32_t n0 = 0, n1 = 0;
        (void)nc_buf_read_segments(b, &p0, &n0, &p1, &n1);
        if (p0 != NULL) {
            c ^= p0[0];
        }
        if (!wrap) {
            (void)nc_buf_skip(b, BB_SLOT);
        }
    }
    *us = (uint64_t)(esp_timer_get_time() - t0);
    *chk = c;
    (void)nc_buf_release(b);
}

static void bb_ncbuf_ring_nowrap(uint32_t iters, uint64_t *us, uint32_t *chk)
{
    bb_ncbuf_ring(iters, us, chk, false);
}

static void bb_ncbuf_ring_wrap(uint32_t iters, uint64_t *us, uint32_t *chk)
{
    bb_ncbuf_ring(iters, us, chk, true);
}

static void bb_ncbuf_fifo(uint32_t iters, uint64_t *us, uint32_t *chk)
{
    nc_buf_t *b = nc_buf_create("bb.fifo", NC_BUF_SRAM, BB_SLOT, (uint16_t)BB_SLOTS,
                                NC_BUF_F_RUNTIME | NC_BUF_F_FIFO);
    if (b == NULL) {
        *us = 0;
        *chk = 0;
        return;
    }
    uint32_t c = 0;
    const int64_t t0 = esp_timer_get_time();
    for (uint32_t i = 0; i < iters; i++) {
        void *p = nc_buf_put_begin(b, 0);
        if (p == NULL) {
            continue;
        }
        memcpy(p, s_bb_src, BB_SLOT);
        (void)nc_buf_put_end(b, BB_SLOT);
        uint32_t len = 0, off = 0;
        const void *q = nc_buf_get(b, &len, &off);
        if (q != NULL) {
            c ^= ((const uint32_t *)q)[0];
            (void)nc_buf_get_end(b);
        }
    }
    *us = (uint64_t)(esp_timer_get_time() - t0);
    *chk = c;
    (void)nc_buf_release(b);
}

static void bb_ncbuf_stream(uint32_t iters, uint64_t *us, uint32_t *chk)
{
    nc_buf_t *b = nc_buf_create("bb.strm", NC_BUF_SRAM, sizeof(s_bb_stream), 1,
                                NC_BUF_F_RUNTIME | NC_BUF_F_STREAM);
    if (b == NULL) {
        *us = 0;
        *chk = 0;
        return;
    }
    uint32_t c = 0;
    const int64_t t0 = esp_timer_get_time();
    for (uint32_t i = 0; i < iters; i++) {
        (void)nc_buf_write(b, s_bb_src, BB_SLOT);
        uint32_t len = 0;
        const uint8_t *p = nc_buf_read_ptr(b, &len);
        if (p != NULL) {
            c ^= p[0];
            (void)nc_buf_skip(b, len);
        }
    }
    *us = (uint64_t)(esp_timer_get_time() - t0);
    *chk = c;
    (void)nc_buf_release(b);
}

static void bb_kf_frames(uint32_t iters, uint64_t *us, uint32_t *chk)
{
    bb_kf_t f = { .mem = s_bb_kf, .size = sizeof(s_bb_kf),
                  .mask = (uint32_t)(sizeof(s_bb_kf) - 1u), .in = 0, .out = 0 };
    uint32_t c = 0;
    const int64_t t0 = esp_timer_get_time();
    for (uint32_t i = 0; i < iters; i++) {
        (void)bb_kf_put(&f, s_bb_src, BB_SLOT);
        if (bb_kf_get(&f, s_bb_scratch, BB_SLOT) != 0) {
            c ^= ((const uint32_t *)s_bb_scratch)[0];
        }
    }
    *us = (uint64_t)(esp_timer_get_time() - t0);
    *chk = c;
}

static void bb_kf_stream(uint32_t iters, uint64_t *us, uint32_t *chk)
{
    bb_kf_t f = { .mem = s_bb_kf, .size = sizeof(s_bb_kf),
                  .mask = (uint32_t)(sizeof(s_bb_kf) - 1u), .in = 0, .out = 0 };
    uint32_t c = 0;
    const int64_t t0 = esp_timer_get_time();
    for (uint32_t i = 0; i < iters; i++) {
        (void)bb_kf_put(&f, s_bb_src, BB_SLOT);
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        const uint32_t out = f.out, in = f.in;
        const uint32_t used = in - out;
        if (used > 0) {
            const uint32_t off = out & f.mask;
            c ^= f.mem[off];
            f.out = out + used;
        }
    }
    *us = (uint64_t)(esp_timer_get_time() - t0);
    *chk = c;
}

static int bb_put(char *buf, size_t cap, const char *name,
                  uint64_t us, uint32_t chk, uint32_t iters)
{
    const double bytes = (double)iters * (double)BB_SLOT;
    const double mb_s = (us > 0) ? bytes / (double)us : 0.0;   // B/µs = MB/s（十進位）
    const double ns = (iters > 0) ? (double)us * 1000.0 / (double)iters : 0.0;
    return snprintf(buf, cap, "\"%s\":{\"us\":%llu,\"ns\":%.1f,\"mb\":%.1f,\"c\":%u}",
                    name, (unsigned long long)us, ns, mb_s, (unsigned)chk);
}

static void __attribute__((unused)) on_buf_bench(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    uint32_t iters = 30000;
    if (f->len >= 4) {
        const uint32_t v = (uint32_t)f->data[0] | ((uint32_t)f->data[1] << 8) |
                           ((uint32_t)f->data[2] << 16) | ((uint32_t)f->data[3] << 24);
        if (v >= 1000 && v <= 500000) {
            iters = v;
        }
    }
    bb_src_init();

    uint64_t us[13] = {0};
    uint32_t ck[13] = {0};
    bb_slot_ring(iters, 0, &us[0], &ck[0]);        // slot_pct
    bb_slot_ring(iters, 1, &us[1], &ck[1]);        // slot_mask
    bb_slot_ring(iters, 2, &us[2], &ck[2]);        // slot_mask_f
    bb_ncbuf_fifo(iters, &us[3], &ck[3]);          // fifo_real
    bb_ncbuf_stream(iters, &us[4], &ck[4]);        // stream_real
    bb_kf_frames(iters, &us[5], &ck[5]);           // kfifo_frame
    bb_kf_stream(iters, &us[6], &ck[6]);           // stream_kf
    bb_lin_wrap(iters, &us[7], &ck[7]);            // lin_wrap
    bb_ncbuf_stream_wrap(iters, &us[8], &ck[8]);   // stream_real_wrap
    bb_kf_stream_wrap(iters, &us[9], &ck[9]);      // stream_kf_wrap
    bb_lin_nowrap(iters, &us[10], &ck[10]);        // lin_nowrap
    bb_ncbuf_ring_nowrap(iters, &us[11], &ck[11]); // ring_real
    bb_ncbuf_ring_wrap(iters, &us[12], &ck[12]);   // ring_real_wrap

    static char j[2600];
    int off = snprintf(j, sizeof(j), "{\"n\":%u,\"slot\":%u,", (unsigned)iters, (unsigned)BB_SLOT);
    if (off < 0) {
        return;
    }
    static const char *names[13] = { "slot_pct", "slot_mask", "slot_mask_f", "fifo_real",
                                     "stream_real", "kfifo_frame", "stream_kf",
                                     "lin_wrap", "stream_real_wrap", "stream_kf_wrap",
                                     "lin_nowrap", "ring_real", "ring_real_wrap" };
    for (int i = 0; i < 13 && off > 0 && (size_t)off < sizeof(j); i++) {
        const int w = bb_put(j + off, sizeof(j) - (size_t)off, names[i],
                             us[i], ck[i], iters);
        if (w > 0) {
            off += w;
            if ((size_t)off < sizeof(j) - 1) {
                j[off++] = ',';
                j[off] = '\0';
            }
        }
    }
    if (off > 0 && j[off - 1] == ',') {
        j[off - 1] = '}';
    } else if (off > 0 && (size_t)off < sizeof(j) - 1) {
        j[off++] = '}';
        j[off] = '\0';
    }
    reply_json(ctx, NC4_CMD_DEV_RSP, j);
}


// ── 0xF02F PARSER_SELFTEST：環形 parser 的跨環 frame ──
#define NC4_CMD_PARSER_SELFTEST 0xF02F

static void __attribute__((unused)) on_parser_selftest(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    const bool ok = nc4_parser_selftest();
    uint32_t rus = 0, lus = 0, rn = 0, ln = 0;
    const bool okb = nc4_parser_bench(2000, 1024, &rus, &lus, &rn, &ln);
    char j[256];
    snprintf(j, sizeof(j),
             "{\"parser_ring\":%s,\"bench_ok\":%s,\"n\":2000,"
             "\"ring_us\":%u,\"lin_us\":%u,\"ring_n\":%u,\"lin_n\":%u,"
             "\"ring_rate\":%.1f,\"lin_rate\":%.1f}",
             ok ? "true" : "false", okb ? "true" : "false",
             (unsigned)rus, (unsigned)lus, (unsigned)rn, (unsigned)ln,
             rus ? 2000.0e6 / (double)rus : 0.0,
             lus ? 2000.0e6 / (double)lus : 0.0);
    reply_json(ctx, NC4_CMD_DEV_RSP, j);
}

// 0xF00D CDC_TX_BENCH／0xF011 CDC_DUPLEX（原本喺 main；經 production drv_usb）
// 同表項用同一組 gate（NC_TEST_ALLOW_1）：ID 唔收就成段唔編，唔會 -Wunused-function。
#if defined(NC_TEST_ALLOW_1) && NC_TEST_ALLOW_1
static uint8_t s_bench_pat[4096];

static void bench_pat_fill(void)
{
    static const char hex[] = "0123456789abcdef";
    for (size_t i = 0; i < sizeof(s_bench_pat); i++) {
        s_bench_pat[i] = (uint8_t)hex[i % (sizeof(hex) - 1)];
    }
}

// 0xF011 CDC_DUPLEX：喺**獨立 task** 連續推 IN 資料 N 毫秒（或者 bytes 用完）。
// 目的：decode 保持空閒，這樣同一時間可以由主機灌 OUT，量真正的雙向分享。
static void cdc_stream_task(void *arg)
{
    const uint32_t bytes = (uint32_t)(uintptr_t)arg;
    bench_pat_fill();
    size_t left = bytes;
    while (left > 0) {
        size_t n = (left > 4096) ? 4096 : left;
        size_t off = 0;
        while (off < n) {
            const size_t k = nc_usb_cdc_write(0, s_bench_pat, n - off);
            if (k == 0) {
                vTaskDelay(1);
                continue;
            }
            off += k;
        }
        left -= n;
    }
    (void)nc_usb_cdc_flush(0, 1000);
    vTaskDelete(NULL);
}


static void on_cdc_duplex(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    uint32_t bytes = 4u * 1024u * 1024u;
    if (f->len >= 4) {
        bytes = (uint32_t)f->data[0] | ((uint32_t)f->data[1] << 8) |
                ((uint32_t)f->data[2] << 16) | ((uint32_t)f->data[3] << 24);
    }
    if (bytes == 0 || bytes > (16u << 20)) {
        bytes = 4u << 20;
    }
    if (xTaskCreatePinnedToCore(cdc_stream_task, "cdc_str", 3072,
                                (void *)(uintptr_t)bytes, 3, NULL, 0) != pdPASS) {
        reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"task\"}");
        return;
    }
    char js[96];
    snprintf(js, sizeof(js), "{\"stream\":%u}", (unsigned)bytes);
    reply_json(ctx, NC4_CMD_DEV_RSP, js);
}


static void on_cdc_tx_bench(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (f->len < 7) {
        reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"bytes/chunk/mode\"}");
        return;
    }
    uint32_t bytes = (uint32_t)f->data[0] | ((uint32_t)f->data[1] << 8) |
                     ((uint32_t)f->data[2] << 16) | ((uint32_t)f->data[3] << 24);
    const uint16_t chunk = (uint16_t)f->data[4] | ((uint16_t)f->data[5] << 8);
    const uint8_t mode = f->data[6];

    const size_t ch = (chunk == 0 || chunk > sizeof(s_bench_pat)) ? 64 : chunk;
    if (bytes == 0 || bytes > (8u << 20)) {
        bytes = 65536;      // 上限 8 MB（mode 3 兩條介面要有 1 秒以上才量得準），預設 64 KB
    }

    bench_pat_fill();
    const int64_t t0 = esp_timer_get_time();
    // 3 秒截止：主機中途唔讀（或工具被 kill）時 FIFO 永遠滿，write_queue 一直回 0。
    // 以前係 `taskYIELD()` 無限自旋 —— 只會讓給同／更高優先級，decode 會永遠卡死
    // （2026-11-07 實測：CDC TX 壓測中途 kill 工具 → 裝置完全唔答指令，要斷電）。
    const int64_t deadline = t0 + 8000000;
    uint32_t stalls = 0;
    bool aborted = false;
    size_t left = bytes;
    uint32_t seq = 0;
    (void)seq;      // 只有 CONFIG_TINYUSB_CDC_COUNT >= 2 的分支會用
    while (left > 0) {
        size_t n = (left > ch) ? ch : left;
        // mode 3 = 兩條 CDC 交替（每條一條獨立 bulk endpoint）：
        // 各自有自己的 4 KB FIFO，兩邊同時排空 → 總量應該接近 2 倍。
        uint8_t itf = 0;
#if CONFIG_TINYUSB_CDC_COUNT >= 2
        if (mode == 3 && ((seq++ & 1) != 0)) {
            itf = 1;
        }
#endif
        size_t off = 0;
        while (off < n) {
            // FIFO 滿會回比較少 → 讓 TinyUSB task（prio 5，高過 decode 的 4）排空
            const size_t k = nc_usb_cdc_write(itf, s_bench_pat, n - off);
            if (k == 0) {
                stalls++;
                if (esp_timer_get_time() > deadline) {
                    aborted = true;
                    break;
                }
                vTaskDelay(1);      // 真阻塞：讓低優先級 task 亦有機會跑
                continue;
            }
            off += k;
        }
        if (aborted) {
            break;
        }
        left -= n;
        if (mode == 1 || mode == 3) {
            (void)nc_usb_cdc_flush(itf, 0);
        }
    }
    (void)nc_usb_cdc_flush(0, 1000);
#if CONFIG_TINYUSB_CDC_COUNT >= 2
    if (mode == 3) {
        (void)nc_usb_cdc_flush(1, 1000);
    }
#endif
    const int64_t us = esp_timer_get_time() - t0;

    char js[160];
    snprintf(js, sizeof(js),
             "{\"bytes\":%u,\"left\":%u,\"aborted\":%d,\"chunk\":%u,\"mode\":%u,\"dev_us\":%lld,\"stalls\":%u}",
             (unsigned)bytes, (unsigned)left, aborted ? 1 : 0, (unsigned)ch, (unsigned)mode,
             (long long)us,
             (unsigned)stalls);
    ESP_LOGW(TAG, "CDC_TX_BENCH %s", js);
    reply_json(ctx, NC4_CMD_DEV_RSP, js);
}
#endif  // CDC bench（NC_TEST_ALLOW_1）

// ── 0xF012–0xF019 SD bench（原本喺 main.c 的 NC_ENABLE_TESTS 區塊）──
//
// 為什麼搬嚟 lab：量測指令住 modules/lab（2026-11-29 用家定案），firmware 只留產品。
// 卡／VFS／STATUS 仍然由 main 的 production sd_boot() 管理；呢度只經 production
// driver/drv_sd（nc_drv_sd_*）取 handle、raw sector、sector 計數 —— 同 0xF00D
// CDC bench 經 drv_usb 取 CDC write 完全同一個做法（audit §7／handover §3）。
//
// 行為刻意同搬之前一模一樣（命令號、payload、JSON 欄位、數字語義都唔變），
// 咁 status §7.16 的舊數字仍然可以直接對比。
//
// 同表項用同一組 gate（SOC + NC_TEST_ALLOW_1）：呢個 ID 唔收就成段唔編，
// 唔會出現「handler 有編、表冇收」的 -Wunused-function。
#if CONFIG_SOC_SDMMC_HOST_SUPPORTED && defined(NC_TEST_ALLOW_1) && NC_TEST_ALLOW_1
// 三個 SD 測試指令共用一個 64 KB、512 對齊的緩衝（互斥使用），
// 避免每個 bench 各佔 64 KB .bss（之前三個加起來 192 KB，開機就可能爆 DRAM）。
#define SD_BENCH_BUF_BYTES (64 * 1024)
static uint8_t *s_sd_bench_buf;          // 按需配置（見 sd_bench_buf_get）
static bool s_sd_buf_in_psram;

// 64 KB bench 緩衝按需配置，預設放**內部 RAM**：
// S3 的 SDMMC DMA 到不了 PSRAM（SOC_SDMMC_PSRAM_DMA_CAPABLE 只有 P4 有），
// 放在 PSRAM 的話 IDF 會自己開一個內部 bounce buffer 再複製一次 —— 量到的
// 速度就變成「PSRAM + 複製」，唔係卡本身。想要對照可以喺 0xF012 帶 mem=1。
static esp_err_t sd_bench_buf_get(bool in_psram)
{
    if (s_sd_bench_buf != NULL && s_sd_buf_in_psram == in_psram) {
        return ESP_OK;
    }
    if (s_sd_bench_buf != NULL) {
        heap_caps_free(s_sd_bench_buf);
        s_sd_bench_buf = NULL;
    }
    const uint32_t caps = in_psram ? MALLOC_CAP_SPIRAM
                                   : (MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    s_sd_bench_buf = heap_caps_aligned_alloc(512, SD_BENCH_BUF_BYTES, caps);
    if (s_sd_bench_buf == NULL) {
        ESP_LOGE(TAG, "SD bench 緩衝配置失敗（%s %d B；largest free=%u B）",
                 in_psram ? "PSRAM" : "內部", SD_BENCH_BUF_BYTES,
                 (unsigned)heap_caps_get_largest_free_block(
                     in_psram ? MALLOC_CAP_SPIRAM : (MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL)));
        return ESP_ERR_NO_MEM;
    }
    s_sd_buf_in_psram = in_psram;
    ESP_LOGW(TAG, "SD bench 緩衝 %d B → %s（%p）", SD_BENCH_BUF_BYTES,
             in_psram ? "PSRAM" : "內部 DMA", s_sd_bench_buf);
    return ESP_OK;
}

// 開機時先預約 64 KB：SD bench 指定 512-aligned **內部 DMA**（S3 SDMMC 到不了 PSRAM）。
// 2026-11-29 Control-Panel-F 實測：等到 0xF012 才配，內部 heap 已被 WAMR／任務 stack
// 切碎 → largest free DMA < 64 KB → 每個指令都回 {"err":"buf"}，SD bench 完全跑唔到。
// lab_boot（B07 commit 之後、任務未開）時仍有 ~86 KB（另一種開機次序 69.6 KB）連續
// DMA，配得到。
// 只在有 SD 卡（nc_drv_sd_ready）才預約，唔會白食其他板 64 KB。
static void sd_bench_buf_reserve(void)
{
    if (!nc_drv_sd_ready() || s_sd_bench_buf != NULL) {
        return;
    }
    const esp_err_t err = sd_bench_buf_get(false);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SD bench 緩衝開機預約失敗：%s（largest DMA=%u B）",
                 esp_err_to_name(err),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL));
    }
}

// SD 寫入／讀取 bench：**獨立 task**（8 KB stack）。
// 之前寫在 decode 內 → FATFS 寫入路徑（f_write→disk_write→sdmmc）把 decode 的
// 5,120 B stack 打爆 → 每次都重啟。搬去自己的 task 之後，decode 保持空閒。
static volatile uint32_t s_sd_calls, s_sd_sectors;
static volatile int s_sd_open_errno;
static volatile int s_sd_fr2 = -1;      // 直接 f_open("N:/...") 的 FRESULT（繞過 VFS）
static volatile int s_sd_raw_wr = -1;   // 同一刻用 raw sdmmc 寫 1 個 sector 的結果
static volatile int s_sd_raw_rd = -1;
static volatile uint32_t s_sd_rd_calls, s_sd_rd_sectors;
static volatile bool s_sd_fresh;
static volatile int s_sd_state;          // 0 idle / 1 running / 2 done / 3 error
static double s_sd_wr_kbs, s_sd_rd_kbs, s_sd_create_kbs;
static uint32_t s_sd_clus_b;
static unsigned s_sd_bus;
static int s_sd_freq_khz;

static void sd_bench_task(void *arg)
{
    (void)arg;
    uint8_t *buf = s_sd_bench_buf;
    const uint32_t total = 2u * 1024u * 1024u;
    char path[64];
    snprintf(path, sizeof(path), "%s/bench.bin", nc_drv_sd_mount());
    memset(buf, 0x5A, SD_BENCH_BUF_BYTES);

    // 同一刻先做一次 raw 讀寫（MBR 空隙，安全）：分得清「卡／驅動壞」定「FATFS 壞」
    {
        uint8_t sec[512] __attribute__((aligned(512)));
        memset(sec, 0xA5, sizeof(sec));
        s_sd_raw_rd = (int)nc_drv_sd_read_sectors(sec, 100, 1);
        s_sd_raw_wr = (int)nc_drv_sd_write_sectors(sec, 100, 1);
    }

    // 再繞過 VFS，直接用 FATFS 開同一個位置：分得清「VFS 壞」定「FAT 壞」
    {
        char fpath[32];
        snprintf(fpath, sizeof(fpath), "%s/bench.dir.bin", nc_drv_sd_drive());
        FIL fil;
        const FRESULT fr = f_open(&fil, fpath, FA_CREATE_ALWAYS | FA_WRITE);
        s_sd_fr2 = (int)fr;
        if (fr == FR_OK) {
            f_close(&fil);
            (void)f_unlink(fpath);
        }
    }

    if (s_sd_fresh) {
        remove(path);          // 強制重新配置（對照「原地覆寫」）
    }

    // 連續寫：檔案存在且大小正確就由 offset 0 覆寫（唔重新配置 cluster → 唔會碎片化）
    FILE *fp = fopen(path, "r+b");
    if (fp != NULL) {
        fseek(fp, 0, SEEK_END);
        if (ftell(fp) != (long)total) {
            fclose(fp);
            remove(path);
            fp = NULL;
        } else {
            fclose(fp);
            fp = NULL;
        }
    }
    if (fp == NULL) {
        const int64_t c0 = esp_timer_get_time();
        errno = 0;
        fp = fopen(path, "wb");
        s_sd_open_errno = (fp == NULL) ? (errno ? errno : -1) : 0;
        uint32_t init = 0;
        while (fp != NULL && init < total) {
            const size_t n = (total - init < SD_BENCH_BUF_BYTES) ? (total - init) : SD_BENCH_BUF_BYTES;
            if (fwrite(buf, 1, n, fp) != n) break;
            init += (uint32_t)n;
            // 計時迴圈內唔可以讓 CPU：1 tick = 1 ms（HZ=1000），
            // 4 KB chunk 寫 2 MB 會憑空多 512 ms，量到嘅係延遲唔係卡速。
        }
        if (fp != NULL) fclose(fp);
        s_sd_create_kbs = (esp_timer_get_time() > c0)
                              ? (double)init / 1024.0 / ((esp_timer_get_time() - c0) / 1e6)
                              : 0.0;
    }

    fp = fopen(path, "r+b");
    uint32_t wr = 0;
    const int64_t t0 = esp_timer_get_time();
    while (fp != NULL && wr < total) {
        const size_t n = (total - wr < SD_BENCH_BUF_BYTES) ? (total - wr) : SD_BENCH_BUF_BYTES;
        if (fwrite(buf, 1, n, fp) != n) break;
        wr += (uint32_t)n;
        // 計時迴圈內唔可以讓 CPU：1 tick = 1 ms（HZ=1000），
        // 4 KB chunk 寫 2 MB 會憑空多 512 ms，量到嘅係延遲唔係卡速。
    }
    if (fp != NULL) fclose(fp);
    const int64_t t1 = esp_timer_get_time();
    nc_sd_io_stat_t io;
    nc_drv_sd_io_stat(&io);
    s_sd_calls = io.wr_calls;
    s_sd_sectors = io.wr_sectors;
    s_sd_rd_calls = io.rd_calls;
    s_sd_rd_sectors = io.rd_sectors;

    uint32_t rd = 0;
    fp = fopen(path, "rb");
    const int64_t t2 = esp_timer_get_time();
    while (fp != NULL) {
        const size_t n = fread(buf, 1, SD_BENCH_BUF_BYTES, fp);
        if (n == 0) break;
        rd += (uint32_t)n;
    }
    if (fp != NULL) fclose(fp);
    const int64_t t3 = esp_timer_get_time();
    // 唔刪檔：留下來給 0xF017/0xF018 的 chunk sweep 用

    s_sd_wr_kbs = (t1 > t0) ? (double)wr / 1024.0 / ((t1 - t0) / 1e6) : 0.0;
    s_sd_rd_kbs = (t3 > t2) ? (double)rd / 1024.0 / ((t3 - t2) / 1e6) : 0.0;
    s_sd_bus = nc_drv_sd_bus_width();
    s_sd_freq_khz = nc_drv_sd_freq_khz();

    // cluster = BPB 的 512 × sectors_per_cluster（讀 MBR→VBR）
    s_sd_clus_b = 0;
    static uint8_t sec[512] __attribute__((aligned(512)));
    if (nc_drv_sd_read_sectors(sec, 0, 1) == ESP_OK) {
        const uint32_t pl = (uint32_t)sec[446 + 8] | ((uint32_t)sec[446 + 9] << 8) |
                            ((uint32_t)sec[446 + 10] << 16) | ((uint32_t)sec[446 + 11] << 24);
        if (pl != 0 && nc_drv_sd_read_sectors(sec, pl, 1) == ESP_OK) {
            s_sd_clus_b = ((uint32_t)sec[11] | ((uint32_t)sec[12] << 8)) * (uint32_t)sec[13];
        }
    }
    s_sd_state = 2;
    vTaskDelete(NULL);
}

static void on_sd_bench(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (!nc_drv_sd_ready()) {
        reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"sd not mounted\"}");
        return;
    }
    if (s_sd_state == 1) {
        reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"running\"}");
        return;
    }
    s_sd_fresh = (f->len >= 1 && f->data[0] == 1);
    const bool want_psram = (f->len >= 2 && f->data[1] == 1);
    // payload[2] = bench task pin 去邊個 core（預設 0，同 production／基準一致）；
    // =1 用來做「唔受 core0 任務（decode0／trigger_task）影響」對照。
    const int bench_core = (f->len >= 3 && f->data[2] == 1) ? 1 : 0;
    const esp_err_t berr = sd_bench_buf_get(want_psram);
    if (berr != ESP_OK) {
        s_sd_state = 3;
        reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"buf\"}");
        return;
    }
    s_sd_state = 1;
    if (xTaskCreatePinnedToCore(sd_bench_task, "sdbench", 8192, NULL, 2, NULL,
                                bench_core) != pdPASS) {
        s_sd_state = 3;
        reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"task\"}");
        return;
    }
    reply_json(ctx, NC4_CMD_DEV_RSP, "{\"started\":1}");
}

static void on_sd_bench_result(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    char js[256];
    snprintf(js, sizeof(js),
             "{\"state\":%d,\"wr_kbs\":%.0f,\"rd_kbs\":%.0f,\"clus_b\":%u,"
             "\"bus\":%u,\"freq_khz\":%d,\"create_kbs\":%.0f,"
             "\"calls\":%u,\"sectors\":%u,\"rd_calls\":%u,\"rd_sectors\":%u,"
             "\"open_errno\":%d,\"f_open_fr\":%d,"
             "\"raw_rd\":%d,\"raw_wr\":%d}",
             s_sd_state, s_sd_wr_kbs, s_sd_rd_kbs, (unsigned)s_sd_clus_b,
             s_sd_bus, s_sd_freq_khz, s_sd_create_kbs,
             (unsigned)s_sd_calls, (unsigned)s_sd_sectors,
             (unsigned)s_sd_rd_calls, (unsigned)s_sd_rd_sectors, s_sd_open_errno, s_sd_fr2,
             s_sd_raw_rd, s_sd_raw_wr);
    reply_json(ctx, NC4_CMD_DEV_RSP, js);
}

// 0xF016 SD_FORMAT：重新格式化 SD（FAT32，預設 cluster），之後要重開機。
// 用嚟拿乾淨的檔案系統做寫入基準（反覆 create/delete 之後 FAT 會碎片化）。
// SD 格式化一定要喺**獨立 task**做：30 GB 卡嘅 f_mkfs 會做 CTRL_TRIM／erase，
// 可能幾十秒（卡慢時幾分鐘）。以前喺 decode handler 同步做 → decode 卡死、
// 可能撞 TWDT。呢度：handler 立即回 {"started":1}，task 做完 f_mkfs 就 reboot；
// 主機見到 port 重開再 query FS 就知結果。
static volatile int      s_fmt_state;      // 0 idle / 1 running / 2 done / 3 error
static volatile int      s_fmt_fr = -1;
static volatile int      s_fmt_drv = -1;
static volatile uint32_t s_fmt_clus_kb;
static volatile bool     s_fmt_align;
static volatile uint32_t s_fmt_align_sec = 8;   // data area 對齊（sector；8=4KB）

// 對齊格式化：f_mkfs 對 ipart=0 會用 N_SEC_TRACK=63 建 MBR（舊 CHS 對齊），
// 但 2026-11-07 基準卡係 Windows/SD Formatter 風格（分割區起 LBA 8192）。
// 呢度自己寫 MBR（分割區 8192、type 0x0C、size=全卡-8192），再暫時把
// VolToPart[drive].pt 指去 partition 1，令 f_mkfs 只格式化現成分割區（唔重新分割）。
static bool sd_mkfs_aligned(int drive, uint32_t cluster_kb, uint32_t align_sec, FRESULT *out_fr)
{
    const uint32_t total = nc_drv_sd_sector_count();
    if (total <= 8192 + 1024) {
        return false;
    }
    static uint8_t mbr[512];
    memset(mbr, 0, sizeof(mbr));
    uint8_t *pte = mbr + 446;
    pte[0] = 0x00;                  // 非活動
    pte[1] = 0xFE; pte[2] = 0xFF; pte[3] = 0xFF;    // CHS start（FatFs 唔睇）
    pte[4] = 0x0C;                  // FAT32 LBA
    pte[5] = 0xFE; pte[6] = 0xFF; pte[7] = 0xFF;    // CHS end
    const uint32_t start = 8192;
    const uint32_t size = total - start;
    pte[8] = (uint8_t)(start); pte[9] = (uint8_t)(start >> 8);
    pte[10] = (uint8_t)(start >> 16); pte[11] = (uint8_t)(start >> 24);
    pte[12] = (uint8_t)(size); pte[13] = (uint8_t)(size >> 8);
    pte[14] = (uint8_t)(size >> 16); pte[15] = (uint8_t)(size >> 24);
    mbr[510] = 0x55; mbr[511] = 0xAA;
    if (nc_drv_sd_write_sectors(mbr, 0, 1) != ESP_OK) {
        return false;
    }
    static BYTE work[4096];
    char drv[3] = { (char)('0' + drive), ':', 0 };
    const uint8_t pt_saved = VolToPart[drive].pt;
    VolToPart[drive].pt = 1;        // 格式化現存 partition 1（唔重新分割）
    FRESULT fr;
    if (cluster_kb > 0) {
        // .align = 8 sectors（4 KB）：data area 對齊卡頁 → 64 KB cluster 寫入
        // 唔會跨頁界（實測冇對齊時 FAT 寫比 raw 慢 ~13%，對齊後應拉近）。
        MKFS_PARM opt = { .fmt = FM_FAT32, .n_fat = 0, .align = align_sec,
                          .n_root = 0, .au_size = cluster_kb * 1024u };
        fr = f_mkfs(drv, &opt, work, sizeof(work));
    } else {
        fr = f_mkfs(drv, NULL, work, sizeof(work));
    }
    VolToPart[drive].pt = pt_saved;
    if (out_fr != NULL) *out_fr = fr;
    return true;
}

static void sd_format_task(void *arg)
{
    (void)arg;
    FRESULT fr = FR_INT_ERR;
    bool done = false;
    if (s_fmt_align) {
        // 對齊格式化：自寫 MBR（partition 起 LBA 8192），f_mkfs 只格式化 partition 1。
        done = sd_mkfs_aligned(s_fmt_drv, s_fmt_clus_kb, s_fmt_align_sec, &fr);
        ESP_LOGW(TAG, "SD 對齊格式化%s：drv=%d clus_kb=%u fr=%d",
                 done ? "完成" : "失敗（MBR 寫入）", (int)s_fmt_drv,
                 (unsigned)s_fmt_clus_kb, (int)fr);
    } else {
        static BYTE work[4096];
        char drv[3] = { (char)('0' + s_fmt_drv), ':', 0 };
        if (s_fmt_clus_kb > 0) {
            MKFS_PARM opt = {
                .fmt = FM_FAT32,
                .n_fat = 0,
                .align = s_fmt_align_sec,   // data-area 對齊（預設 8 = 4 KB）
                .n_root = 0,
                .au_size = s_fmt_clus_kb * 1024u,
            };
            fr = f_mkfs(drv, &opt, work, sizeof(work));
        } else {
            fr = f_mkfs(drv, NULL, work, sizeof(work));
        }
        done = true;
        ESP_LOGW(TAG, "SD format 完成：drv=%d clus_kb=%u fr=%d",
                 (int)s_fmt_drv, (unsigned)s_fmt_clus_kb, (int)fr);
    }
    s_fmt_fr = (int)fr;
    s_fmt_state = (done && fr == FR_OK) ? 2 : 3;
    vTaskDelay(pdMS_TO_TICKS(300));      // 讓 log 上到主機先 reboot
    esp_restart();
    vTaskDelete(NULL);
}

static void on_sd_format(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    if (!nc_drv_sd_ready()) {
        reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"sd not mounted\"}");
        return;
    }
    // 唔用 esp_vfs_fat_sdcard_format("/data/sd")：VFS 前綴會匹配到 /data（flash），
    // 之前就係咁樣格式化錯咗分區。這裡直接對 FATFS 的第二個邏輯磁碟（SD）動手，
    // 而且先用容量驗身（≈30 GB 才准格式化）。
    // 逐個 FATFS 邏輯磁碟問容量，揀「≈30 GB」嗰個（SD）才格式化；
    // 唔靠 drive 編號假設，避免再一次誤傷 /data。
    // payload（可省）：
    //   []                → SD bench 標準準備：對齊 partition 8192、64 KB cluster、
    //                       4 KB data-area 對齊（同 2026-11-07 基準一致）
    //   [op, clus_kb u16] → op=1 用指定 cluster 格式化（例如 64 KB，對照 2026-11-07 基準）
    //                       op=2 只回報（free／cluster／容量），**唔格式化**
    //                       op=3 同 op=1 但強制「對齊」：partition 起 LBA 8192
    //                            （Windows／SD Formatter 風格；f_mkfs ipart=0 預設係 63）
    // 冇 payload = SD bench 標準準備：對齊 partition 8192 + 64 KB cluster + 4 KB data 對齊。
    // （2026-11-29 調查：32 KB cluster 令 FATFS 每 2 MB 寫入由 81 calls 變 139 calls，
    //   FAT 寫入慢 25%；改回 64 KB + 對齊後同 2026-11-07 基準一致。）
    const uint8_t op = (f->len >= 1) ? f->data[0] : 3;
    uint32_t cluster_kb = (f->len >= 1) ? 0 : 64;
    if (f->len >= 3) {
        cluster_kb = (uint32_t)f->data[1] | ((uint32_t)f->data[2] << 8);
        if (cluster_kb < 4) cluster_kb = 4;
        if (cluster_kb > 512) cluster_kb = 512;
    }
    uint32_t align_sec = 8;      // 預設 4 KB（8 × 512）
    if (f->len >= 5) {
        align_sec = (uint32_t)f->data[3] | ((uint32_t)f->data[4] << 8);
        if (align_sec < 1) align_sec = 1;
        if (align_sec > 8192) align_sec = 8192;
    }
    int target = -1;
    uint64_t target_mb = 0, target_free_mb = 0;
    uint32_t target_clus_b = 0;
    uint32_t target_db_lba = 0;
    char info[192];
    size_t off = 0;
    off += snprintf(info + off, sizeof(info) - off, "{");
    for (int d = 0; d < 2; d++) {
        char drv[3] = { (char)('0' + d), ':', 0 };
        FATFS *fs = NULL;
        DWORD fre_clust = 0;
        const FRESULT fr = f_getfree(drv, &fre_clust, &fs);
        uint64_t mb = 0, free_mb = 0;
        uint32_t clus_b = 0;
        if (fr == FR_OK && fs != NULL && fs->csize != 0) {
            mb = ((uint64_t)fs->n_fatent - 2) * fs->csize * 512ull / (1024ull * 1024ull);
            free_mb = (uint64_t)fre_clust * fs->csize * 512ull / (1024ull * 1024ull);
            clus_b = (uint32_t)fs->csize * 512u;
        }
        off += snprintf(info + off, sizeof(info) - off,
                        "%s\"%d\":{\"fr\":%d,\"mb\":%llu,\"free_mb\":%llu,\"clus_b\":%u}",
                        d ? "," : "", d, (int)fr, (unsigned long long)mb,
                        (unsigned long long)free_mb, (unsigned)clus_b);
        if (mb > 1000) {
            target = d;
            target_mb = mb;
            target_free_mb = free_mb;
            target_clus_b = clus_b;
            target_db_lba = (uint32_t)fs->database;
        }
    }
    off += snprintf(info + off, sizeof(info) - off, "}");
    if (target < 0 || op == 2) {
        // op=2（或冇卡）→ 只回報，唔格式化。加 target/free 方便睇清楚係邊個磁碟。
        char js[512];
        snprintf(js, sizeof(js),
                 "{\"op\":%u,\"target\":%d,\"mb\":%llu,\"free_mb\":%llu,\"clus_b\":%u,"
                 "\"db_lba\":%u,\"db_align4k\":%u,\"reboot\":0,\"drives\":%s}",
                 (unsigned)op, target, (unsigned long long)target_mb,
                 (unsigned long long)target_free_mb, (unsigned)target_clus_b,
                 (unsigned)target_db_lba,
                 (unsigned)(((target_db_lba * 512u) & 4095u) == 0u), info);
        reply_json(ctx, NC4_CMD_DEV_RSP, js);
        return;
    }
    if (s_fmt_state == 1) {
        reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"format running\"}");
        return;
    }
    s_fmt_drv = target;
    s_fmt_clus_kb = cluster_kb;
    s_fmt_align_sec = align_sec;
    s_fmt_align = (op == 3);
    s_fmt_fr = -1;
    s_fmt_state = 1;
    if (xTaskCreatePinnedToCore(sd_format_task, "sdformat", 8192, NULL, 2, NULL, 0) != pdPASS) {
        s_fmt_state = 3;
        reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"task\"}");
        return;
    }
    char js[192];
    snprintf(js, sizeof(js),
             "{\"started\":1,\"drv\":%d,\"mb\":%llu,\"old_clus_b\":%u,\"clus_kb\":%u}",
             target, (unsigned long long)target_mb, (unsigned)target_clus_b,
             (unsigned)(cluster_kb ? cluster_kb : 0));
    reply_json(ctx, NC4_CMD_DEV_RSP, js);
}

// 0xF043 SD_CREATE_SWEEP：**建立**檔案吞吐 vs fwrite chunk（4/8/16/32/64 KB）。
// 為什麼要：0xF012 的 create 只量 64 KB chunk（貴）；要搵甜蜜點就要逐個 chunk 量。
// payload（可省）[chunk_kb u16]：只量一個；冇 payload = 5 個 chunk 全跑。
// 每次量之前 f_unlink 舊檔，2 MB 由頭建（同 0xF012 的建立語義一致）。
#define NC4_CMD_SD_CREATE_SWEEP 0xF043
static void on_sd_create_sweep(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (!nc_drv_sd_ready()) {
        reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"sd not mounted\"}");
        return;
    }
    if (s_sd_bench_buf == NULL && sd_bench_buf_get(false) != ESP_OK) {
        reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"buf\"}");
        return;
    }
    static const uint32_t all_chunks[] = { 4096, 8192, 16384, 32768, 65536 };
    uint32_t chunks[5];
    uint32_t nchunk = 0;
    if (f->len >= 2) {
        uint32_t kb = (uint32_t)f->data[0] | ((uint32_t)f->data[1] << 8);
        if (kb < 1) kb = 1;
        if (kb > 64) kb = 64;
        chunks[0] = kb * 1024u;
        nchunk = 1;
    } else {
        for (uint32_t i = 0; i < sizeof(all_chunks) / sizeof(all_chunks[0]); i++) {
            chunks[i] = all_chunks[i];
        }
        nchunk = sizeof(all_chunks) / sizeof(all_chunks[0]);
    }
    char path[96];
    snprintf(path, sizeof(path), "%s/bench_create.bin", nc_drv_sd_mount());
    const uint32_t total = 2u * 1024u * 1024u;
    char js[320];
    size_t off = 0;
    off += snprintf(js + off, sizeof(js) - off, "{\"total\":%u,\"c\":[", (unsigned)total);
    for (uint32_t ci = 0; ci < nchunk && off < sizeof(js); ci++) {
        const uint32_t chunk = chunks[ci];
        (void)remove(path);                       // 由頭建檔（VFS 路徑）
        FILE *fp = fopen(path, "wb");
        if (fp == NULL) {
            off += snprintf(js + off, sizeof(js) - off, "%s{\"chunk\":%u,\"err\":\"open\"}",
                            ci ? "," : "", (unsigned)chunk);
            break;
        }
        memset(s_sd_bench_buf, 0x5A, chunk);
        const int64_t t0 = esp_timer_get_time();
        uint32_t written = 0;
        while (written < total) {
            const uint32_t n = (chunk <= total - written) ? chunk : (total - written);
            if (fwrite(s_sd_bench_buf, 1, n, fp) != n) {
                break;
            }
            written += n;
        }
        const int64_t t1 = esp_timer_get_time();
        fclose(fp);
        const double kbs = (written > 0 && t1 > t0)
                               ? (double)written / 1024.0 / ((double)(t1 - t0) / 1e6)
                               : 0.0;
        off += snprintf(js + off, sizeof(js) - off,
                        "%s{\"chunk\":%u,\"kbs\":%.0f,\"bytes\":%u}",
                        ci ? "," : "", (unsigned)chunk, kbs, (unsigned)written);
    }
    off += snprintf(js + off, sizeof(js) - off, "]}");
    (void)remove(path);
    reply_json(ctx, NC4_CMD_DEV_RSP, js);
}

// 0xF017 SD_RD_SWEEP：同一個檔（/data/sd/bench.bin），用 4K/16K/64K 連續讀。
// 看「FAT 讀取」係唔係被 chunk 大小限制（raw 已經知道 4K=6.3、64K=16 MB/s）。
static void on_sd_read_sweep(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    if (!nc_drv_sd_ready()) {
        reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"sd not mounted\"}");
        return;
    }
    if (s_sd_bench_buf == NULL && sd_bench_buf_get(false) != ESP_OK) {
        reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"buf\"}");
        return;
    }
    static const uint32_t sizes[] = { 4096, 16384, 65536 };
    char js[256];
    size_t off = 0;
    off += snprintf(js + off, sizeof(js) - off, "{\"r\":[");
    for (int i = 0; i < 3; i++) {
        char path[64];
        snprintf(path, sizeof(path), "%s/bench.bin", nc_drv_sd_mount());
        FILE *fp = fopen(path, "rb");
        if (fp == NULL) {
            reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"no file\"}");
            return;
        }
        uint32_t total = 0;
        const int64_t t0 = esp_timer_get_time();
        while (true) {
            const size_t n = fread(s_sd_bench_buf, 1, sizes[i], fp);
            if (n == 0) {
                break;
            }
            total += (uint32_t)n;
        }
        const int64_t t1 = esp_timer_get_time();
        fclose(fp);
        off += snprintf(js + off, sizeof(js) - off, "%s{\"chunk\":%u,\"kbs\":%.0f}",
                        i ? "," : "", (unsigned)sizes[i],
                        (t1 > t0) ? (double)total / 1024.0 / ((t1 - t0) / 1e6) : 0.0);
    }
    snprintf(js + off, sizeof(js) - off, "]}");
    reply_json(ctx, NC4_CMD_DEV_RSP, js);
}

// 0xF018 SD_WR_SWEEP：同一個檔連續覆寫，4K/16K/64K 三種 chunk。
static void on_sd_write_sweep(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    if (!nc_drv_sd_ready()) {
        reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"sd not mounted\"}");
        return;
    }
    if (s_sd_bench_buf == NULL && sd_bench_buf_get(false) != ESP_OK) {
        reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"buf\"}");
        return;
    }
    static const uint32_t sizes[] = { 4096, 16384, 65536 };
    const uint32_t total = 2u * 1024u * 1024u;
    char js[256];
    size_t off = 0;
    off += snprintf(js + off, sizeof(js) - off, "{\"w\":[");
    for (int i = 0; i < 3; i++) {
        char path[64];
        snprintf(path, sizeof(path), "%s/bench.bin", nc_drv_sd_mount());
        FILE *fp = fopen(path, "r+b");
        if (fp == NULL) {
            reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"no file\"}");
            return;
        }
        uint32_t wr = 0;
        const int64_t t0 = esp_timer_get_time();
        while (wr < total) {
            const uint32_t n = (total - wr < sizes[i]) ? (total - wr) : sizes[i];
            if (fwrite(s_sd_bench_buf, 1, n, fp) != n) {
                break;
            }
            wr += n;
            // 計時迴圈內唔可以讓 CPU：1 tick = 1 ms（HZ=1000），
            // 4 KB chunk 寫 2 MB 會憑空多 512 ms，量到嘅係延遲唔係卡速。
        }
        const int64_t t1 = esp_timer_get_time();
        fclose(fp);
        off += snprintf(js + off, sizeof(js) - off, "%s{\"chunk\":%u,\"kbs\":%.0f}",
                        i ? "," : "", (unsigned)sizes[i],
                        (t1 > t0) ? (double)wr / 1024.0 / ((t1 - t0) / 1e6) : 0.0);
    }
    snprintf(js + off, sizeof(js) - off, "]}");
    reply_json(ctx, NC4_CMD_DEV_RSP, js);
}

// 0xF015 SD_RAW_WB：raw 寫／讀對照，只寫 MBR 與第一個分割區之間的「空隙」
// （通常 1 MB，屬未使用區域，唔會踩到 FAT 資料），用嚟分辨「卡慢」還是「FATFS 慢」。
static void on_sd_raw_wb(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (!nc_drv_sd_ready()) {
        reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"sd not mounted\"}");
        return;
    }
    if (s_sd_bench_buf == NULL && sd_bench_buf_get(false) != ESP_OK) {
        reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"buf\"}");
        return;
    }
    uint8_t *wbuf = s_sd_bench_buf;
    static uint8_t mbuf[512] __attribute__((aligned(512)));
    // 預設：寫 MBR 與第一個分割區之間的空隙（唔踩 FAT）。
    // payload [start_lba u32][sectors u32]（可省）→ 指定範圍做 raw 量測
    //   （只可以喺「已知冇資料」嘅區用；格式化後全卡空，工具會用 partition 內的位置）。
    uint32_t region_start = 1;
    uint32_t max_sec = 0;
    uint32_t part_lba = 0;
    uint32_t chunk_sec = 128;                 // 預設 64 KB；payload[8..9] 可指定
    bool explicit_region = (f->len >= 8);
    if (explicit_region) {
        region_start = (uint32_t)f->data[0] | ((uint32_t)f->data[1] << 8) |
                       ((uint32_t)f->data[2] << 16) | ((uint32_t)f->data[3] << 24);
        max_sec = (uint32_t)f->data[4] | ((uint32_t)f->data[5] << 8) |
                  ((uint32_t)f->data[6] << 16) | ((uint32_t)f->data[7] << 24);
        if (f->len >= 10) {
            chunk_sec = (uint32_t)f->data[8] | ((uint32_t)f->data[9] << 8);
            if (chunk_sec < 1) chunk_sec = 1;
            if (chunk_sec > 128) chunk_sec = 128;   // 最大 = 64 KB 緩衝
        }
        const uint32_t total = nc_drv_sd_sector_count();
        if (region_start < 1 || max_sec < chunk_sec + 1 || total == 0 ||
            region_start + max_sec > total) {
            reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"region\"}");
            return;
        }
    } else {
        if (nc_drv_sd_read_sectors(mbuf, 0, 1) != ESP_OK) {
            reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"mbr\"}");
            return;
        }
        part_lba = (uint32_t)mbuf[446 + 8] | ((uint32_t)mbuf[446 + 9] << 8) |
                   ((uint32_t)mbuf[446 + 10] << 16) | ((uint32_t)mbuf[446 + 11] << 24);
        if (part_lba < 129) {                     // 太窄，唔做
            char js[96];
            snprintf(js, sizeof(js), "{\"err\":\"no gap\",\"part_lba\":%u}", (unsigned)part_lba);
            reply_json(ctx, NC4_CMD_DEV_RSP, js);
            return;
        }
        max_sec = part_lba - 1;                   // LBA 1..part_lba-1
    }
    uint32_t done = 0;
    memset(wbuf, 0x5A, (size_t)chunk_sec * 512u);   // wbuf 係指標，sizeof() 只會填 4 B
    const int64_t t0 = esp_timer_get_time();
    for (uint32_t sec = region_start; sec + chunk_sec <= region_start + max_sec; sec += chunk_sec) {
        if (nc_drv_sd_write_sectors(wbuf, sec, chunk_sec) != ESP_OK) {
            break;
        }
        done += chunk_sec;
        // 計時迴圈內唔可以讓 CPU：1 tick = 1 ms（HZ=1000），
        // 4 KB chunk 寫 2 MB 會憑空多 512 ms，量到嘅係延遲唔係卡速。
    }
    const int64_t t1 = esp_timer_get_time();
    const double wr_kbs = (t1 > t0) ? (double)done * 512.0 / 1024.0 / ((t1 - t0) / 1e6) : 0.0;
    uint32_t rdone = 0;
    const int64_t t2 = esp_timer_get_time();
    for (uint32_t sec = region_start; sec + chunk_sec <= region_start + max_sec; sec += chunk_sec) {
        if (nc_drv_sd_read_sectors(wbuf, sec, chunk_sec) != ESP_OK) {
            break;
        }
        rdone += chunk_sec;
        // 計時迴圈內唔可以讓 CPU：1 tick = 1 ms（HZ=1000），
        // 4 KB chunk 寫 2 MB 會憑空多 512 ms，量到嘅係延遲唔係卡速。
    }
    const int64_t t3 = esp_timer_get_time();
    const double rd_kbs = (t3 > t2) ? (double)rdone * 512.0 / 1024.0 / ((t3 - t2) / 1e6) : 0.0;
    char js[192];
    snprintf(js, sizeof(js),
             "{\"part_lba\":%u,\"start\":%u,\"sectors\":%u,\"chunk\":%u,"
             "\"raw_wr_kbs\":%.0f,\"raw_rd_kbs\":%.0f}",
             (unsigned)part_lba, (unsigned)region_start, (unsigned)done,
             (unsigned)chunk_sec, wr_kbs, rd_kbs);
    reply_json(ctx, NC4_CMD_DEV_RSP, js);
}

// 0xF019 SD_STAGE stage_kb(u16)：源頭放 128 KB PSRAM，經 N KB 內部 staging 寫入 /sd。
// 用嚟回答「細內部 + 大 PSRAM」值唔值：對照 0xF012 mem=1（整塊 PSRAM 直接寫）。
static void on_sd_stage(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (!nc_drv_sd_ready()) {
        reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"sd not mounted\"}");
        return;
    }
    uint32_t stage_kb = 4;
    if (f->len >= 2) {
        stage_kb = (uint32_t)f->data[0] | ((uint32_t)f->data[1] << 8);
    }
    if (stage_kb < 4) {
        stage_kb = 4;
    }
    if (stage_kb > 64) {
        stage_kb = 64;
    }
    const size_t stage = stage_kb * 1024u;
    const size_t src_bytes = 128u * 1024u;
    uint8_t *src = heap_caps_aligned_alloc(64, src_bytes, MALLOC_CAP_SPIRAM);
    uint8_t *stg = heap_caps_aligned_alloc(512, stage, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    if (src == NULL || stg == NULL) {
        if (src) heap_caps_free(src);
        if (stg) heap_caps_free(stg);
        reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"mem\"}");
        return;
    }
    memset(src, 0xA5, src_bytes);

    const uint32_t total = 2u * 1024u * 1024u;
    char path[64];
    snprintf(path, sizeof(path), "%s/stage.bin", nc_drv_sd_mount());
    FILE *fp = fopen(path, "wb");
    int64_t copy_us = 0;
    uint32_t wr = 0;
    const int64_t t0 = esp_timer_get_time();
    while (fp != NULL && wr < total) {
        size_t n = total - wr;
        if (n > src_bytes) {
            n = src_bytes;
        }
        for (size_t off = 0; off < n; off += stage) {
            size_t k = n - off;
            if (k > stage) {
                k = stage;
            }
            const int64_t c0 = esp_timer_get_time();
            memcpy(stg, src + off, k);
            copy_us += esp_timer_get_time() - c0;
            if (fwrite(stg, 1, k, fp) != k) {
                wr = 0;
                n = 0;
                break;
            }
        }
        if (n == 0) {
            break;
        }
        wr += (uint32_t)n;
    }
    if (fp != NULL) {
        fclose(fp);
    }
    const int64_t t1 = esp_timer_get_time();
    heap_caps_free(src);
    heap_caps_free(stg);

    char js[160];
    snprintf(js, sizeof(js),
             "{\"stage_kb\":%u,\"wr_kbs\":%.0f,\"copy_ms\":%.1f,\"total_ms\":%.1f}",
             (unsigned)stage_kb,
             (t1 > t0) ? (double)wr / 1024.0 / ((t1 - t0) / 1e6) : 0.0,
             (double)copy_us / 1000.0, (double)(t1 - t0) / 1000.0);
    reply_json(ctx, NC4_CMD_DEV_RSP, js);
}

// 0xF014 SD_READ_BENCH：純讀（唔寫卡，安全）。
//   raw read（LBA 2048 起，避開 MBR/VBR）比較 chunk 大小 4K/64K/256K，
//   用來看「讀取係唔係被 FATFS/chunk 限制」，順便印出實際匯流排寬度同頻率。
static void on_sd_read_bench(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    if (!nc_drv_sd_ready()) {
        reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"sd not mounted\"}");
        return;
    }
    if (s_sd_bench_buf == NULL && sd_bench_buf_get(false) != ESP_OK) {
        reply_json(ctx, NC4_CMD_DEV_RSP, "{\"err\":\"buf\"}");
        return;
    }
    uint8_t *rbuf = s_sd_bench_buf;
    const uint32_t total = 8u * 1024u * 1024u;
    const uint32_t base = 2048;                 // 分割區第一個 sector（安全範圍）
    char js[256];
    size_t off = 0;
    off += snprintf(js + off, sizeof(js) - off, "{\"bus\":%u,\"freq_khz\":%d,\"r\":[",
                    nc_drv_sd_bus_width(), nc_drv_sd_freq_khz());
    const uint32_t chunks[] = { 4096, 16384, 65536 };
    for (int i = 0; i < 3; i++) {
        const uint32_t ch = chunks[i];
        const uint32_t nsec = ch / 512;
        uint32_t done = 0;
        const int64_t t0 = esp_timer_get_time();
        for (uint32_t b = 0; b + ch <= total; b += ch) {
            if (nc_drv_sd_read_sectors(rbuf, base + b / 512, nsec) != ESP_OK) {
                break;
            }
            done += ch;
            if ((done & 0x3FFFF) == 0) {
                vTaskDelay(1);
            }
        }
        const int64_t t1 = esp_timer_get_time();
        const double kbs = (t1 > t0) ? (double)done / 1024.0 / ((t1 - t0) / 1e6) : 0.0;
        off += snprintf(js + off, sizeof(js) - off, "%s{\"chunk\":%u,\"kbs\":%.0f}",
                        i ? "," : "", (unsigned)ch, kbs);
    }
    snprintf(js + off, sizeof(js) - off, "]}");
    reply_json(ctx, NC4_CMD_DEV_RSP, js);
}
#endif  // SD bench：CONFIG_SOC_SDMMC_HOST_SUPPORTED && NC_TEST_ALLOW_1

static const nc_action_t k_actions[] = {
#if defined(NC_TEST_ALLOW_1) && NC_TEST_ALLOW_1
    { 0xF00D, on_cdc_tx_bench, "test" },
    { 0xF011, on_cdc_duplex,   "test" },
#endif  // CDC bench（原本喺 main）
#if CONFIG_SOC_SDMMC_HOST_SUPPORTED
#if defined(NC_TEST_ALLOW_1) && NC_TEST_ALLOW_1
    // SD bench（0xF012–0xF019，原本喺 main；2026-11-30 搬入 lab，經 driver/drv_sd）
    { NC4_CMD_SD_BENCH,     on_sd_bench,        "test" },
    { NC4_CMD_SD_RESULT,    on_sd_bench_result, "test" },
    { NC4_CMD_SD_READ,      on_sd_read_bench,   "test" },
    { NC4_CMD_SD_RAW_WB,    on_sd_raw_wb,       "test" },
    { NC4_CMD_SD_FORMAT,    on_sd_format,       "test" },
    { NC4_CMD_SD_RD_SWEEP,  on_sd_read_sweep,   "test" },
    { NC4_CMD_SD_WR_SWEEP,  on_sd_write_sweep,  "test" },
    { NC4_CMD_SD_STAGE,     on_sd_stage,        "test" },
    { NC4_CMD_SD_CREATE_SWEEP, on_sd_create_sweep, "test" },
    { NC4_CMD_SD_ID,        on_sd_id,           "test" },
#endif  // SD bench
#endif  // CONFIG_SOC_SDMMC_HOST_SUPPORTED
#if defined(NC_TEST_ALLOW_1) && NC_TEST_ALLOW_1
    { NC4_CMD_DEV_BENCH, on_dev_bench, "test" },
#endif  // DEV_BENCH
#if defined(NC_TEST_ALLOW_1) && NC_TEST_ALLOW_1

    { NC4_CMD_HUB_BENCH, on_hub_bench, "test" },
#endif  // HUB_BENCH
#if defined(NC_TEST_ALLOW_1) && NC_TEST_ALLOW_1

    { NC4_CMD_TX_BENCH, on_tx_bench, "test" },
#endif  // TX_BENCH
#if defined(NC_TEST_ALLOW_1) && NC_TEST_ALLOW_1

    { NC4_CMD_BUS_STATS, on_bus_stats, "test" },
#endif  // BUS_STATS
#if defined(NC_TEST_ALLOW_2) && NC_TEST_ALLOW_2

    { NC4_CMD_NET_TUNE, on_net_tune, "test" },
#endif  // NET_TUNE

    { NC4_CMD_BENCH_READY, on_bench_ready, "test" },
    { NC4_CMD_BENCH_DATA, on_bench_data, "test" },
    { NC4_CMD_BENCH_RESULT, on_bench_result, "test" },
    { NC4_CMD_UART_LOOP, on_uart_loop, "test" },
    { NC4_CMD_UART_STREAM, on_uart_stream, "test" },
    { NC4_CMD_UART_INJECT, on_uart_inject, "test" },
    { NC4_CMD_LOOP_STAT, on_loop_stat, "test" },
    { NC4_CMD_LOOP_PING, on_loop_ping, "test" },
    { NC4_CMD_BIG_REPLY, on_big_reply, "test" },
    { NC4_CMD_LINK_FWD, on_link_fwd, "test" },
#if defined(NC_TEST_ALLOW_1) && NC_TEST_ALLOW_1
    { NC4_CMD_MEM_BENCH, on_mem_bench, "test" },
#endif  // MEM_BENCH
#if defined(NC_TEST_ALLOW_1) && NC_TEST_ALLOW_1

    { NC4_CMD_TILE_BENCH, on_tile_bench, "test" },
#endif  // TILE_BENCH
#if defined(NC_TEST_ALLOW_1) && NC_TEST_ALLOW_1

    { NC4_CMD_STAGE_BENCH, on_stage_bench, "test" },
#endif  // STAGE_BENCH
#if defined(NC_TEST_ALLOW_1) && NC_TEST_ALLOW_1

    { NC4_CMD_HUB_STRESS, on_hub_stress, "test" },
#endif  // HUB_STRESS
#if defined(NC_TEST_ALLOW_1) && NC_TEST_ALLOW_1

    { NC4_CMD_HUB_DUPLEX, on_hub_duplex, "test" },
#endif  // HUB_DUPLEX
#if defined(NC_TEST_ALLOW_1) && NC_TEST_ALLOW_1

    { NC4_CMD_HUB_DUPLEX_SWEEP, on_hub_sweep, "test" },
#endif  // HUB_DUPLEX_SWEEP
#if defined(NC_TEST_ALLOW_1) && NC_TEST_ALLOW_1

    { NC4_CMD_HUB_DUPLEX4, on_hub_duplex4, "test" },
#endif  // HUB_DUPLEX4
#if defined(NC_TEST_ALLOW_1) && NC_TEST_ALLOW_1

    { NC4_CMD_HUB_SINGLE, on_hub_single, "test" },
#endif  // HUB_SINGLE
#if defined(NC_TEST_ALLOW_1) && NC_TEST_ALLOW_1

    { NC4_CMD_HUB_MESH, on_hub_mesh, "test" },
#endif  // HUB_MESH

    { NC4_CMD_GPIO_CFG, on_gpio_cfg, "test" },
    { NC4_CMD_GPIO_SET, on_gpio_set, "test" },
    { NC4_CMD_GPIO_GET, on_gpio_get, "test" },
    { NC4_CMD_CPU_BURN, on_cpu_burn, "test" },
    { NC4_CMD_CPU_LOAD, on_cpu_load, "test" },
    { NC4_CMD_HW_INFO, on_hw_info, "test" },
    { NC4_CMD_PWM_SET, on_pwm_set, "test" },
    { NC4_CMD_PWM_INFO, on_pwm_info, "test" },
    { NC4_CMD_UART_INFO, on_uart_info, "test" },
    { NC4_CMD_PWM_STAY, on_pwm_stay, "test" },
    { NC4_CMD_PWM_ZERO, on_pwm_zero, "test" },
#if defined(NC_TEST_ALLOW_2) && NC_TEST_ALLOW_2
    { NC4_CMD_NETBENCH, on_netbench, "test" },
#endif  // NETBENCH
#if defined(NC_TEST_ALLOW_2) && NC_TEST_ALLOW_2

    { NC4_CMD_NETBENCH_RESULT, on_netbench, "test" },
#endif  // NETBENCH_RESULT
#if defined(NC_TEST_ALLOW_2) && NC_TEST_ALLOW_2

    { NC4_CMD_TCP_SEND, on_tcp_send, "test" },
#endif  // TCP_SEND

#if NC_HAVE_ESPNOW
#if defined(NC_TEST_ALLOW_2) && NC_TEST_ALLOW_2
    { NC4_CMD_ESPNOW_INIT, on_espnow_init, "test" },
#endif  // ESPNOW_INIT
#if defined(NC_TEST_ALLOW_2) && NC_TEST_ALLOW_2

    { NC4_CMD_ESPNOW_SEND, on_espnow_send, "test" },
#endif  // ESPNOW_SEND
#if defined(NC_TEST_ALLOW_2) && NC_TEST_ALLOW_2

    { NC4_CMD_ESPNOW_STATS, on_espnow_stats, "test" },
#endif  // ESPNOW_STATS
#if defined(NC_TEST_ALLOW_2) && NC_TEST_ALLOW_2

    { NC4_CMD_ESPNOW_INJECT, on_espnow_inject, "test" },
#if defined(NC_TEST_ALLOW_2) && NC_TEST_ALLOW_2

    { NC4_CMD_ESPNOW_PEER, on_espnow_peer, "test" },
#endif  // ESPNOW_PEER
#endif  // ESPNOW_INJECT

#endif
#if CONFIG_NETCORE_WIFI
#if defined(NC_TEST_ALLOW_2) && NC_TEST_ALLOW_2
    { NC4_CMD_WIFI_STA, on_wifi_sta, "test" },
#endif  // WIFI_STA
#if defined(NC_TEST_ALLOW_2) && NC_TEST_ALLOW_2

    { NC4_CMD_WIFI_AP, on_wifi_ap, "test" },
#endif  // WIFI_AP
#if defined(NC_TEST_ALLOW_2) && NC_TEST_ALLOW_2

    { NC4_CMD_WIFI_INFO, on_wifi_info, "test" },
#endif  // WIFI_INFO

#endif
#if defined(NC_TEST_ALLOW_2) && NC_TEST_ALLOW_2
    { NC4_CMD_WIFI_CRED, on_wifi_cred, "test" },
#endif  // WIFI_CRED

#if defined(NC_TEST_ALLOW_1) && NC_TEST_ALLOW_1
    { NC4_CMD_STRESS, on_stress, "test" },
#endif  // STRESS

    { NC4_CMD_BUF_TEST, on_buf_test, "test" },
#if defined(NC_TEST_ALLOW_1) && NC_TEST_ALLOW_1
    { NC4_CMD_BUF_BENCH, on_buf_bench, "test" },
#endif  // BUF_BENCH
#if defined(NC_TEST_ALLOW_1) && NC_TEST_ALLOW_1

    { NC4_CMD_PARSER_SELFTEST, on_parser_selftest, "test" },
#endif  // PARSER_SELFTEST

#if defined(NC_TEST_ALLOW_1) && NC_TEST_ALLOW_1
    { NC4_CMD_MUTEX_BENCH, on_mutex_bench, "test" },
#endif  // MUTEX_BENCH

#if CONFIG_NETCORE_PIXEL
#if defined(NC_TEST_ALLOW_3) && NC_TEST_ALLOW_3
    { NC4_CMD_MATRIX, on_matrix, "test" },
    { NC4_CMD_RENDER, on_render, "test" },
    { NC4_CMD_SINBENCH, on_sinbench, "test" },
    { NC4_CMD_PROGBENCH, on_progbench, "test" },
#endif
#endif
#if CONFIG_NETCORE_PIXEL
    { NC4_CMD_NCETEST, on_ncetest, "test" },
#endif
    { NC4_CMD_RX_BENCH, on_rx_bench, "test" },
    { NC4_CMD_RX_RESULT, on_rx_result, "test" },
    { NC4_CMD_RX_NOOP, on_rx_noop, "test" },
};

NC_ACTION_TABLE_DEF(nc_test_action_table, "test", k_actions);

void nc_test_action_init(const nc_test_action_hooks_t *hooks)
{
    if (hooks != NULL) {
        s_hooks = *hooks;
    }
}


// ── lab boot：main 起完 decoder 之後（經 nc4_diag）叫一次 ──
static void lab_boot(void)
{
#if CONFIG_SOC_SDMMC_HOST_SUPPORTED && defined(NC_TEST_ALLOW_1) && NC_TEST_ALLOW_1
    sd_bench_buf_reserve();     // SD bench 64 KB 內部 DMA：趁 heap 未碎片化先霸
#endif
    nc4_decoder_t *d = nc4_diag_active_decoder();
    if (d != NULL) {
        /* 2026-12-05: 暫時停用 ESP-NOW boot —— 它會在 B07 先 init WiFi (STA)，
         * 令 B10 nc_wifi_boot() 再 init 時報 ESP_ERR_INVALID_STATE。
         * S3 Wi-Fi 量測期間先由 nc_wifi_boot 擁有 WiFi init。 */
        // nc_test_action_espnow_boot(d);
    }
    nc_test_action_netauto_boot();
}

static void __attribute__((constructor, used)) lab_boot_reg(void)
{
    nc4_diag_set_boot_hook(lab_boot);
}
