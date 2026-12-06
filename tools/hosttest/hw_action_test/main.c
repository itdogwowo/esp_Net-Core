// hw_action_test — 0x1401 HW_CTL wire payload 解析（純 C，host 可跑）。
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "nc_hw_action.h"

static int g_fail;
static int g_ok;

static void ok(const char *what, int cond)
{
    if (!cond) {
        printf("FAIL %s\n", what);
        g_fail++;
    } else {
        g_ok++;
    }
}

static size_t put(uint8_t *b, uint8_t type, uint8_t id, const char *label, uint16_t value)
{
    const size_t n = strlen(label);
    b[0] = type;
    b[1] = id;
    b[2] = (uint8_t)(n & 0xFFu);
    b[3] = (uint8_t)(n >> 8);
    memcpy(&b[4], label, n);
    b[4 + n] = (uint8_t)(value & 0xFFu);
    b[5 + n] = (uint8_t)(value >> 8);
    return 6 + n;
}

int main(void)
{
    nc_hw_ctl_t c;
    uint8_t b[64];

    size_t n = put(b, 0xFE, 0, "enc_delta", 0xFFFF);
    ok("enc_delta parse", nc_hw_ctl_parse(b, n, &c));
    ok("enc_delta type", c.type == 0xFE);
    ok("enc_delta label", strcmp(c.label, "enc_delta") == 0);
    ok("enc_delta value -1 裝載", c.value == 0xFFFF);

    n = put(b, 8, 1, "vbtn", 0);
    ok("vbtn parse", nc_hw_ctl_parse(b, n, &c));
    ok("vbtn id/value", c.id == 1 && c.value == 0);

    n = put(b, 0, 0, "btn", 1);
    ok("pin parse", nc_hw_ctl_parse(b, n, &c));
    ok("pin label", strcmp(c.label, "btn") == 0);

    n = put(b, 1, 3, "pwm", 2048);
    ok("pwm value", nc_hw_ctl_parse(b, n, &c) && c.value == 2048 && c.id == 3);

    // label 長度邊界：23 OK、24 拒絕
    char l23[24], l24[25];
    memset(l23, 'a', 23); l23[23] = 0;
    memset(l24, 'a', 24); l24[24] = 0;
    n = put(b, 8, 0, l23, 1);
    ok("label 23 OK", nc_hw_ctl_parse(b, n, &c) && strlen(c.label) == 23);
    n = put(b, 8, 0, l24, 1);
    ok("label 24 拒絕", !nc_hw_ctl_parse(b, n, &c));

    // 截斷：少 1 byte value
    n = put(b, 8, 0, "vbtn", 1);
    ok("截斷拒絕", !nc_hw_ctl_parse(b, n - 1, &c));
    // label len 話 5 但實際少
    uint8_t bad[12] = { 8, 0, 5, 0, 'v', 'b', 't', 'n', 0, 0, 0, 0 };
    ok("label len 唔符拒絕", !nc_hw_ctl_parse(bad, 10, &c));
    // 太短
    ok("太短拒絕", !nc_hw_ctl_parse(b, 5, &c));
    ok("NULL 拒絕", !nc_hw_ctl_parse(NULL, 10, &c));

    // 允許 payload 後面有多餘 bytes（向前兼容）
    n = put(b, 0xFE, 0, "enc_delta", 1);
    b[n] = 0xAA; b[n + 1] = 0xBB;
    ok("多餘 bytes 容忍", nc_hw_ctl_parse(b, n + 2, &c) && c.value == 1);

    printf("—— %d/%d\n", g_ok, g_ok + g_fail);
    return g_fail ? 1 : 0;
}
