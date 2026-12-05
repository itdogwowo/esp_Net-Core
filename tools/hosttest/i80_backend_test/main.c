// i80_backend_test — 驗 I80 backend（bus_i80.c）嘅同步語義：
//   · cmd → nc_i80_drv_tx_param（送完才回）
//   · write_pixels → 分 slot_bytes chunk、RAMWR 前導、逐 chunk 等 slot_done
// 用 stub nc_i80_drv 記錄交易，唔需要真 I80 硬件。
#include <stdio.h>
#include <string.h>

#include "nc_render_bus.h"
#include "nc_render_i80.h"

// ── stub 帳面（hals.c）──
typedef struct {
    int    cmd;
    size_t bytes;
    uint8_t data[32];
} tx_rec_t;
extern tx_rec_t g_tx[16];
extern int      g_ntx;
extern bool     g_drv_installed;
extern bool     g_tx_param_fail;
extern bool     g_submit_fail;
extern bool     g_slot_done;
extern bool     g_timeout_mode;
extern int64_t  g_fake_us;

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

static void reset(void)
{
    g_ntx = 0;
    memset(g_tx, 0, sizeof(g_tx));
    g_tx_param_fail = g_submit_fail = false;
    g_slot_done = true;
    g_timeout_mode = false;
    g_fake_us = 0;
}

int main(void)
{
    printf("i80_backend_test — I80 backend 同步 chunk／RAMWR\n");

    const int8_t data[8] = { 4, 5, 6, 7, 8, 9, 10, 11 };
    const nc_render_bus_ops_t *ops = NULL;
    void *ctx = NULL;
    nc_render_i80_cfg_t cfg = {
        .data = data,
        .bus_width = 8,
        .wr = 12,
        .dc = 13,
        .cs = 15,
        .pclk_hz = 20000000u,
        .slot_bytes = 4,      // 迫 chunk：10 B → 4+4+2
        .slots = 3,
    };
    reset();
    ok("install OK", nc_render_bus_i80_install(&cfg, &ops, &ctx) == ESP_OK);
    ok("driver 已 install", g_drv_installed);
    ok("ops kind=I80", ops != NULL && ops->kind == NC_RENDER_BUS_I80);
    ok("ops lanes=8、has_dc", ops->lanes(ctx) == 8 && ops->has_dc(ctx));

    // cmd：SLPOUT（無 param）
    reset();
    ok("cmd SLPOUT", ops->cmd(ctx, 0x11, NULL, 0) == ESP_OK);
    ok("走 tx_param、0 param", g_ntx == 1 && g_tx[0].cmd == 0x11 && g_tx[0].bytes == 0);

    // cmd＋param：MADCTL 0x36=0x60
    reset();
    const uint8_t mad = 0x60;
    ok("cmd MADCTL", ops->cmd(ctx, 0x36, &mad, 1) == ESP_OK);
    ok("tx_param 1 byte 0x60", g_ntx == 1 && g_tx[0].bytes == 1 &&
                              g_tx[0].data[0] == 0x60);

    // pixels：10 B → RAMWR(4) + data-only(4) + data-only(2)
    reset();
    uint8_t px[10];
    for (int i = 0; i < 10; i++) {
        px[i] = (uint8_t)(0xA0 + i);
    }
    ok("write_pixels 10 B", ops->write_pixels(ctx, 0x2C, px, sizeof(px)) == ESP_OK);
    ok("3 筆 chunk", g_ntx == 3);
    ok("第 1 筆 RAMWR 0x2C＋4 B", g_tx[0].cmd == 0x2C && g_tx[0].bytes == 4);
    ok("第 1 筆資料正確", g_tx[0].data[0] == 0xA0 && g_tx[0].data[3] == 0xA3);
    ok("第 2 筆 data-only 4 B", g_tx[1].cmd == -1 && g_tx[1].bytes == 4);
    ok("第 2 筆資料正確", g_tx[1].data[0] == 0xA4 && g_tx[1].data[3] == 0xA7);
    ok("第 3 筆 data-only 2 B（尾）", g_tx[2].cmd == -1 && g_tx[2].bytes == 2);
    ok("第 3 筆資料正確", g_tx[2].data[0] == 0xA8 && g_tx[2].data[1] == 0xA9);

    // 錯誤路徑
    reset();
    g_tx_param_fail = true;
    ok("tx_param 失敗 → ESP_FAIL", ops->cmd(ctx, 0x11, NULL, 0) == ESP_FAIL);
    reset();
    g_submit_fail = true;
    ok("submit 失敗 → ESP_FAIL", ops->write_pixels(ctx, 0x2C, px, 4) == ESP_FAIL);
    reset();
    g_timeout_mode = true;
    ok("DMA timeout → ESP_ERR_TIMEOUT",
       ops->write_pixels(ctx, 0x2C, px, 4) == ESP_ERR_TIMEOUT);
    reset();

    nc_render_bus_i80_uninstall(ctx);
    ok("uninstall", !g_drv_installed);

    // 參數驗證
    nc_render_i80_cfg_t bad = cfg;
    bad.wr = -1;
    ok("wr=-1 → INVALID_ARG",
       nc_render_bus_i80_install(&bad, &ops, &ctx) == ESP_ERR_INVALID_ARG);
    bad = cfg;
    bad.bus_width = 4;
    ok("bus_width=4 → INVALID_ARG",
       nc_render_bus_i80_install(&bad, &ops, &ctx) == ESP_ERR_INVALID_ARG);

    printf("—— %d/%d\n", checks - fails, checks);
    return fails == 0 ? 0 : 1;
}
