// renderer_test — 驗「渲染器唔綁 SPI」：用 mock bus／mock HAL 跑完整 init＋draw，
// 逐條核對 descriptor 驅動出嚟嘅 panel 命令（唔需要真機）。
#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nc_panels_gen.h"
#include "nc_renderer.h"
#include "nc_render_bus.h"

// ── HAL stub 帳面（hals.c）──
extern int g_gpio_level[64];
extern int g_gpio_sets;
extern uint32_t g_delay_ms_total;
extern uint32_t g_ledc_duty;
extern int g_ledc_timer_cfg;
extern int g_ledc_channel_cfg;

// ── mock bus：記錄所有 cmd／pixels，模擬任何總線（SPI／I80 都係呢個契約）──
#define REC_MAX 256
typedef enum { REC_CMD = 0, REC_PIXELS } rec_kind_t;
typedef struct {
    rec_kind_t kind;
    uint8_t    cmd;
    uint8_t    data[16];
    uint8_t    n;
    size_t     bytes;
    uint8_t    px[32];
} rec_t;

static rec_t s_rec[REC_MAX];
static int    s_nrec;
static uint8_t s_mock_lanes = 1;
static bool    s_mock_dc = true;

static esp_err_t mock_cmd(void *ctx, uint8_t cmd, const uint8_t *param, size_t n)
{
    (void)ctx;
    if (s_nrec >= REC_MAX || n > sizeof(s_rec[0].data)) {
        return ESP_ERR_NO_MEM;
    }
    rec_t *r = &s_rec[s_nrec++];
    memset(r, 0, sizeof(*r));
    r->kind = REC_CMD;
    r->cmd = cmd;
    r->n = (uint8_t)n;
    if (param != NULL) {
        memcpy(r->data, param, n);
    }
    return ESP_OK;
}

static esp_err_t mock_pixels(void *ctx, uint8_t ramwr_cmd, const void *buf, size_t bytes)
{
    (void)ctx;
    if (s_nrec >= REC_MAX) {
        return ESP_ERR_NO_MEM;
    }
    rec_t *r = &s_rec[s_nrec++];
    memset(r, 0, sizeof(*r));
    r->kind = REC_PIXELS;
    r->cmd = ramwr_cmd;
    r->bytes = bytes;
    const size_t take = bytes < sizeof(r->px) ? bytes : sizeof(r->px);
    memcpy(r->px, buf, take);
    return ESP_OK;
}

static uint8_t mock_lanes(void *ctx) { (void)ctx; return s_mock_lanes; }
static bool    mock_dc(void *ctx)    { (void)ctx; return s_mock_dc; }

static nc_render_bus_ops_t make_ops(nc_render_bus_kind_t kind)
{
    nc_render_bus_ops_t o;
    memset(&o, 0, sizeof(o));
    o.name = (kind == NC_RENDER_BUS_I80) ? "mock-i80" : "mock-spi";
    o.kind = kind;                // renderer 只睇 kind／lanes／dc，唔睇邊條總線
    o.ctx = NULL;
    o.cmd = mock_cmd;
    o.write_pixels = mock_pixels;
    o.lanes = mock_lanes;
    o.has_dc = mock_dc;
    return o;
}

static void reset(void)
{
    s_nrec = 0;
    g_gpio_sets = 0;
    g_delay_ms_total = 0;
    memset(g_gpio_level, 0, sizeof(g_gpio_level));
    memset(s_rec, 0, sizeof(s_rec));
}

static esp_err_t submit_frame(int x, int y, int w, int h, uint8_t fmt, const void *px)
{
    nc_renderer_frame_t f = {
        .pixels = px, .x = (uint16_t)x, .y = (uint16_t)y,
        .w = (uint16_t)w, .h = (uint16_t)h, .format = fmt,
    };
    return nc_renderer_submit(&f);
}

static const rec_t *find_cmd(uint8_t cmd)
{
    for (int i = 0; i < s_nrec; i++) {
        if (s_rec[i].kind == REC_CMD && s_rec[i].cmd == cmd) {
            return &s_rec[i];
        }
    }
    return NULL;
}

static const rec_t *find_pixels(void)
{
    for (int i = 0; i < s_nrec; i++) {
        if (s_rec[i].kind == REC_PIXELS) {
            return &s_rec[i];
        }
    }
    return NULL;
}


// ── 測試框架 ──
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

