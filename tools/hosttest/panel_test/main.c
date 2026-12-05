// panel_test — panel descriptor（文件化驅動）＋內嵌 pack 表的 host 測試。
//
// 驗「文件本身」：pack 表完整、JSON → struct 解析正確、ST7789 真值同舊 C 表一致、
// 壞 descriptor 會被拒絕。唔需要 IDF／板。
#include <stdio.h>
#include <string.h>

#include "nc_panels_gen.h"
#include "nc_renderer_panel.h"

static int fails;
static int checks;

static void ok(const char *name, int cond)
{
    checks++;
    if (!cond) {
        printf("  FAIL %s\n", name);
        fails++;
    } else {
        printf("  PASS %s\n", name);
    }
}

static int parse_packed(const nc_panel_src_t *src, nc_panel_t *out)
{
    char err[96] = {0};
    return nc_panel_parse(src->json, src->len, out, err, sizeof(err)) ? 1 : 0;
}

static const nc_panel_src_t *find(const char *id, size_t n)
{
    const nc_panel_src_t *all = nc_panels_all(&n);
    for (size_t i = 0; i < n; i++) {
        if (strcmp(all[i].id, id) == 0) {
            return &all[i];
        }
    }
    return NULL;
}

int main(void)
{
    printf("panel_test — 文件化面板 descriptor\n");

    size_t n = 0;
    const nc_panel_src_t *all = nc_panels_all(&n);
    ok("內嵌 pack 表非空", all != NULL && n > 0);
    printf("  （pack 咗 %u 個 panel）\n", (unsigned)n);

    const nc_panel_src_t *st = find("ST7789", n);
    ok("pack 表有 ST7789", st != NULL);
    if (st == NULL) {
        printf("—— %d/%d\n", checks - fails, checks);
        return 1;
    }
    nc_panel_t p;
    ok("ST7789 descriptor 解析成功", parse_packed(st, &p));
    ok("id 正確", strcmp(p.id, "ST7789") == 0);
    ok("transport=spi、1 line、有 DC",
       p.transport == NC_PANEL_TRANSPORT_SPI && p.lanes == 1 && p.dc);
    ok("raw 240×320", p.width == 240 && p.height == 320);
    ok("預設 rotation 90、RGB、唔 invert",
       p.rotation == 1 && p.color_order == 0 && p.invert == 0);
    ok("color_format=RGB565_BE", p.color_format == NC_PANEL_FMT_RGB565_BE);
    ok("MADCTL rot 對照 0x00/0x60/0xC0/0xA0",
       p.madctl_rot[0] == 0x00 && p.madctl_rot[1] == 0x60 &&
       p.madctl_rot[2] == 0xC0 && p.madctl_rot[3] == 0xA0);
    ok("BGR bit=0x08", p.bgr_bit == 0x08);
    ok("COLMOD 565=0x55、888=0x66", p.colmod_565 == 0x55 && p.colmod_888 == 0x66);
    ok("display regs caset/raset/ramwr=0x2A/2B/2C",
       p.reg_caset == 0x2A && p.reg_raset == 0x2B && p.reg_ramwr == 0x2C);
    ok("display regs madctl/colmod=0x36/0x3A", p.reg_madctl == 0x36 && p.reg_colmod == 0x3A);
    ok("init 序列非空", p.n_init > 0);
    ok("init 有 variant／inv op",
       ({ int has_v = 0, has_i = 0;
          for (int i = 0; i < p.n_init; i++) {
              if (p.init[i].op == NC_PANEL_OP_VARIANT) has_v = 1;
              if (p.init[i].op == NC_PANEL_OP_INV) has_i = 1;
          }
          has_v && has_i; }));
    ok("init 有 MADCTL／COLMOD 模式 op",
       ({ int has_m = 0, has_c = 0;
          for (int i = 0; i < p.n_init; i++) {
              if (p.init[i].op == NC_PANEL_OP_CMD && p.init[i].arg == NC_PANEL_ARG_MADCTL) has_m = 1;
              if (p.init[i].op == NC_PANEL_OP_CMD && p.init[i].arg == NC_PANEL_ARG_COLMOD) has_c = 1;
          }
          has_m && has_c; }));
    ok("variant 表 9／5／2 條（同舊 C 表一致）",
       p.n_variant[0] == 9 && p.n_variant[1] == 5 && p.n_variant[2] == 2);
    ok("variant 1 第一條 = 0xB2 5 bytes",
       p.variants[0][0].cmd == 0xB2 && p.variants[0][0].len == 5 &&
       p.variants[0][0].data[0] == 0x0C);
    ok("variant 3 gamma E0/E1 各 14 bytes",
       p.variants[2][0].cmd == 0xE0 && p.variants[2][0].len == 14 &&
       p.variants[2][1].cmd == 0xE1 && p.variants[2][1].len == 14);
    ok("x/y offset 預設 0", p.x_off == 0 && p.y_off == 0);
    ok("xy_bytes=2", p.xy_bytes == 2);

    // 負面：壞 JSON／缺欄位／超長參數一定要拒絕
    nc_panel_t bad;
    char err[96];
    ok("壞 JSON → false", !nc_panel_parse("{}", 2, &bad, err, sizeof(err)));
    ok("缺 transport → false", !nc_panel_parse(
        "{\"id\":\"X\",\"panel\":{\"width\":1,\"height\":1,\"rotation\":0},"
        "\"madctl\":{\"rot\":[0,0,0,0],\"bgr_bit\":0},"
        "\"colmod\":{\"RGB565\":1,\"RGB888\":1},"
        "\"regs\":{\"slpout\":1,\"madctl\":1,\"colmod\":1,\"caset\":1,\"raset\":1,"
        "\"ramwr\":1,\"inv_on\":1,\"inv_off\":1,\"dispon\":1},"
        "\"init\":[{\"op\":\"cmd\",\"cmd\":\"slpout\"}]}",
        strlen("{\"id\":\"X\",\"panel\":{\"width\":1,\"height\":1,\"rotation\":0},"
               "\"madctl\":{\"rot\":[0,0,0,0],\"bgr_bit\":0},"
               "\"colmod\":{\"RGB565\":1,\"RGB888\":1},"
               "\"regs\":{\"slpout\":1,\"madctl\":1,\"colmod\":1,\"caset\":1,\"raset\":1,"
               "\"ramwr\":1,\"inv_on\":1,\"inv_off\":1,\"dispon\":1},"
               "\"init\":[{\"op\":\"cmd\",\"cmd\":\"slpout\"}]}"),
        &bad, err, sizeof(err)));
    ok("未知 init op → false", !nc_panel_parse(
        "{\"id\":\"X\",\"transport\":{\"kind\":\"spi\",\"lanes\":1,\"dc\":true},"
        "\"panel\":{\"width\":1,\"height\":1,\"rotation\":0},"
        "\"madctl\":{\"rot\":[0,0,0,0],\"bgr_bit\":0},"
        "\"colmod\":{\"RGB565\":1,\"RGB888\":1},"
        "\"regs\":{\"slpout\":1,\"madctl\":1,\"colmod\":1,\"caset\":1,\"raset\":1,"
        "\"ramwr\":1,\"inv_on\":1,\"inv_off\":1,\"dispon\":1},"
        "\"init\":[{\"op\":\"nope\"}]}", 300, &bad, err, sizeof(err)));

    printf("—— %d/%d\n", checks - fails, checks);
    return fails == 0 ? 0 : 1;
}
