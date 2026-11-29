// .nct / .nce manifest 解碼的 host 測試（不需要板子、不需要 IDF）
//
// 驗的是「模組自我宣告」那張表上的每一條：合法宣告 / 壞 magic / 版本 /
// kind / core / layer / prio / stack / fps / px / mem / budget / 指令表。
// 純 C、零依賴，所以 Mac 或 Windows 都能跑。
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "nc_mod_abi.h"
#include "nc_ncd.h"

static int s_fail;
static int s_case;

static void check_impl(int cond, int line, const char *what)
{
    printf("  %s  %s\n", cond ? "PASS" : "FAIL", what);
    if (!cond) {
        printf("        (%s:%d)\n", __FILE__, line);
        s_fail++;
    }
}

#define CHECK(cond, what) check_impl((cond), __LINE__, (what))

static void case_begin(const char *name)
{
    s_case++;
    printf("[%d] %s\n", s_case, name);
}

// ── 造 manifest ──
static void put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

int main(void)
{
    uint8_t buf[256];
    nc_ncd_t m;

    // ── v1 已退役：任何 v1 manifest 都要被拒 ──
    case_begin("v1 manifest 已退役 → ERR_VERSION");
    {
        memset(buf, 0, NC_NCD_HDR_SIZE);
        put_u32(buf + 0, NC_NCD_MAGIC);
        put_u16(buf + 4, NC_NCD_VERSION);
        buf[6] = NC_NCD_KIND_EFFECT;
        CHECK(nc_ncd_parse(buf, NC_NCD_HDR_SIZE, NC_NCD_HDR_SIZE, &m) == NC_NCD_ERR_VERSION,
              "v1 → ERR_VERSION");
    }

    // ── v2（統一契約）：只有身份＋mem_bytes ──
    case_begin("v2：effect、abi=2、mem 64 KB、冇 meta");
    {
        uint8_t v2[NC_NCD_V2_HDR_SIZE];
        memset(v2, 0, sizeof(v2));
        put_u32(v2 + 0, NC_NCD_MAGIC);
        put_u16(v2 + 4, NC_NCD_VERSION_V2);
        v2[6] = NC_NCD_KIND_EFFECT;
        v2[7] = NC_MOD_ABI_V2;
        put_u32(v2 + 12, 65536);
        CHECK(nc_ncd_parse(v2, sizeof(v2), sizeof(v2), &m) == NC_NCD_OK, "解析成功");
        CHECK(m.ver == NC_NCD_VERSION_V2, "ver = 2");
        CHECK(m.kind == NC_NCD_KIND_EFFECT, "kind = effect");
        CHECK(m.mem_bytes == 65536, "mem_bytes 保留");
        CHECK(m.core == -1 && m.layer == 0 && m.prio == 0, "排程欄位交返 host（-1/0/0）");
        CHECK(m.fps == 0 && m.px == 0, "fps／px 唔再喺 manifest");
        CHECK(m.ncmds == 0 && m.cmds_off == 0, "cmds 交去 meta／政策層");
    }

    case_begin("v2：task 同 effect 同一份 parser（只差 kind）");
    {
        uint8_t v2[NC_NCD_V2_HDR_SIZE];
        memset(v2, 0, sizeof(v2));
        put_u32(v2 + 0, NC_NCD_MAGIC);
        put_u16(v2 + 4, NC_NCD_VERSION_V2);
        v2[6] = NC_NCD_KIND_TASK;
        v2[7] = NC_MOD_ABI_V2;
        put_u32(v2 + 12, 4096);
        CHECK(nc_ncd_parse(v2, sizeof(v2), sizeof(v2), &m) == NC_NCD_OK, "task v2 解析成功");
        CHECK(m.kind == NC_NCD_KIND_TASK && m.ver == NC_NCD_VERSION_V2, "kind=task、ver=2");
    }

    case_begin("v2：kind=system（0）→ 拒");
    {
        uint8_t v2[NC_NCD_V2_HDR_SIZE];
        memset(v2, 0, sizeof(v2));
        put_u32(v2 + 0, NC_NCD_MAGIC);
        put_u16(v2 + 4, NC_NCD_VERSION_V2);
        v2[6] = NC_NCD_KIND_SYSTEM;
        v2[7] = NC_MOD_ABI_V2;
        CHECK(nc_ncd_parse(v2, sizeof(v2), sizeof(v2), &m) == NC_NCD_ERR_KIND, "ERR_KIND");
    }

    case_begin("v2：payload ABI = 1 → 拒（明示，唔係靜默）");
    {
        uint8_t v2[NC_NCD_V2_HDR_SIZE];
        memset(v2, 0, sizeof(v2));
        put_u32(v2 + 0, NC_NCD_MAGIC);
        put_u16(v2 + 4, NC_NCD_VERSION_V2);
        v2[6] = NC_NCD_KIND_EFFECT;
        v2[7] = 1;
        CHECK(nc_ncd_parse(v2, sizeof(v2), sizeof(v2), &m) == NC_NCD_ERR_ABI, "ERR_ABI");
    }

    case_begin("v2：mem 超上限 → 拒");
    {
        uint8_t v2[NC_NCD_V2_HDR_SIZE];
        memset(v2, 0, sizeof(v2));
        put_u32(v2 + 0, NC_NCD_MAGIC);
        put_u16(v2 + 4, NC_NCD_VERSION_V2);
        v2[6] = NC_NCD_KIND_EFFECT;
        v2[7] = NC_MOD_ABI_V2;
        put_u32(v2 + 12, NC_NCD_MAX_MEM + 1u);
        CHECK(nc_ncd_parse(v2, sizeof(v2), sizeof(v2), &m) == NC_NCD_ERR_MEM, "ERR_MEM");
    }

    case_begin("v2：meta 跑到檔案外面 → 拒");
    {
        uint8_t v2[NC_NCD_V2_HDR_SIZE + 4];
        memset(v2, 0, sizeof(v2));
        put_u32(v2 + 0, NC_NCD_MAGIC);
        put_u16(v2 + 4, NC_NCD_VERSION_V2);
        v2[6] = NC_NCD_KIND_EFFECT;
        v2[7] = NC_MOD_ABI_V2;
        put_u32(v2 + 12, 4096);
        put_u32(v2 + 16, 20);              // meta_off
        put_u16(v2 + 20, 100);             // meta_size（超出 28 B 檔）
        CHECK(nc_ncd_parse(v2, sizeof(v2), sizeof(v2), &m) == NC_NCD_ERR_META, "ERR_META");
    }

    case_begin("v2：截斷（23 B）→ ERR_MAGIC");
    {
        uint8_t v2[NC_NCD_V2_HDR_SIZE];
        memset(v2, 0, sizeof(v2));
        put_u32(v2 + 0, NC_NCD_MAGIC);
        put_u16(v2 + 4, NC_NCD_VERSION_V2);
        v2[6] = NC_NCD_KIND_EFFECT;
        v2[7] = NC_MOD_ABI_V2;
        CHECK(nc_ncd_parse(v2, NC_NCD_V2_HDR_SIZE - 1, NC_NCD_V2_HDR_SIZE - 1, &m)
                  == NC_NCD_ERR_MAGIC, "截斷 → MAGIC");
    }

    case_begin("v3 → 未知版本要拒");
    {
        uint8_t v2[NC_NCD_V2_HDR_SIZE];
        memset(v2, 0, sizeof(v2));
        put_u32(v2 + 0, NC_NCD_MAGIC);
        put_u16(v2 + 4, 3);
        CHECK(nc_ncd_parse(v2, sizeof(v2), sizeof(v2), &m) == NC_NCD_ERR_VERSION, "ERR_VERSION");
    }

    printf("\n%s（%d 個失敗）\n", s_fail ? "FAILED" : "ALL PASS", s_fail);
    return s_fail ? 1 : 0;
}
