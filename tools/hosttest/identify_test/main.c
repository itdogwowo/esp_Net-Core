// 節點發現（搜尋掃描）＋延後發射 host 測試。
//
// 驗的是「協議邏輯」不是 hardware：payload 編解碼、抖動延遲、deferred ring。
// 用家定案（2026-12-01）：FF 絕大多數情況唔回應；只有 0x100D 會令節點回，
// 而回覆係抖動後單播 reply_cid + k 次重試。
#include <stdio.h>
#include <string.h>

#include "nc4_defer.h"
#include "nc4_discovery.h"

static int s_case;
static int s_fail;

static void check_impl(int cond, const char *what)
{
    s_case++;
    printf("  %s  %s\n", cond ? "PASS" : "FAIL", what);
    if (!cond) {
        s_fail++;
    }
}

#define CHECK(cond) check_impl((cond), #cond)

// 固定序列的 random stub（測試可預期）
static uint32_t s_rand_vals[32];
static size_t s_rand_n;
static uint32_t rand_stub(void)
{
    if (s_rand_n == 0) {
        return 0;
    }
    const uint32_t v = s_rand_vals[0];
    memmove(&s_rand_vals[0], &s_rand_vals[1], (s_rand_n - 1) * sizeof(s_rand_vals[0]));
    s_rand_n--;
    return v;
}

static void set_rand(const uint32_t *vals, size_t n)
{
    memcpy(s_rand_vals, vals, n * sizeof(uint32_t));
    s_rand_n = n;
}

// ── deferred send capture ───────────────────────────────────────
static int s_sent;
static uint8_t s_last_frame[NC4_DEFER_FRAME_MAX];
static size_t s_last_len;
static int s_last_arg;

static esp_err_t capture_send(void *arg, const uint8_t *frame, size_t len)
{
    s_sent++;
    s_last_arg = (int)(intptr_t)arg;
    s_last_len = (len <= sizeof(s_last_frame)) ? len : sizeof(s_last_frame);
    memcpy(s_last_frame, frame, s_last_len);
    return ESP_OK;
}

static esp_err_t other_send(void *arg, const uint8_t *frame, size_t len)
{
    (void)arg;
    (void)frame;
    (void)len;
    return ESP_OK;
}

