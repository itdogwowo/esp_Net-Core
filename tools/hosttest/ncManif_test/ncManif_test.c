// ncManif_test — NCMANIF 檔索引格式（header＋SET／DEL／FLAG record、逐筆 CRC）
//
// golden bytes 由 Python zlib.crc32 算出（同 C 的 CRC32 一致），
// 咁樣 C／Python 兩邊就會釘死在同一個 wire 格式，唔會各自漂移。
#include <stdio.h>
#include <string.h>

#include "nc_manifest.h"

static int g_fail;

#define CHECK(cond, ...)                                                        \
    do {                                                                        \
        if (!(cond)) {                                                          \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                         \
            printf(__VA_ARGS__);                                                \
            printf("\n");                                                       \
            g_fail++;                                                           \
        }                                                                       \
    } while (0)

static const uint8_t k_set[] = {
    0x01, 0x02, 0x00, 0x2f, 0x61, 0x34, 0x12, 0x00, 0x00,
    0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa,
    0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa,
    0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa,
    0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa,
    0x01, 0x85, 0x9f, 0xc7, 0xb7,
};
static const uint8_t k_del[] = {
    0x02, 0x02, 0x00, 0x2f, 0x61, 0x55, 0x05, 0x42, 0x3e,
};
static const uint8_t k_flag[] = {
    0x03, 0x02, 0x00, 0x2f, 0x61, 0x00, 0x56, 0xdb, 0x61, 0x02,
};

int main(void)
{
    uint8_t buf[256];
    uint8_t sha[32];
    memset(sha, 0xAA, sizeof sha);

    printf("[1] header\n");
    CHECK(nc_manif_hdr(buf, 8) == 0, "cap 太細要回 0");
    const size_t hn = nc_manif_hdr(buf, sizeof buf);
    CHECK(hn == NC_MANIF_HDR, "header %zu", hn);
    CHECK(memcmp(buf, "NCMANIF\0", 8) == 0, "magic");
    CHECK(nc_manif_hdr_ver(buf, hn) == NC_MANIF_VER, "ver");
    CHECK(nc_manif_hdr_ver(buf, 8) == 0, "不足 16 B 要當唔係");
    buf[0] = 'X';
    CHECK(nc_manif_hdr_ver(buf, hn) == 0, "magic 錯要當唔係");
    buf[0] = 'N';

    printf("[2] SET record（golden）\n");
    const size_t sn = nc_manif_rec_set(buf, sizeof buf, "/a", 0x1234u, sha, 1);
    CHECK(sn == sizeof k_set, "長度 %zu", sn);
    CHECK(memcmp(buf, k_set, sizeof k_set) == 0, "bytes 唔同 golden");
    CHECK(nc_manif_rec_len(buf, sn) == sn, "rec_len");
    CHECK(nc_manif_rec_len(buf, sn - 1) == 0, "截斷要回 0");
    CHECK(nc_manif_rec_set(buf, 10, "/a", 1, sha, 0) == 0, "cap 太細要回 0");
    CHECK(nc_manif_rec_set(buf, sizeof buf, "", 1, sha, 0) == 0, "空 path 要拒");
    CHECK(nc_manif_rec_set(buf, sizeof buf, "/a", 1, NULL, 0) == 0, "sha NULL 要拒");

    printf("[3] DEL record（golden）\n");
    const size_t dn = nc_manif_rec_del(buf, sizeof buf, "/a");
    CHECK(dn == sizeof k_del, "長度 %zu", dn);
    CHECK(memcmp(buf, k_del, sizeof k_del) == 0, "bytes 唔同 golden");
    CHECK(nc_manif_rec_len(buf, dn) == dn, "rec_len");

    printf("[4] FLAG record（golden）\n");
    const size_t fn = nc_manif_rec_flag(buf, sizeof buf, "/a", 0);
    CHECK(fn == sizeof k_flag, "長度 %zu", fn);
    CHECK(memcmp(buf, k_flag, sizeof k_flag) == 0, "bytes 唔同 golden");
    CHECK(nc_manif_rec_len(buf, fn) == fn, "rec_len");

    printf("[5] 未知 type／超長 path\n");
    {
        uint8_t bad[8] = {9, 1, 0, 'x', 0, 0, 0, 0};
        CHECK(nc_manif_rec_len(bad, sizeof bad) == 0, "未知 type 要回 0");
        char longp[NC_MANIF_PATH_MAX + 2];
        memset(longp, 'p', sizeof longp - 1);
        longp[sizeof longp - 1] = '\0';
        longp[0] = '/';
        CHECK(nc_manif_rec_del(buf, sizeof buf, longp) == 0, "超長 path 要拒");
    }

    if (g_fail == 0) {
        printf("ncManif_test OK\n");
        return 0;
    }
    printf("ncManif_test FAIL（%d 項）\n", g_fail);
    return 1;
}
