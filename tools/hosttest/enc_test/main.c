// enc_test — 旋轉編碼器解碼純函式（唔需要 IDF／GPIO 硬件）。
#include <stdio.h>

#include "nc_enc_drv.h"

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

int main(void)
{
    printf("enc_test — 正交解碼表 ＋ invert/steps\n");
    // 正轉（sequence 0→1→3→2→0）每步 -1 → 合共 -4
    int fwd = 0;
    const int fs[5] = { 0, 1, 3, 2, 0 };
    for (int i = 0; i < 4; i++) {
        fwd += nc_enc_decode_step(fs[i], fs[i + 1]);
    }
    ok("正轉 4 步 = -4", fwd == -4);
    // 反轉（0→2→3→1→0）每步 +1 → 合共 +4
    int rev = 0;
    const int rs[5] = { 0, 2, 3, 1, 0 };
    for (int i = 0; i < 4; i++) {
        rev += nc_enc_decode_step(rs[i], rs[i + 1]);
    }
    ok("反轉 4 步 = +4", rev == 4);
    ok("同一 state = 0", nc_enc_decode_step(2, 2) == 0);
    ok("跳 step（00→11）= 0（唔會亂加）", nc_enc_decode_step(0, 3) == 0);
    ok("跳 step（01→10）= 0", nc_enc_decode_step(1, 2) == 0);
    ok("decode 對稱：正→反抵銷",
       nc_enc_decode_step(0, 1) + nc_enc_decode_step(1, 0) == 0);

    ok("apply 原值", nc_enc_apply(-4, false, 1) == -4);
    ok("apply invert", nc_enc_apply(-4, true, 1) == 4);
    ok("apply steps=2", nc_enc_apply(-4, false, 2) == -8);
    ok("apply steps=0 當 1", nc_enc_apply(-4, false, 0) == -4);
    ok("apply invert+steps", nc_enc_apply(2, true, 3) == -6);

    printf("—— %d/%d\n", checks - fails, checks);
    return fails == 0 ? 0 : 1;
}