int main(void)
{
    // ── 1. 0x100D IDENTIFY_REQ 編解碼 ──────────────────────────
    printf("[1] 0x100D payload\n");
    {
        nc4_disc_req_t req = {.reply_cid = 0x0100, .timeout_ms = 500, .force = 1};
        uint8_t buf[NC4_DISC_REQ_LEN];
        const size_t n = nc4_disc_encode_req(buf, sizeof(buf), &req);
        CHECK(n == NC4_DISC_REQ_LEN);
        CHECK(buf[0] == NC4_DISC_VER);
        nc4_disc_req_t got;
        CHECK(nc4_disc_parse_req(buf, n, &got));
        CHECK(got.reply_cid == 0x0100);
        CHECK(got.timeout_ms == 500);
        CHECK(got.force == 1);
        buf[0] = 0x7F;                       // 未知版本
        CHECK(!nc4_disc_parse_req(buf, n, &got));
        CHECK(!nc4_disc_parse_req(buf, n - 1, &got));   // 短 payload
    }

    // ── 2. 0x100E IDENTIFY_RSP ─────────────────────────────────
    printf("[2] 0x100E payload\n");
    {
        nc4_disc_node_t n = {.cid = 0x0011,
                             .role = NC4_DISC_ROLE_SLAVE,
                             .mac = {0x24, 0xEC, 0x4A, 0x2C, 0x2C, 0x30},
                             .fw_hash = 0x11223344,
                             .app_hash = 0x55667788,
                             .up_s = 1234,
                             .caps = 0x3};
        uint8_t buf[NC4_DISC_RSP_LEN];
        const size_t len = nc4_disc_encode_rsp(buf, sizeof(buf), &n);
        CHECK(len == NC4_DISC_RSP_LEN);
        nc4_disc_node_t got;
        CHECK(nc4_disc_parse_rsp(buf, len, &got));
        CHECK(got.cid == 0x0011 && got.role == NC4_DISC_ROLE_SLAVE);
        CHECK(memcmp(got.mac, n.mac, 6) == 0);
        CHECK(got.fw_hash == 0x11223344 && got.app_hash == 0x55667788);
        CHECK(got.up_s == 1234 && got.caps == 0x3);
        CHECK(!nc4_disc_parse_rsp(buf, len - 1, &got));  // 短
        // announce 係 rsp 的前 18 B：同一份欄位
        uint8_t abuf[NC4_DISC_ANN_LEN];
        CHECK(nc4_disc_encode_announce(abuf, sizeof(abuf), &n) == NC4_DISC_ANN_LEN);
        nc4_disc_node_t agot;
        CHECK(nc4_disc_parse_announce(abuf, sizeof(abuf), &agot));
        CHECK(agot.cid == 0x0011 && agot.app_hash == 0x55667788);
    }

    // ── 3. 抖動延遲 ────────────────────────────────────────────
    printf("[3] 抖動延遲\n");
    {
        const uint32_t vals[] = {0, 500, 123, 456};
        set_rand(vals, 4);
        uint16_t out[8];
        const size_t k = nc4_disc_random_delays(500, 4, rand_stub, out);
        CHECK(k == 4);
        CHECK(out[0] == 0 && out[1] == 500 && out[2] == 123 && out[3] == 456);
        for (size_t i = 0; i < k; i++) {
            CHECK(out[i] <= 500);
        }
        // timeout_ms = 0 → 全部 0（舊客戶端：立即回）
        uint16_t zero[4];
        CHECK(nc4_disc_random_delays(0, 4, rand_stub, zero) == 4);
        for (size_t i = 0; i < 4; i++) {
            CHECK(zero[i] == 0);
        }
        // k 上限 8
        CHECK(nc4_disc_random_delays(100, 32, rand_stub, out) <= 8);
        // 參數保護
        CHECK(nc4_disc_random_delays(100, 2, NULL, out) == 0);
        CHECK(nc4_disc_random_delays(100, 0, rand_stub, out) == 0);
    }

    // ── 4. deferred ring：到期才送、內容原樣 ────────────────────
    printf("[4] deferred ring\n");
    {
        nc4_defer_test_reset();
        nc4_defer_test_set(1000, rand_stub, 0);
        s_sent = 0;
        static const uint8_t f1[] = {1, 2, 3, 4};
        static const uint8_t f2[] = {9, 8};
        CHECK(nc4_defer_enqueue(capture_send, (void *)(intptr_t)7, f1, sizeof(f1), 100) == ESP_OK);
        CHECK(nc4_defer_enqueue(other_send, NULL, f2, sizeof(f2), 200) == ESP_OK);
        CHECK(nc4_defer_pending() == 2);
        CHECK(nc4_defer_next_ms(0) == 100);

        CHECK(nc4_defer_poll(0) == 0);        // 未到期
        nc4_defer_test_advance(99);
        CHECK(nc4_defer_next_ms(0) == 1);
        CHECK(nc4_defer_poll(0) == 0);
        nc4_defer_test_advance(1);            // now = 1100，第一筆到期
        CHECK(nc4_defer_poll(0) == 1);
        CHECK(s_sent == 1 && s_last_len == sizeof(f1));
        CHECK(s_last_frame[0] == 1 && s_last_frame[3] == 4);
        CHECK(s_last_arg == 7);               // 用排程當下的 send 出口
        CHECK(nc4_defer_pending() == 1);

        nc4_defer_test_advance(100);          // now = 1200
        CHECK(nc4_defer_poll(0) == 1);
        CHECK(nc4_defer_pending() == 0);
        CHECK(nc4_defer_next_ms(0) == 0);
    }

    // ── 5. core 過濾：只由同一個核送出 ─────────────────────────
    printf("[5] core 過濾\n");
    {
        nc4_defer_test_reset();
        nc4_defer_test_set(0, rand_stub, 0);
        static const uint8_t f[] = {0xAA};
        CHECK(nc4_defer_enqueue(capture_send, NULL, f, sizeof(f), 10) == ESP_OK);
        s_sent = 0;
        CHECK(nc4_defer_poll(1) == 0);        // 另一個核唔會搶
        nc4_defer_test_advance(10);
        CHECK(nc4_defer_poll(1) == 0);
        CHECK(nc4_defer_poll(0) == 1);
        CHECK(s_sent == 1);
    }

    // ── 6. depth 上限＋delay 0 ─────────────────────────────────
    printf("[6] depth / 立即到期\n");
    {
        nc4_defer_test_reset();
        nc4_defer_test_set(0, rand_stub, 0);
        static const uint8_t f[] = {1};
        int ok = 0;
        for (int i = 0; i < NC4_DEFER_DEPTH; i++) {
            if (nc4_defer_enqueue(other_send, NULL, f, sizeof(f), 0) == ESP_OK) {
                ok++;
            }
        }
        CHECK(ok == NC4_DEFER_DEPTH);
        CHECK(nc4_defer_enqueue(other_send, NULL, f, sizeof(f), 0) == ESP_ERR_NO_MEM);
        CHECK(nc4_defer_dropped() == 1);
        CHECK(nc4_defer_poll(0) == NC4_DEFER_POLL_MAX);  // 每次最多 4 筆
        CHECK(nc4_defer_poll(0) == NC4_DEFER_DEPTH - NC4_DEFER_POLL_MAX);
        // 參數保護
        CHECK(nc4_defer_enqueue(NULL, NULL, f, sizeof(f), 0) == ESP_ERR_INVALID_ARG);
        CHECK(nc4_defer_enqueue(other_send, NULL, NULL, 1, 0) == ESP_ERR_INVALID_ARG);
    }

    printf("\n%d 項檢查，%d 失敗\n", s_case, s_fail);
    if (s_fail != 0) {
        return 1;
    }
    printf("全部通過\n");
    return 0;
}
