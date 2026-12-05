// disp_pipeline_test — 顯示緩衝層的 host 測試（純 C：tile 環＋stage）。
// 驗 LED 式語義：SPSC、嚴格 FIFO、環滿唔覆蓋、payload 正確、stage in-place 正確。
#include <stdio.h>
#include <string.h>

#include "nc_disp_q.h"
#include "nc_disp_stage.h"

static int checks, fails;
static void ok(const char *name, int cond)
{
    checks++;
    if (cond) {
        printf("  PASS %s\n", name);
    } else {
        printf("  FAIL %s\n", name);
        fails++;
    }
}

// ── 環 ──
#define TEST_PAYLOAD 32
#define TEST_SLOT_BYTES 128          // 64 header + 32 payload，對齊 64
static uint8_t g_region[3 * TEST_SLOT_BYTES];
static nc_disp_q_t g_q;

static void test_ring(void)
{
    printf("· tile 環：SPSC／FIFO／背壓\n");
    nc_disp_q_cfg_t cfg = {
        .region = g_region, .region_bytes = sizeof(g_region),
        .payload_bytes = 32, .slots = 3,
    };
    memset(g_q.state, 0, sizeof(g_q.state));
    g_q.drops = g_q.puts = g_q.overruns = 0;
    ok("init", nc_disp_q_init(&g_q, &cfg));
    ok("slot_bytes = header 64 + payload 32 對齊 64", g_q.slot_bytes == 128);
    ok("slots=3、payload=32", nc_disp_q_slots(&g_q) == 3 && nc_disp_q_payload_bytes(&g_q) == 32);

    // 生產者重入：begin 未 commit 再 begin → 第二個要失敗
    nc_disp_frame_t *f = nc_disp_q_begin(&g_q);
    ok("begin #1", f != NULL);
    ok("重入 begin 被拒", nc_disp_q_begin(&g_q) == NULL);
    ok("重入計 drops", g_q.drops == 1);
    nc_disp_q_abort(&g_q);

    // 填 3 格
    for (int i = 0; i < 3; i++) {
        f = nc_disp_q_begin(&g_q);
        ok("begin 有格", f != NULL);
        if (f == NULL) {
            return;
        }
        f->x = (uint16_t)(i * 10);
        f->y = 5;
        f->w = 4;
        f->h = 2;
        f->stride = 8;
        f->fmt = NC_DISP_FMT_RGB565_LE;
        f->bytes = 16;
        uint8_t *p = nc_disp_q_payload(&g_q, f);
        memset(p, 0x10 + i, 16);
        nc_disp_q_commit(&g_q);
    }
    nc_disp_q_stat_t st;
    nc_disp_q_stats(&g_q, &st);
    ok("puts=3、fill=3", st.puts == 3 && st.fill == 3);
    ok("環滿 begin 回 NULL", nc_disp_q_begin(&g_q) == NULL);
    nc_disp_q_stats(&g_q, &st);
    ok("環滿計入 drops", g_q.drops == 2);

    // 消費者：嚴格 FIFO，seq 1,2,3
    uint32_t after = 0;
    for (int i = 0; i < 3; i++) {
        uint8_t *p = NULL;
        const nc_disp_frame_t *cf = nc_disp_q_next(&g_q, after, &p);
        ok("next 順序 seq", cf != NULL && cf->seq == (uint32_t)(i + 1));
        if (cf == NULL) {
            return;
        }
        ok("header 正確", cf->x == (uint16_t)(i * 10) && cf->y == 5 &&
                          cf->w == 4 && cf->h == 2 && cf->bytes == 16);
        ok("payload 正確", p != NULL && p[0] == (uint8_t)(0x10 + i));
        nc_disp_q_release(&g_q, cf->seq);
        after = cf->seq;
    }
    ok("還完之後可以再填",
       (f = nc_disp_q_begin(&g_q)) != NULL);
    if (f != NULL) {
        f->bytes = 4;
        nc_disp_q_payload(&g_q, f)[0] = 0xAA;
        nc_disp_q_commit(&g_q);
    }
    uint8_t *p = NULL;
    const nc_disp_frame_t *cf = nc_disp_q_next(&g_q, after, &p);
    ok("seq=4 取到", cf != NULL && cf->seq == 4 && p != NULL && p[0] == 0xAA);
    if (cf != NULL) {
        nc_disp_q_release(&g_q, cf->seq);
    }
    nc_disp_q_deinit(&g_q);
}

static void test_stages(void)
{
    printf("· stage：fmt／brightness（in-place、reuse）\n");
    nc_disp_frame_t f;
    memset(&f, 0, sizeof(f));
    f.w = 2;
    f.h = 2;
    f.bytes = 8;
    f.fmt = NC_DISP_FMT_RGB565_LE;
    uint8_t px[8] = { 0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC, 0xDE, 0xF0 };

    nc_disp_stage_t fmt;
    nc_disp_stage_fmt(&fmt, NC_DISP_FMT_RGB565_BE);
    ok("fmt stage 名字", strcmp(fmt.name, "fmt") == 0);
    ok("fmt 執行", nc_disp_stage_run(&fmt, &f, px));
    ok("fmt LE→BE", px[0] == 0x34 && px[1] == 0x12 && px[2] == 0x78 && px[3] == 0x56);
    ok("fmt 更新 frame.fmt", f.fmt == NC_DISP_FMT_RGB565_BE);
    ok("fmt 同格式再跑 = no-op", nc_disp_stage_run(&fmt, &f, px) &&
       px[0] == 0x34 && px[1] == 0x12);

    nc_disp_stage_t bright;
    nc_disp_stage_brightness(&bright, 0);
    uint8_t red[2] = { 0xF8, 0x00 };          // BE 0xF800
    nc_disp_frame_t f2 = { .bytes = 2, .fmt = NC_DISP_FMT_RGB565_BE, .w = 1, .h = 1 };
    ok("brightness 0 → 黑", nc_disp_stage_run(&bright, &f2, red) &&
       red[0] == 0 && red[1] == 0);

    nc_disp_stage_brightness(&bright, 50);
    uint8_t white[2] = { 0xFF, 0xFF };        // 0xFFFF
    ok("brightness 50 → 0x8410",
       nc_disp_stage_run(&bright, &f2, white) &&
       white[0] == 0x84 && white[1] == 0x10);

    nc_disp_stage_brightness(&bright, 100);
    uint8_t v[2] = { 0x12, 0x34 };
    ok("brightness 100 = no-op", nc_disp_stage_run(&bright, &f2, v) &&
       v[0] == 0x12 && v[1] == 0x34);

    // 鏈：fmt（LE→BE）→ brightness（BE 解讀）順序要一致
    f.fmt = NC_DISP_FMT_RGB565_LE;
    uint8_t chain[2] = { 0xFF, 0xFF };        // LE 0xFFFF
    nc_disp_stage_t fmt2;
    nc_disp_stage_fmt(&fmt2, NC_DISP_FMT_RGB565_BE);
    nc_disp_stage_brightness(&bright, 50);
    ok("chain fmt→brightness", nc_disp_stage_run(&fmt2, &f, chain) &&
       nc_disp_stage_run(&bright, &f, chain) &&
       f.fmt == NC_DISP_FMT_RGB565_BE && chain[0] == 0x84 && chain[1] == 0x10);
}

int main(void)
{
    printf("disp_pipeline_test — 顯示 tile 環＋stage\n");
    test_ring();
    test_stages();
    printf("—— %d/%d\n", checks - fails, checks);
    return fails == 0 ? 0 : 1;
}