static esp_err_t install_panel(nc_render_bus_kind_t kind, const char *panel_id,
                               uint8_t lanes, bool dc, int8_t rot, int8_t color,
                               int8_t inv, int8_t variant)
{
    static nc_render_bus_ops_t ops;
    ops = make_ops(kind);
    s_mock_lanes = lanes;
    s_mock_dc = dc;
    nc_renderer_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.panel_id = panel_id;
    cfg.bus = &ops;
    cfg.pin_rst = 13;
    cfg.pin_bl = 10;
    cfg.rotation = rot;
    cfg.color_order = color;
    cfg.invert = inv;
    cfg.init_variant = variant;
    return nc_renderer_install(&cfg);
}

static esp_err_t install(uint8_t lanes, bool dc, int8_t rot, int8_t color, int8_t inv,
                         int8_t variant)
{
    return install_panel(NC_RENDER_BUS_SPI, "ST7789", lanes, dc, rot, color, inv, variant);
}

static void test_install_and_init(void)
{
    printf("· install／init（ST7789 descriptor；mock SPI 1-lane）\n");
    reset();
    ok("install OK", install(1, true, -1, -1, -1, -1) == ESP_OK);
    ok("panel id", strcmp(nc_renderer_panel_id(), "ST7789") == 0);
    ok("descriptor 來源 embed", strcmp(nc_renderer_panel_src(), "embed") == 0);
    ok("view 320×240（rotation 90）", nc_renderer_view_width() == 320 &&
                                      nc_renderer_view_height() == 240);
    ok("madctl=0x60", nc_renderer_madctl() == 0x60);
    ok("fmt=RGB565_BE", nc_renderer_color_format() == NC_RENDER_FMT_RGB565_BE);
    ok("qspi=false", !nc_renderer_qspi());

    ok("init OK", nc_renderer_init() == ESP_OK);
    ok("有 SLPIT 0x11", find_cmd(0x11) != NULL);
    const rec_t *mad = find_cmd(0x36);
    ok("MADCTL 0x36=0x60", mad != NULL && mad->n == 1 && mad->data[0] == 0x60);
    const rec_t *col = find_cmd(0x3A);
    ok("COLMOD 0x3A=0x55", col != NULL && col->n == 1 && col->data[0] == 0x55);
    ok("inversion 0x21（invert=0 → inv_off? 錯就要睇）", find_cmd(0x20) != NULL &&
                                                          find_cmd(0x21) == NULL);
    ok("DISPON 0x29", find_cmd(0x29) != NULL);
    ok("variant 0 唔展開（冇 0xB2）", find_cmd(0xB2) == NULL);
    const rec_t *caset = find_cmd(0x2A);
    ok("CASET 全屏 0..319", caset != NULL && caset->n == 4 &&
                            caset->data[0] == 0x00 && caset->data[1] == 0x00 &&
                            caset->data[2] == 0x01 && caset->data[3] == 0x3F);
    const rec_t *raset = find_cmd(0x2B);
    ok("RASET 全屏 0..239", raset != NULL && raset->n == 4 &&
                            raset->data[2] == 0x00 && raset->data[3] == 0xEF);
    ok("RST pin13 最後 high", g_gpio_level[13] == 1);
    ok("BL 已開（PWM 100% 或 GPIO active）",
       nc_renderer_pwm_backlight() ? g_ledc_duty == 1023 : g_gpio_level[10] == 1);
    ok("有 RST／BL GPIO 動作", g_gpio_sets >= 4);
    ok("delay 有做（≥270 ms）", g_delay_ms_total >= 270);

    // 背光：LEDC PWM
    ok("背光 PWM 後端可用", nc_renderer_pwm_backlight());
    ok("LEDC timer／channel 有配置", g_ledc_timer_cfg >= 1 && g_ledc_channel_cfg >= 1);
    ok("預設亮度 100%", nc_renderer_brightness() == 100);
    ok("set_brightness(40)", nc_renderer_set_brightness(40) == ESP_OK &&
                             nc_renderer_brightness() == 40 &&
                             g_ledc_duty == (40u * 1023u) / 100u);
    ok("backlight(false) → duty 0", nc_renderer_backlight(false) == ESP_OK &&
                                    g_ledc_duty == 0);
    ok("backlight(true) → 回到 40%", nc_renderer_backlight(true) == ESP_OK &&
                                     g_ledc_duty == (40u * 1023u) / 100u);
}

