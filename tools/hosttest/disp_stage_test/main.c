// disp_stage_test — 顯示 stage 鏈 host 測試（nc_disp_stage.c 純 C）。
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "nc_disp_stage.h"

static int g_fail;

static void ok(const char *name, int cond)
{
    if (cond) {
        printf("  ok   %s\n", name);
    } else {
        printf("  FAIL %s\n", name);
        g_fail++;
    }
}

static uint16_t rd(const uint8_t *p, uint8_t fmt)
{
    return (fmt == NC_DISP_FMT_RGB565_BE)
               ? (uint16_t)((p[0] << 8) | p[1])
               : (uint16_t)(p[0] | (p[1] << 8));
}
static void wr(uint8_t *p, uint16_t v, uint8_t fmt)
{
    if (fmt == NC_DISP_FMT_RGB565_BE) { p[0] = v >> 8; p[1] = v & 0xFF; }
    else { p[0] = v & 0xFF; p[1] = v >> 8; }
}

int main(void)
{
    // frame 描述：2×2、RGB565 LE
    uint8_t buf[8];
    for (int i = 0; i < 4; i++) wr(buf + i * 2, (uint16_t)(0x1000 + i), NC_DISP_FMT_RGB565_LE);
    nc_disp_frame_t f = {
        .x = 0, .y = 0, .w = 2, .h = 2, .stride = 4,
        .fmt = NC_DISP_FMT_RGB565_LE, .bytes = sizeof(buf),
    };

    // 1) fmt LE → BE：byte 次序反轉、fmt 更新
    nc_disp_stage_t st;
    nc_disp_stage_fmt(&st, NC_DISP_FMT_RGB565_BE);
    ok("fmt run", nc_disp_stage_run(&st, &f, buf));
    ok("fmt 目標 BE", f.fmt == NC_DISP_FMT_RGB565_BE);
    ok("fmt 像素值保留", rd(buf, f.fmt) == 0x1000 && rd(buf + 6, f.fmt) == 0x1003);
    ok("fmt 名", strcmp(nc_disp_stage_name(&st), "fmt") == 0);

    // 2) brightness 100 = identity
    uint8_t ref[8];
    memcpy(ref, buf, sizeof(buf));
    nc_disp_frame_t f2 = f;
    nc_disp_stage_brightness(&st, 100);
    ok("brightness100 run", nc_disp_stage_run(&st, &f2, buf));
    ok("brightness100 identity", memcmp(ref, buf, sizeof(buf)) == 0);

    // 3) brightness 50：每通道大約減半（容許 ±1 LUT 捨入）
    uint8_t b50[8];
    for (int i = 0; i < 4; i++) wr(b50 + i * 2, 0xFFFF, NC_DISP_FMT_RGB565_LE);
    nc_disp_frame_t f3 = {
        .x = 0, .y = 0, .w = 2, .h = 2, .stride = 4,
        .fmt = NC_DISP_FMT_RGB565_LE, .bytes = sizeof(b50),
    };
    nc_disp_stage_brightness(&st, 50);
    ok("brightness50 run", nc_disp_stage_run(&st, &f3, b50));
    const uint16_t v = rd(b50, f3.fmt);
    const int r = (v >> 11) & 0x1F, g = (v >> 5) & 0x3F, bl = v & 0x1F;
    ok("brightness50 R≈16", r >= 15 && r <= 16);
    ok("brightness50 G≈32", g >= 31 && g <= 32);
    ok("brightness50 B≈16", bl >= 15 && bl <= 16);

    // 4) overlay：alpha 0 = no-op；alpha 255 = 完全覆蓋
    uint8_t dst[8];
    memset(dst, 0, sizeof(dst));
    nc_disp_frame_t f4 = {
        .x = 0, .y = 0, .w = 2, .h = 2, .stride = 4,
        .fmt = NC_DISP_FMT_RGB565_LE, .bytes = sizeof(dst),
    };
    uint8_t src[2];
    wr(src, 0x1234, NC_DISP_FMT_RGB565_LE);
    nc_disp_stage_overlay(&st, src, 1, 1, 0, 0, NC_DISP_FMT_RGB565_LE, 0);
    ok("overlay alpha0 run", nc_disp_stage_run(&st, &f4, dst));
    ok("overlay alpha0 no-op", rd(dst, f4.fmt) == 0);
    nc_disp_stage_overlay(&st, src, 1, 1, 0, 0, NC_DISP_FMT_RGB565_LE, 255);
    ok("overlay alpha255 run", nc_disp_stage_run(&st, &f4, dst));
    ok("overlay alpha255 覆蓋", rd(dst, f4.fmt) == 0x1234);
    ok("overlay 其他像素不變", rd(dst + 2, f4.fmt) == 0);

    // 5) checksum
    uint8_t cbuf[4] = { 1, 2, 3, 4 };
    nc_disp_frame_t f5 = {
        .x = 0, .y = 0, .w = 2, .h = 1, .stride = 4,
        .fmt = NC_DISP_FMT_RGB565_LE, .bytes = 4,
    };
    nc_disp_stage_checksum(&st);
    ok("checksum run", nc_disp_stage_run(&st, &f5, cbuf));
    ok("checksum = 10", nc_disp_stage_checksum_value(&st) == 10u);

    if (g_fail != 0) {
        printf("disp_stage_test: %d 項失敗\n", g_fail);
        return 1;
    }
    printf("disp_stage_test OK\n");
    return 0;
}
