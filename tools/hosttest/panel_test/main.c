// panel_test — 面板 profile 表的 host 測試（唔需要 IDF／板）。
//
// 驗的是「表本身同硬體事實一致」：
//   · profile 找得到／未知型號明示 NOT NULL；
//   · raw 解像度、COLMOD、MADCTL 旋轉對照；
//   · 每個 init variant 的命令數量（variant 0 = 唔加）。
//
// 唔驗 SPI 時序（要板同示波器）；嗰啲由 drv_spi／drv_tft 上板驗。
#include <stdio.h>
#include <string.h>

#include "nc_tft_panel.h"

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

int main(void)
{
    printf("panel_test — 面板 profile 表\n");

    const nc_tft_profile_t *p = nc_tft_profile_find("ST7789");
    ok("ST7789 profile 存在", p != NULL);
    if (p == NULL) {
        printf("—— %d/%d\n", checks - fails, checks);
        return 1;
    }
    ok("name 正確", strcmp(p->name, "ST7789") == 0);
    ok("raw 240×320", p->width == 240 && p->height == 320);
    ok("COLMOD RGB565 = 0x55", p->colmod_565 == 0x55);
    ok("COLMOD RGB888 = 0x66", p->colmod_888 == 0x66);
    ok("MADCTL rot 0/90/180/270",
       p->madctl_rot[0] == 0x00 && p->madctl_rot[1] == 0x60 &&
       p->madctl_rot[2] == 0xC0 && p->madctl_rot[3] == 0xA0);
    ok("BGR bit = 0x08", p->bgr_bit == 0x08);
    ok("variant 0 冇額外命令", p->n_variant[0] == 0 && p->variant[0] == NULL);
    ok("variant 1 有基本電源命令", p->n_variant[1] > 0 && p->variant[1] != NULL);
    ok("variant 2 有完整時序命令", p->n_variant[2] > 0 && p->variant[2] != NULL);
    ok("variant 3 有 gamma 命令", p->n_variant[3] > 0 && p->variant[3] != NULL);

    // 每個命令的參數長度唔可以超過 data[16]（表寫錯會 out-of-bounds）
    int bad_len = 0;
    for (int v = 1; v <= 3; v++) {
        for (size_t i = 0; i < p->n_variant[v]; i++) {
            if (p->variant[v][i].len > sizeof(p->variant[v][i].data)) {
                bad_len++;
            }
        }
    }
    ok("命令參數長度 ≤ 16", bad_len == 0);

    ok("未知 profile → NULL", nc_tft_profile_find("NO_SUCH_PANEL") == NULL);
    ok("NULL profile → 預設 ST7789", nc_tft_profile_find(NULL) == p);
    ok("空字串 profile → 預設 ST7789", nc_tft_profile_find("") == p);

    printf("—— %d/%d\n", checks - fails, checks);
    return fails == 0 ? 0 : 1;
}