static void test_mode_overrides(void)
{
    printf("· 模式 override（rotation／BGR／variant）\n");
    nc_renderer_uninstall();
    reset();
    ok("install rotation=0", install(1, true, 0, 0, 0, 0) == ESP_OK);
    ok("view 240×320", nc_renderer_view_width() == 240 &&
                        nc_renderer_view_height() == 320);
    ok("madctl=0x00", nc_renderer_madctl() == 0x00);
    ok("init OK", nc_renderer_init() == ESP_OK);
    const rec_t *mad = find_cmd(0x36);
    ok("送 MADCTL 0x00", mad != NULL && mad->data[0] == 0x00);
    const rec_t *caset = find_cmd(0x2A);
    ok("CASET 0..239", caset != NULL && caset->data[2] == 0x00 &&
                          caset->data[3] == 0xEF);

    nc_renderer_uninstall();
    reset();
    ok("install BGR（rotation 90）", install(1, true, 90, 1, 0, 0) == ESP_OK);
    ok("madctl=0x68（0x60|BGR 0x08）", nc_renderer_madctl() == 0x68);

    nc_renderer_uninstall();
    reset();
    ok("install init_variant=1", install(1, true, -1, -1, -1, 1) == ESP_OK);
    ok("init OK（variant 1）", nc_renderer_init() == ESP_OK);
    const rec_t *b2 = find_cmd(0xB2);
    ok("展開 variant 1：0xB2 5 bytes", b2 != NULL && b2->n == 5 && b2->data[0] == 0x0C);
    ok("variant 1 有 0xD0", find_cmd(0xD0) != NULL);
    ok("variant 1 全部 9 條（數 B2/B7/BB/C0/C2/C3/C4/C6/D0）",
       find_cmd(0xB7) && find_cmd(0xBB) && find_cmd(0xC0) && find_cmd(0xC2) &&
       find_cmd(0xC3) && find_cmd(0xC4) && find_cmd(0xC6) && find_cmd(0xD0));

    nc_renderer_uninstall();
    reset();
    ok("install invert=1", install(1, true, -1, -1, 1, 0) == ESP_OK);
    ok("init OK（invert）", nc_renderer_init() == ESP_OK);
    ok("invert=1 → 0x21", find_cmd(0x21) != NULL && find_cmd(0x20) == NULL);
}

static void test_submit(void)
{
    printf("· submit：renderer 只認 buffer（唔再 swap／轉格式）\n");
    nc_renderer_uninstall();
    reset();
    ok("install", install(1, true, -1, -1, -1, -1) == ESP_OK);
    ok("init", nc_renderer_init() == ESP_OK);
    reset();

    // stage 已經轉好 BE；renderer 要原封不動送出。
    uint8_t px[8] = { 0x34, 0x12, 0x78, 0x56, 0xBC, 0x9A, 0xF0, 0xDE };
    ok("submit 2×2 @(2,3)",
       submit_frame(2, 3, 2, 2, NC_RENDER_FMT_RGB565_BE, px) == ESP_OK);
    const rec_t *caset = find_cmd(0x2A);
    ok("CASET 2..3", caset != NULL && caset->n == 4 &&
                     caset->data[1] == 0x02 && caset->data[3] == 0x03);
    const rec_t *raset = find_cmd(0x2B);
    ok("RASET 3..4", raset != NULL && raset->n == 4 &&
                     raset->data[1] == 0x03 && raset->data[3] == 0x04);
    const rec_t *pix = find_pixels();
    ok("RAMWR 0x2C＋8 B", pix != NULL && pix->cmd == 0x2C && pix->bytes == 8);
    ok("buffer 原封不動（唔 swap）", pix != NULL && pix->px[0] == 0x34 &&
       pix->px[1] == 0x12 && pix->px[2] == 0x78 && pix->px[3] == 0x56);
    ok("draws=1／pixels=4", nc_renderer_draws() == 1 && nc_renderer_pixels() == 4);
    ok("fail=0", nc_renderer_fail() == 0);
    ok("越界 window 會被拒",
       submit_frame(319, 239, 2, 2, NC_RENDER_FMT_RGB565_BE, px) != ESP_OK);
    ok("格式唔配（LE 對 BE panel）→ 拒絕",
       submit_frame(0, 0, 1, 1, NC_RENDER_FMT_RGB565_LE, px) == ESP_ERR_INVALID_ARG);
}

