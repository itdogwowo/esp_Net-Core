// sched_test — NCSCHED codec host test（/schedule.json 的二進位快取格式）
//
// 測什麼：
//   ① CRC32 對標準向量；② 空排程／多筆／同 ms 的 roundtrip；
//   ③ 每一類壞 cache 都要**明確**失敗（截斷、magic、ver、CRC、item 越界、幀太短）；
//   ④ encode 的 cap／參數檢查（唔可以寫爆 buffer、唔可以靜靜截斷）。
#include "nc_sched_fmt.h"

#include <stdio.h>
#include <string.h>

static int g_fail;
static int g_checks;

#define CHECK(cond, fmt, ...)                                              \
    do {                                                                   \
        g_checks++;                                                        \
        if (!(cond)) {                                                     \
            g_fail++;                                                      \
            printf("  ✗ %s:%d " fmt "\n", __FILE__, __LINE__, ##__VA_ARGS__); \
        }                                                                  \
    } while (0)

#define CHECK_EQ(err, want, ctx) \
    CHECK((err) == (want), "%s：got %s want %s", (ctx), esp_err_to_name(err), esp_err_to_name(want))

// 造一幀（內容唔需要真 CRC；格式層只當 bytes）
static void mkframe(uint8_t *f, uint8_t tag)
{
    static const uint8_t base[NC_SCHED_MIN_FRAME] = {
        'N', 'C', 4, 0x01, 0x00, 0x05, 0x31, 0x00, 0x00, 0x00, 0, 0, 0
    };
    memcpy(f, base, sizeof(base));
    f[10] = tag;                                  // 令每幀唔同（測 identity）
}

static void t_crc(void)
{
    printf("CRC32\n");
    CHECK(nc_sched_crc32("123456789", 9) == 0xCBF43926u, "標準向量唔對");
    CHECK(nc_sched_crc32("", 0) == 0u, "空字串應該係 0");
    const uint8_t a[] = { 1, 2, 3 };
    const uint8_t b[] = { 1, 2, 3 };
    CHECK(nc_sched_crc32(a, 3) == nc_sched_crc32(b, 3), "同內容要同 CRC");
    CHECK(nc_sched_crc32(a, 3) != nc_sched_crc32(a, 2), "少一個 byte 要唔同");
}

static void t_empty(void)
{
    printf("空排程\n");
    nc_sched_meta_t m = { .repeat = 0, .src_size = 77, .src_mtime = 1234 };
    uint8_t buf[NC_SCHED_HDR];
    const size_t n = nc_sched_encode(buf, sizeof(buf), &m, NULL, 0);
    CHECK(n == NC_SCHED_HDR, "空排程大細 = header（got %u）", (unsigned)n);
    nc_sched_blob_t b;
    CHECK_EQ(nc_sched_decode(buf, n, &b), ESP_OK, "decode 空排程");
    CHECK(b.n_items == 0, "n_items 應該 0");
    CHECK(b.meta.repeat == 0, "repeat 應該 0");
    CHECK(b.meta.src_size == 77, "src_size 要保留");
    CHECK(b.meta.src_mtime == 1234, "src_mtime 要保留");
    CHECK(b.meta.frames_len == 0, "frames_len 應該 0");
}

static void t_roundtrip(void)
{
    printf("3 筆 roundtrip\n");
    uint8_t f[3][NC_SCHED_MIN_FRAME];
    for (int i = 0; i < 3; i++) {
        mkframe(f[i], (uint8_t)(0xA0 + i));
    }
    nc_sched_item_t it[3] = {
        { .ms = 5000, .frame = f[0], .len = sizeof(f[0]) },
        { .ms = 5000, .frame = f[1], .len = sizeof(f[1]) },
        { .ms = 9000, .frame = f[2], .len = sizeof(f[2]) },
    };
    nc_sched_meta_t m = { .repeat = -1, .src_size = 256, .src_mtime = 0x5F000000 };
    uint8_t buf[512];
    const size_t n = nc_sched_encode(buf, sizeof(buf), &m, it, 3);
    CHECK(n == NC_SCHED_HDR + 3 * NC_SCHED_ITEM + 3 * NC_SCHED_MIN_FRAME,
          "大細唔對（got %u）", (unsigned)n);
    CHECK(n == nc_sched_size(&m, it, 3), "size 同 encode 要一致");

    nc_sched_blob_t b;
    CHECK_EQ(nc_sched_decode(buf, n, &b), ESP_OK, "decode");
    CHECK(b.n_items == 3, "n_items");
    CHECK(b.meta.repeat == -1, "repeat -1 要保留");
    CHECK(b.meta.frames_len == 3 * NC_SCHED_MIN_FRAME, "frames_len");
    CHECK(nc_sched_item_ms(&b, 0) == 5000 && nc_sched_item_ms(&b, 1) == 5000 &&
          nc_sched_item_ms(&b, 2) == 9000, "ms 次序要原樣保留");
    for (size_t i = 0; i < 3; i++) {
        const uint8_t *p = NULL;
        size_t len = 0;
        CHECK_EQ(nc_sched_item_frame(&b, i, &p, &len), ESP_OK, "item_frame");
        CHECK(len == NC_SCHED_MIN_FRAME, "幀長");
        CHECK(p != NULL && memcmp(p, f[i], len) == 0, "第 %u 幀內容要一致", (unsigned)i);
    }
}

static void t_bad_inputs(void)
{
    printf("輸入檢查\n");
    uint8_t f[1][NC_SCHED_MIN_FRAME];
    mkframe(f[0], 0x11);
    nc_sched_item_t it = { .ms = 1, .frame = f[0], .len = sizeof(f[0]) };
    nc_sched_meta_t m = { 0 };
    uint8_t buf[128];

    CHECK(nc_sched_encode(NULL, sizeof(buf), &m, &it, 1) == 0, "out=NULL 要回 0");
    CHECK(nc_sched_encode(buf, sizeof(buf), NULL, &it, 1) == 0, "meta=NULL 要回 0");
    CHECK(nc_sched_size(&m, &it, NC_SCHED_MAX_ITEMS + 1) == 0, "超過上限要回 0");
    nc_sched_item_t shortf = { .ms = 1, .frame = f[0], .len = NC_SCHED_MIN_FRAME - 1 };
    CHECK(nc_sched_size(&m, &shortf, 1) == 0, "幀短過下限要回 0");
    CHECK(nc_sched_encode(buf, sizeof(buf), &m, &shortf, 1) == 0, "幀太短唔可以 encode");
    const size_t need = nc_sched_size(&m, &it, 1);
    CHECK(nc_sched_encode(buf, need - 1, &m, &it, 1) == 0, "cap 差 1 byte 都要拒絕");

    nc_sched_blob_t b;
    CHECK_EQ(nc_sched_decode(NULL, 0, &b), ESP_ERR_INVALID_ARG, "buf=NULL");
    CHECK_EQ(nc_sched_decode(buf, 0, NULL), ESP_ERR_INVALID_ARG, "out=NULL");
}

static void t_corrupt(void)
{
    printf("壞 cache\n");
    uint8_t f[2][NC_SCHED_MIN_FRAME];
    mkframe(f[0], 1);
    mkframe(f[1], 2);
    nc_sched_item_t it[2] = {
        { .ms = 100, .frame = f[0], .len = sizeof(f[0]) },
        { .ms = 200, .frame = f[1], .len = sizeof(f[1]) },
    };
    nc_sched_meta_t m = { .repeat = 0, .src_size = 10, .src_mtime = 20 };
    uint8_t good[256];
    const size_t n = nc_sched_encode(good, sizeof(good), &m, it, 2);
    nc_sched_blob_t b;

    // 截斷
    CHECK_EQ(nc_sched_decode(good, n - 1, &b), ESP_ERR_INVALID_SIZE, "截斷");
    CHECK_EQ(nc_sched_decode(good, NC_SCHED_HDR - 1, &b), ESP_ERR_INVALID_SIZE, "短過 header");

    // magic
    uint8_t tmp[256];
    memcpy(tmp, good, n);
    tmp[0] = 'X';
    CHECK_EQ(nc_sched_decode(tmp, n, &b), ESP_ERR_INVALID_STATE, "magic 錯");

    // ver
    memcpy(tmp, good, n);
    tmp[8] = 2;
    CHECK_EQ(nc_sched_decode(tmp, n, &b), ESP_ERR_INVALID_STATE, "ver 唔夾");

    // item 數超過上限（長度檢查會先中）
    memcpy(tmp, good, n);
    tmp[10] = (uint8_t)(NC_SCHED_MAX_ITEMS + 1);
    CHECK_EQ(nc_sched_decode(tmp, n, &b), ESP_ERR_INVALID_SIZE, "item 數超上限");

    // item offset 唔順序（結構檢查）
    memcpy(tmp, good, n);
    tmp[NC_SCHED_HDR + NC_SCHED_ITEM + 4] = 1;     // 第二筆 off 改成 1
    CHECK_EQ(nc_sched_decode(tmp, n, &b), ESP_ERR_INVALID_SIZE, "off 唔順序");

    // item 幀長太短（結構檢查）
    memcpy(tmp, good, n);
    tmp[NC_SCHED_HDR + 6] = (uint8_t)(NC_SCHED_MIN_FRAME - 1);
    CHECK_EQ(nc_sched_decode(tmp, n, &b), ESP_ERR_INVALID_SIZE, "幀短過下限");

    // CRC：改 frames 內一個 byte
    memcpy(tmp, good, n);
    tmp[n - 1] ^= 0xFF;
    CHECK_EQ(nc_sched_decode(tmp, n, &b), ESP_FAIL, "CRC 錯");

    // frames_len 同實際長度唔夾
    memcpy(tmp, good, n);
    tmp[24] = (uint8_t)(tmp[24] + 1);
    CHECK_EQ(nc_sched_decode(tmp, n, &b), ESP_ERR_INVALID_SIZE, "frames_len 唔夾");
}

static void t_max_items(void)
{
    printf("上限 %u 筆\n", (unsigned)NC_SCHED_MAX_ITEMS);
    static uint8_t frames[NC_SCHED_MAX_ITEMS][NC_SCHED_MIN_FRAME];
    static nc_sched_item_t it[NC_SCHED_MAX_ITEMS];
    static uint8_t buf[NC_SCHED_HDR + NC_SCHED_MAX_ITEMS * NC_SCHED_ITEM +
                        NC_SCHED_MAX_ITEMS * NC_SCHED_MIN_FRAME];
    for (int i = 0; i < NC_SCHED_MAX_ITEMS; i++) {
        mkframe(frames[i], (uint8_t)i);
        it[i] = (nc_sched_item_t){ .ms = (uint32_t)i * 100, .frame = frames[i],
                                   .len = sizeof(frames[0]) };
    }
    nc_sched_meta_t m = { .repeat = 3 };
    const size_t n = nc_sched_encode(buf, sizeof(buf), &m, it, NC_SCHED_MAX_ITEMS);
    CHECK(n != 0, "上限筆數要 encode 得成");
    nc_sched_blob_t b;
    CHECK_EQ(nc_sched_decode(buf, n, &b), ESP_OK, "上限筆數 decode");
    CHECK(b.n_items == NC_SCHED_MAX_ITEMS, "n_items 要等於上限");
    CHECK(b.meta.repeat == 3, "repeat 3 要保留");
    const uint8_t *p = NULL;
    size_t len = 0;
    CHECK_EQ(nc_sched_item_frame(&b, NC_SCHED_MAX_ITEMS - 1, &p, &len), ESP_OK, "最後一筆");
    CHECK_EQ(nc_sched_item_frame(&b, NC_SCHED_MAX_ITEMS, &p, &len), ESP_ERR_INVALID_ARG,
             "越界要拒絕");
}

int main(void)
{
    t_crc();
    t_empty();
    t_roundtrip();
    t_bad_inputs();
    t_corrupt();
    t_max_items();
    printf("\n%d 項檢查，%d 失敗\n", g_checks, g_fail);
    return g_fail == 0 ? 0 : 1;
}
