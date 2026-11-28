// 插件系統統一（ABI v2）的 host 測試：descriptor ＋ region 表佈局。
//
// 唔需要板子／IDF／WAMR —— 只驗純函式 nc_plugin_v2_layout()：
//   · 同一組 region 表，兩個 kind（task／effect）走同一個契約；
//   · 16 B（或自訂 align）對齊、唔重疊、放唔落要明示 false；
//   · descriptor 的 abi／kind／n_regions／table_off／data_off／data_end 正確。
#include <stdio.h>
#include <string.h>

#include "nc_mod_abi.h"
#include "nc_plugin.h"

static int s_fail;
static int s_case;

static void check_impl(int cond, int line, const char *what)
{
    printf("  %s  %s", cond ? "PASS" : "FAIL", what);
    if (!cond) {
        printf("   (line %d)", line);
        s_fail++;
    }
    printf("\n");
}
#define CHECK(cond, what) check_impl((cond), __LINE__, (what))

static void case_begin(const char *name)
{
    s_case++;
    printf("[%d] %s\n", s_case, name);
}

// ─────────────────── 假 backend：模擬 guest 線性記憶體 ───────────────────
#define GUEST_BYTES 4096

static uint8_t s_guest[GUEST_BYTES] __attribute__((aligned(32)));
static const char *s_calls[16];
static int s_ncalls;
static uint32_t s_declare_n = 2;
static uint32_t s_reg0_bytes = 64;
static uint32_t s_reg1_bytes = 256;
static uint32_t s_bind_ret;
static int s_closed;

static void put_region(int i, uint8_t dir, uint8_t align, uint16_t name, uint32_t bytes)
{
    nc_mod_region_t g;
    memset(&g, 0, sizeof(g));
    g.dir = dir;
    g.align = align;
    g.name_id = name;
    g.bytes = bytes;
    memcpy(s_guest + NC_MOD_V2_TABLE_OFF + i * NC_MOD_V2_REGION_BYTES, &g, sizeof(g));
}

static esp_err_t fx_init(void *arena, size_t bytes) { (void)arena; (void)bytes; return ESP_OK; }
static esp_err_t fx_open(nc_plugin_t *out, const nc_plugin_src_t *src)
{
    (void)src;
    memset(s_guest, 0, sizeof(s_guest));
    s_ncalls = 0;
    s_closed = 0;
    *out = (void *)s_guest;
    return ESP_OK;
}
static uint8_t *fx_linear(nc_plugin_t p, uint32_t *bytes)
{
    (void)p;
    *bytes = GUEST_BYTES;
    return s_guest;
}
static esp_err_t fx_call(nc_plugin_t p, const char *fn, int argc, uint32_t *argv, uint32_t *ret)
{
    (void)p;
    if (s_ncalls < 16) {
        s_calls[s_ncalls++] = fn;
    }
    if (strcmp(fn, NC_MOD_V2_EXPORT_DECLARE) == 0) {
        if (s_declare_n >= 1) {
            put_region(0, NC_MOD_REGION_IN, 0, 7, s_reg0_bytes);
        }
        if (s_declare_n >= 2) {
            put_region(1, NC_MOD_REGION_OUT, 0, 9, s_reg1_bytes);
        }
        *ret = s_declare_n;
        return ESP_OK;
    }
    if (strcmp(fn, NC_MOD_V2_EXPORT_BIND) == 0) {
        // 驗 host 寫入的 descriptor／offset
        nc_mod_desc_v2_t d;
        memcpy(&d, s_guest + NC_MOD_V2_DESC_OFF, sizeof(d));
        CHECK(d.abi == NC_MOD_ABI_V2 && d.n_regions == s_declare_n, "bind 見到 descriptor");
        if (s_declare_n == 2 && s_reg1_bytes == 256) {
            nc_mod_region_t t[2];
            memcpy(t, s_guest + NC_MOD_V2_TABLE_OFF, sizeof(t));
            CHECK(t[0].offset == 160 && t[1].offset == 224, "bind 見到 host 填的 offset");
        }
        *ret = s_bind_ret;
        return ESP_OK;
    }
    if (strcmp(fn, NC_MOD_V2_EXPORT_INIT) == 0) {
        *ret = 0;
        return ESP_OK;
    }
    if (strcmp(fn, NC_MOD_V2_EXPORT_TICK) == 0) {
        CHECK(argc == 2 && argv != NULL, "nc_tick 兩個參數");
        if (argc == 2) {
            CHECK(argv[0] == 5 && argv[1] == 1234, "nc_tick(seq=5, time=1234)");
        }
        *ret = 0;
        return ESP_OK;
    }
    return ESP_ERR_NOT_FOUND;
}
static esp_err_t fx_step(nc_plugin_t p, uint32_t frame_id) { (void)p; (void)frame_id; return ESP_OK; }
static void fx_close(nc_plugin_t p) { (void)p; s_closed++; }

