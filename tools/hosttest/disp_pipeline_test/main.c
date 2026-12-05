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


// ── 擴充效果庫測試（gamma／contrast／gain／posterize／invert／fill／border／overlay／checksum）──
static uint16_t be16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }

static void test_more_stages(void)
{
    printf("· 效果庫：gamma／contrast／gain／posterize／invert／fill／border／overlay／checksum\n");
    nc_disp_stage_t st;
    nc_disp_frame_t f = { .bytes = 2, .fmt = NC_DISP_FMT_RGB565_BE, .w = 1, .h = 1,
                          .x = 0, .y = 0 };

    nc_disp_stage_gamma(&st, 220, 100);
    ok("gamma 220 名", strcmp(st.name, "gamma") == 0);
    uint8_t g[2] = { 0x84, 0x10 };
    ok("gamma 220 中灰變暗", nc_disp_stage_run(&st, &f, g) && be16(g) < 0x8410 && be16(g) > 0);
    nc_disp_stage_gamma(&st, 100, 100);
    uint8_t id[2] = { 0x84, 0x10 };
    ok("gamma 100 = identity", nc_disp_stage_run(&st, &f, id) && be16(id) == 0x8410);

    nc_disp_stage_contrast(&st, 0);
    uint8_t c0[2] = { 0xFF, 0xFF };
    ok("contrast 0 → 中灰 0x8410", nc_disp_stage_run(&st, &f, c0) && be16(c0) == 0x8410);
    nc_disp_stage_contrast(&st, 200);
    uint8_t c2[2] = { 0xFF, 0xFF };
    ok("contrast 200 白仍然白", nc_disp_stage_run(&st, &f, c2) && be16(c2) == 0xFFFF);

    nc_disp_stage_gain(&st, 50, 50, 50);
    uint8_t gn[2] = { 0xFF, 0xFF };
    ok("gain 50% 白 → 0x8410", nc_disp_stage_run(&st, &f, gn) && be16(gn) == 0x8410);

    nc_disp_stage_posterize(&st, 8);
    uint8_t po[2] = { 0xFF, 0xFF };
    ok("posterize step 8 → 0xC718", nc_disp_stage_run(&st, &f, po) && be16(po) == 0xC718);

    nc_disp_stage_invert(&st);
    uint8_t inv[2] = { 0x12, 0x34 };
    ok("invert 0x1234 → 0xEDCB", nc_disp_stage_run(&st, &f, inv) && be16(inv) == 0xEDCB);
    uint8_t inv_le[2] = { 0x34, 0x12 };      // LE 0x1234
    f.fmt = NC_DISP_FMT_RGB565_LE;
    ok("invert 尊重 LE", nc_disp_stage_run(&st, &f, inv_le) &&
       be16((uint8_t[]){inv_le[1], inv_le[0]}) == 0xEDCB);
    f.fmt = NC_DISP_FMT_RGB565_BE;

    nc_disp_stage_fill(&st, 0xF800);
    uint8_t fill[6] = { 0, 0, 0, 0, 0, 0 };
    nc_disp_frame_t f2 = { .bytes = 6, .fmt = NC_DISP_FMT_RGB565_BE, .w = 3, .h = 1 };
    ok("fill 全部 0xF800", nc_disp_stage_run(&st, &f2, fill) &&
       be16(&fill[0]) == 0xF800 && be16(&fill[4]) == 0xF800);

    // border：8×8 畫面，左上 4×4 tile、1 px 邊框 → 只有 vx<1 或 vy<1 被畫
    nc_disp_stage_border(&st, 0x001F, 1, 8, 8);
    uint8_t bd[4 * 4 * 2];
    memset(bd, 0, sizeof(bd));
    nc_disp_frame_t f3 = { .bytes = sizeof(bd), .fmt = NC_DISP_FMT_RGB565_BE,
                           .x = 0, .y = 0, .w = 4, .h = 4 };
    ok("border 執行", nc_disp_stage_run(&st, &f3, bd));
    ok("border 角落畫到", be16(&bd[0]) == 0x001F);
    ok("border 內側唔畫", be16(&bd[(1 * 4 + 1) * 2]) == 0x0000);

    // overlay：4×2 frame，layer 2×2 at (1,0)，alpha 255
    static const uint8_t layer[2 * 2 * 2] = { 0xF8, 0x00, 0xF8, 0x00,
                                              0xF8, 0x00, 0xF8, 0x00 };
    nc_disp_stage_overlay(&st, layer, 2, 2, 1, 0, NC_DISP_FMT_RGB565_BE, 255);
    uint8_t ov[4 * 2 * 2];
    memset(ov, 0, sizeof(ov));
    nc_disp_frame_t f4 = { .bytes = sizeof(ov), .fmt = NC_DISP_FMT_RGB565_BE,
                           .x = 0, .y = 0, .w = 4, .h = 2 };
    ok("overlay 執行", nc_disp_stage_run(&st, &f4, ov));
    ok("overlay 覆蓋 (1,0)", be16(&ov[(0 * 4 + 1) * 2]) == 0xF800);
    ok("overlay clip 唔影響 (0,0)", be16(&ov[0]) == 0x0000);
    nc_disp_stage_overlay(&st, layer, 2, 2, 1, 0, NC_DISP_FMT_RGB565_BE, 128);
    uint8_t ov2[4 * 2 * 2];
    memset(ov2, 0, sizeof(ov2));
    ok("overlay alpha 128", nc_disp_stage_run(&st, &f4, ov2) &&
       be16(&ov2[(0 * 4 + 1) * 2]) == 0x7800);

    // 唔重疊／關閉 = no-op；tile 有 offset 時只掃交集
    uint8_t ov3[4 * 2 * 2];
    memset(ov3, 0x11, sizeof(ov3));
    nc_disp_stage_overlay(&st, layer, 2, 2, 10, 10, NC_DISP_FMT_RGB565_BE, 255);
    uint8_t ov3_before[sizeof(ov3)];
    memcpy(ov3_before, ov3, sizeof(ov3));
    ok("overlay 完全唔重疊 = no-op（回 true）",
       nc_disp_stage_run(&st, &f4, ov3) && memcmp(ov3, ov3_before, sizeof(ov3)) == 0);
    nc_disp_stage_overlay(&st, NULL, 0, 0, 0, 0, NC_DISP_FMT_RGB565_BE, 0);
    ok("overlay 關閉（src=NULL） = no-op",
       nc_disp_stage_run(&st, &f4, ov3) && memcmp(ov3, ov3_before, sizeof(ov3)) == 0);
    // frame 喺 (8,8)，overlay 2×2 喺 (9,9)：只有 tile 內 (1,1) 一點
    nc_disp_stage_overlay(&st, layer, 2, 2, 9, 9, NC_DISP_FMT_RGB565_BE, 255);
    uint8_t ov4[4 * 2 * 2];
    memset(ov4, 0, sizeof(ov4));
    nc_disp_frame_t f4off = { .bytes = sizeof(ov4), .fmt = NC_DISP_FMT_RGB565_BE,
                              .x = 8, .y = 8, .w = 4, .h = 2 };
    ok("overlay tile offset 交集計啱",
       nc_disp_stage_run(&st, &f4off, ov4) &&
       be16(&ov4[((1 * 4) + 1) * 2]) == 0xF800 &&
       be16(&ov4[0]) == 0x0000);

    nc_disp_stage_checksum(&st);
    uint8_t ck[4] = { 1, 2, 3, 4 };
    nc_disp_frame_t f5 = { .bytes = 4 };
    ok("checksum sum=10", nc_disp_stage_run(&st, &f5, ck) &&
       nc_disp_stage_checksum_value(&st) == 10);
    ok("checksum frames=1", st.p.checksum.frames == 1);
    ok("checksum name", strcmp(nc_disp_stage_name(&st), "checksum") == 0);

    // 鏈：fmt(LE→BE) → invert，順序要一致
    nc_disp_stage_t a, b;
    nc_disp_stage_fmt(&a, NC_DISP_FMT_RGB565_BE);
    nc_disp_stage_invert(&b);
    nc_disp_frame_t f6 = { .bytes = 2, .fmt = NC_DISP_FMT_RGB565_LE };
    uint8_t chain[2] = { 0x34, 0x12 };       // LE 0x1234
    ok("chain fmt→invert", nc_disp_stage_run(&a, &f6, chain) &&
       nc_disp_stage_run(&b, &f6, chain) && f6.fmt == NC_DISP_FMT_RGB565_BE &&
       be16(chain) == 0xEDCB);
}

int main(void)
{
    printf("disp_pipeline_test — 顯示 tile 環＋stage 效果庫\n");
    test_ring();
    test_stages();
    test_more_stages();
    printf("—— %d/%d\n", checks - fails, checks);
    return fails == 0 ? 0 : 1;
}
