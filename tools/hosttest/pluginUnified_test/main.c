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

    printf("\n%s（%d 個 case、%d 個 FAIL）\n", s_fail ? "FAIL" : "ALL PASS", s_case, s_fail);
    return s_fail ? 1 : 0;
}