static const nc_plugin_backend_t FX = {
    .name = "fake-v2", .init = fx_init, .open = fx_open, .step = fx_step,
    .linear = fx_linear, .call = fx_call, .close = fx_close,
};
static const nc_plugin_backend_t FX_NO_V2 = {
    .name = "fake-old", .init = fx_init, .open = fx_open, .step = fx_step, .close = fx_close,
};

int main(void)
{
    printf("pluginUnified_test — ABI v2 descriptor ＋ region 表\n");

    // ── 1. 兩個 region（in 64、out 256）──
    case_begin("兩個 region：in 64 / out 256，mem 4096");
    {
        nc_plugin_region_t r[2] = {
            { .dir = NC_PLUGIN_REGION_IN,  .align = 0,  .name_id = 7, .bytes = 64 },
            { .dir = NC_PLUGIN_REGION_OUT, .align = 0,  .name_id = 9, .bytes = 256 },
        };
        nc_mod_desc_v2_t d;
        nc_mod_region_t t[2];
        CHECK(nc_plugin_v2_layout(r, 2, NC_PLUGIN_KIND_EFFECT, 4096, &d, t), "layout ok");
        CHECK(d.abi == NC_MOD_ABI_V2, "desc.abi = 2");
        CHECK(d.kind == NC_PLUGIN_KIND_EFFECT, "desc.kind = effect");
        CHECK(d.n_regions == 2, "desc.n_regions = 2");
        CHECK(d.table_off == NC_MOD_V2_TABLE_OFF, "desc.table_off = 32");
        CHECK(d.data_off == NC_MOD_V2_DATA_OFF, "desc.data_off = 160");
        CHECK(t[0].offset == 160, "region0 offset = 160");
        CHECK(t[1].offset == 224, "region1 offset = 224（64 + 16 對齊）");
        CHECK(t[0].dir == NC_MOD_REGION_IN && t[1].dir == NC_MOD_REGION_OUT, "方向保留");
        CHECK(t[0].name_id == 7 && t[1].name_id == 9, "name_id 保留");
        CHECK(t[0].align == 16 && t[1].align == 16, "align 預設 16");
        CHECK(d.data_end == 480, "data_end = 224 + 256");
    }

    // ── 2. 自訂 align：32 / 64 ──
    case_begin("align：in 8 B（align 32）→ out 8 B（align 64）");
    {
        nc_plugin_region_t r[2] = {
            { .dir = NC_PLUGIN_REGION_IN,  .align = 32, .name_id = 1, .bytes = 8 },
            { .dir = NC_PLUGIN_REGION_OUT, .align = 64, .name_id = 2, .bytes = 8 },
        };
        nc_mod_desc_v2_t d;
        nc_mod_region_t t[2];
        CHECK(nc_plugin_v2_layout(r, 2, NC_PLUGIN_KIND_TASK, 4096, &d, t), "layout ok");
        CHECK(t[0].offset == 160, "region0 @160（32 對齊）");
        CHECK(t[1].offset == 192, "region1 @192（160+8=168 → 64 對齊 192）");
        CHECK(d.kind == NC_PLUGIN_KIND_TASK, "kind = task（同一契約）");
    }

    // ── 3. 放唔落 → false ──
    case_begin("放唔落：out 4000 B、mem 4096");
    {
        nc_plugin_region_t r[1] = {
            { .dir = NC_PLUGIN_REGION_OUT, .align = 0, .name_id = 3, .bytes = 4000 },
        };
        nc_mod_desc_v2_t d;
        nc_mod_region_t t[1];
        CHECK(!nc_plugin_v2_layout(r, 1, NC_PLUGIN_KIND_EFFECT, 4096, &d, t),
              "160 + 4000 > 4096 → false（唔縮）");
    }

    // ── 4. 非法方向 ──
    case_begin("非法方向（dir=2）");
    {
        nc_plugin_region_t r[1] = {
            { .dir = 2, .align = 0, .name_id = 4, .bytes = 16 },
        };
        nc_mod_desc_v2_t d;
        nc_mod_region_t t[1];
        CHECK(!nc_plugin_v2_layout(r, 1, NC_PLUGIN_KIND_EFFECT, 4096, &d, t), "dir 唔係 in/out → false");
    }

    // ── 5. 非法 kind ──
    case_begin("非法 kind（0=system、3=未知）");
    {
        nc_plugin_region_t r[1] = {
            { .dir = NC_PLUGIN_REGION_OUT, .align = 0, .name_id = 5, .bytes = 16 },
        };
        nc_mod_desc_v2_t d;
        nc_mod_region_t t[1];
        CHECK(!nc_plugin_v2_layout(r, 1, 0, 4096, &d, t), "kind=0 → false");
        CHECK(!nc_plugin_v2_layout(r, 1, 3, 4096, &d, t), "kind=3 → false");
    }

    // ── 6. 冇 region ──
    case_begin("冇 region（n=0）");
    {
        nc_mod_desc_v2_t d;
        nc_mod_region_t t[1];
        CHECK(nc_plugin_v2_layout(NULL, 0, NC_PLUGIN_KIND_TASK, 4096, &d, t), "n=0 → ok");
        CHECK(d.n_regions == 0 && d.data_end == NC_MOD_V2_DATA_OFF, "n_regions=0、data_end=160");
    }

    // ── 7. mem_bytes=0 → 用上限 128 KB ──
    case_begin("mem_bytes=0：用 NC_MOD_MAX_LINEAR");
    {
        nc_plugin_region_t r[1] = {
            { .dir = NC_PLUGIN_REGION_OUT, .align = 0, .name_id = 6, .bytes = 100000 },
        };
        nc_mod_desc_v2_t d;
        nc_mod_region_t t[1];
        CHECK(nc_plugin_v2_layout(r, 1, NC_PLUGIN_KIND_EFFECT, 0, &d, t), "100000 B 放得落 128 KB");
        CHECK(d.data_end == 100160, "data_end = 100160");
        r[0].bytes = 200000;
        CHECK(!nc_plugin_v2_layout(r, 1, NC_PLUGIN_KIND_EFFECT, 0, &d, t), "200000 B > 128 KB → false");
    }

    // ── 8. 兩個 kind 用同一組 region 得到一樣的佈局 ──
    case_begin("task 同 effect 用同一組 region：佈局一致");
    {
        nc_plugin_region_t r[2] = {
            { .dir = NC_PLUGIN_REGION_IN,  .align = 0, .name_id = 11, .bytes = 32 },
            { .dir = NC_PLUGIN_REGION_OUT, .align = 0, .name_id = 12, .bytes = 64 },
        };
        nc_mod_desc_v2_t d1, d2;
        nc_mod_region_t t1[2], t2[2];
        CHECK(nc_plugin_v2_layout(r, 2, NC_PLUGIN_KIND_TASK, 4096, &d1, t1), "task layout ok");
        CHECK(nc_plugin_v2_layout(r, 2, NC_PLUGIN_KIND_EFFECT, 4096, &d2, t2), "effect layout ok");
        CHECK(memcmp(t1, t2, sizeof(t1)) == 0, "region 表逐 byte 一樣");
        CHECK(d1.data_off == d2.data_off && d1.data_end == d2.data_end, "data 範圍一樣");
        CHECK(d1.kind != d2.kind, "只有 kind 標籤唔同");
    }

    // ── 9. ABI v2 三階段：declare → bind → init → tick ──
    case_begin("v2 open：declare → bind → init 次序；tick(seq,time)");
    {
        nc_plugin_region_t r[2] = {
            { .dir = NC_PLUGIN_REGION_IN,  .align = 0, .name_id = 7, .bytes = 64 },
            { .dir = NC_PLUGIN_REGION_OUT, .align = 0, .name_id = 9, .bytes = 256 },
        };
        nc_mod_desc_v2_t d;
        nc_mod_region_t t[2];
        CHECK(nc_plugin_v2_layout(r, 2, NC_PLUGIN_KIND_EFFECT, 4096, &d, t), "layout 前置 ok");
        CHECK(nc_plugin_set_backend(&FX) == ESP_OK, "backend 設定");
        nc_plugin_src_t src = { .name = "u", .payload = (const uint8_t *)"x", .size = 1,
                                .fmt = 0, .kind = NC_PLUGIN_KIND_EFFECT, .px = 0,
                                .mem_bytes = GUEST_BYTES };
        nc_plugin_t p = NULL;
        s_declare_n = 2; s_reg0_bytes = 64; s_reg1_bytes = 256; s_bind_ret = 0;
        CHECK(nc_plugin_open_v2(&p, &src) == ESP_OK, "open_v2 ok");
        CHECK(s_ncalls == 3, "叫咗 3 個 export（declare/bind/init）");
        CHECK(s_ncalls >= 1 && strcmp(s_calls[0], NC_MOD_V2_EXPORT_DECLARE) == 0, "次序：declare 先");
        CHECK(s_ncalls >= 2 && strcmp(s_calls[1], NC_MOD_V2_EXPORT_BIND) == 0, "次序：bind 第二");
        CHECK(s_ncalls >= 3 && strcmp(s_calls[2], NC_MOD_V2_EXPORT_INIT) == 0, "次序：init 第三");
        CHECK(nc_plugin_tick_v2(p, 5, 1234) == ESP_OK, "tick_v2 ok");
        CHECK(s_ncalls == 4 && strcmp(s_calls[3], NC_MOD_V2_EXPORT_TICK) == 0, "tick 叫 nc_tick");
        // T7：效果輸出由 OUT region 拿（同 v1 的固定 fb 同一個用途）
        const uint8_t *fb = NULL;
        uint32_t fb_bytes = 0;
        CHECK(nc_plugin_frame(p, &fb, &fb_bytes) == ESP_OK, "frame 由 OUT region 拿");
        CHECK(fb_bytes == 256 && fb == s_guest + 224, "ptr=guest+224、bytes=256");
        CHECK(nc_plugin_region_ptr(p, 1, &fb, &fb_bytes) == ESP_ERR_NOT_SUPPORTED,
              "第二個 OUT region 唔存在 → NOT_SUPPORTED");
        nc_plugin_close(p);
        CHECK(s_closed == 1, "close 一次");
        CHECK(nc_plugin_tick_v2(p, 6, 1) != ESP_OK, "close 之後 tick 失敗");
    }

    // ── 10. declare 回超過上限 → 拒 ──
    case_begin("declare 回 9 個 region（上限 8）");
    {
        nc_plugin_src_t src = { .name = "u2", .payload = (const uint8_t *)"x", .size = 1,
                                .fmt = 0, .kind = NC_PLUGIN_KIND_TASK, .px = 0,
                                .mem_bytes = GUEST_BYTES };
        nc_plugin_t p = NULL;
        s_declare_n = 9; s_bind_ret = 0;
        CHECK(nc_plugin_open_v2(&p, &src) != ESP_OK, "open_v2 失敗");
        CHECK(s_closed == 1, "失敗都要 close");
    }

    // ── 11. bind 回非 0 → 拒 ──
    case_begin("bind 回 1 → 拒");
    {
        nc_plugin_src_t src = { .name = "u3", .payload = (const uint8_t *)"x", .size = 1,
                                .fmt = 0, .kind = NC_PLUGIN_KIND_TASK, .px = 0,
                                .mem_bytes = GUEST_BYTES };
        nc_plugin_t p = NULL;
        s_declare_n = 2; s_reg0_bytes = 64; s_reg1_bytes = 256; s_bind_ret = 1;
        CHECK(nc_plugin_open_v2(&p, &src) != ESP_OK, "bind 非 0 → 失敗");
    }

    // ── 12. region 放唔落 → 拒 ──
    case_begin("region 放唔落（out 5000、mem 4096）");
    {
        nc_plugin_src_t src = { .name = "u4", .payload = (const uint8_t *)"x", .size = 1,
                                .fmt = 0, .kind = NC_PLUGIN_KIND_EFFECT, .px = 0,
                                .mem_bytes = GUEST_BYTES };
        nc_plugin_t p = NULL;
        s_declare_n = 1; s_reg0_bytes = 5000; s_bind_ret = 0;
        CHECK(nc_plugin_open_v2(&p, &src) != ESP_OK, "layout 失敗 → open_v2 失敗");
    }

    // ── 13. backend 冇 v2 能力 → NOT_SUPPORTED ──
    case_begin("backend 冇 linear/call → NOT_SUPPORTED");
    {
        CHECK(nc_plugin_set_backend(&FX_NO_V2) == ESP_OK, "舊 backend 設定");
        nc_plugin_src_t src = { .name = "u5", .payload = (const uint8_t *)"x", .size = 1,
                                .fmt = 0, .kind = NC_PLUGIN_KIND_EFFECT, .px = 0,
                                .mem_bytes = GUEST_BYTES };
        nc_plugin_t p = NULL;
        CHECK(nc_plugin_open_v2(&p, &src) == ESP_ERR_NOT_SUPPORTED, "回 NOT_SUPPORTED");
    }

    printf("\n%s（%d 個 case、%d 個 FAIL）\n", s_fail ? "FAIL" : "ALL PASS", s_case, s_fail);
    return s_fail ? 1 : 0;
}