static void test_backend_match(void)
{
    printf("· descriptor ↔ backend 交叉核對\n");
    nc_renderer_uninstall();
    reset();
    ok("QSPI backend 但 descriptor 1-line+DC → 拒絕",
       install(4, false, -1, -1, -1, -1) == ESP_ERR_INVALID_ARG);
    nc_renderer_uninstall();
    reset();
    ok("lanes 4 + DC=true（唔配）→ 拒絕",
       install(4, true, -1, -1, -1, -1) == ESP_ERR_INVALID_ARG);
    nc_renderer_uninstall();
    reset();
    ok("同 descriptor 一致才收", install(1, true, -1, -1, -1, -1) == ESP_OK);
    nc_renderer_uninstall();
    reset();
    ok("SPI backend 對 I80 descriptor → 拒絕",
       install_panel(NC_RENDER_BUS_SPI, "ST7796", 8, true, 0, 0, 0, 0)
           == ESP_ERR_INVALID_ARG);
    nc_renderer_uninstall();
    reset();
    ok("I80 backend 對 SPI descriptor → 拒絕",
       install_panel(NC_RENDER_BUS_I80, "ST7789", 8, true, 0, 0, 0, 0)
           == ESP_ERR_INVALID_ARG);
    nc_renderer_uninstall();
}

static void test_i80(void)
{
    printf("· I80 descriptor（ST7796；mock I80 backend 8-bit）\n");
    nc_renderer_uninstall();
    reset();
    ok("install ST7796（kind=I80、8 lanes、DC）",
       install_panel(NC_RENDER_BUS_I80, "ST7796", 8, true, -1, -1, -1, -1) == ESP_OK);
    ok("panel id ST7796", strcmp(nc_renderer_panel_id(), "ST7796") == 0);
    ok("descriptor 來源 embed", strcmp(nc_renderer_panel_src(), "embed") == 0);
    ok("view 320×480（rotation 0）", nc_renderer_view_width() == 320 &&
                                    nc_renderer_view_height() == 480);
    ok("madctl=0x00", nc_renderer_madctl() == 0x00);
    ok("qspi=false（I80 唔係 QSPI）", !nc_renderer_qspi());
    ok("init OK", nc_renderer_init() == ESP_OK);
    ok("SWRESET 0x01", find_cmd(0x01) != NULL);
    ok("SLPOUT 0x11", find_cmd(0x11) != NULL);
    const rec_t *mad = find_cmd(0x36);
    ok("MADCTL 0x36=0x00", mad != NULL && mad->n == 1 && mad->data[0] == 0x00);
    const rec_t *col = find_cmd(0x3A);
    ok("COLMOD 0x3A=0x55", col != NULL && col->n == 1 && col->data[0] == 0x55);
    ok("有 F0 CSCON（C3）", find_cmd(0xF0) != NULL);
    ok("有 gamma E0／E1", find_cmd(0xE0) != NULL && find_cmd(0xE1) != NULL);
    ok("DISPON 0x29", find_cmd(0x29) != NULL);
    const rec_t *caset = find_cmd(0x2A);
    ok("CASET 0..319", caset != NULL && caset->n == 4 &&
                       caset->data[2] == 0x01 && caset->data[3] == 0x3F);
    const rec_t *raset = find_cmd(0x2B);
    ok("RASET 0..479", raset != NULL && raset->n == 4 &&
                       raset->data[2] == 0x01 && raset->data[3] == 0xDF);
    reset();
    uint8_t px[4] = { 0xCD, 0xAB, 0x34, 0x12 };
    ok("submit 1×2 @(5,6)",
       submit_frame(5, 6, 1, 2, NC_RENDER_FMT_RGB565_BE, px) == ESP_OK);
    const rec_t *pix = find_pixels();
    ok("RAMWR 0x2C＋4 B、buffer 原封不動",
       pix != NULL && pix->cmd == 0x2C && pix->bytes == 4 &&
       pix->px[0] == 0xCD && pix->px[1] == 0xAB);
    ok("draws／pixels 統計", nc_renderer_draws() == 1 && nc_renderer_pixels() == 2);
    nc_renderer_uninstall();
}

int main(void)
{
    printf("renderer_test — renderer 唔綁總線（mock backend／mock HAL）\n");
    size_t n = 0;
    const nc_panel_src_t *all = nc_panels_all(&n);
    ok("pack 表有 descriptor", all != NULL && n > 0);

    test_install_and_init();
    test_mode_overrides();
    test_submit();
    test_backend_match();
    test_i80();

    printf("—— %d/%d\n", checks - fails, checks);
    return fails == 0 ? 0 : 1;
}
