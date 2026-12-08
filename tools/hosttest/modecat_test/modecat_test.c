// modecat_test — 模式目錄（NCMODES）host 測試。
//
// 驗 nc_mode_catalog 的契約：
//   ① set_local：整份覆寫、source=local、立即落盤（ver 3 佈局＋records CRC）；
//   ② reload：檔案 round-trip（id／maxF／steps／名／source）；
//   ③ set_remote：整份覆寫（last-writer-wins，0 就係 0）；
//   ④ **fill_known**：0 當「未知」，唔好把已知 steps／maxF／名 清走
//      （2026-12-08：remote 冇報長度 → 0x3107 變 total_ms=0 的真正入口）；
//   ⑤ set_remote_ids：id 升序、名／步數留空；
//   ⑥ ver 1／2 舊檔讀得，flush 之後重寫 ver 3；
//   ⑦ 壞檔：（連 .bak 都冇）當空目錄；.bak 好 → 由 .bak 復原；
//   ⑧ clear：連 source 一齊清。
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_timer.h"
#include "nc_mode_catalog.h"

// 由 run.sh 用 -D 指向 build/data（唔可以寫真 /data）
#define TMP_PATH  NC_MODE_PATH ".tmp"
#define BAK_PATH  NC_MODE_PATH ".bak"

static int g_fail;

static void check(bool ok, const char *name)
{
    printf("  %s %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok) {
        g_fail++;
    }
}

// ── CRC32（同 firmware／Python zlib 一致；測試自己計，唔重用實作）──────
static uint32_t crc32_of(const void *data, size_t n)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(crc & 1u)));
        }
    }
    return ~crc;
}

static void wr_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void wr_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint16_t rd_u16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint8_t *read_all(const char *path, size_t *out_n)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return NULL;
    }
    (void)fseek(f, 0, SEEK_END);
    const long sz = ftell(f);
    (void)fseek(f, 0, SEEK_SET);
    if (sz <= 0) {
        (void)fclose(f);
        return NULL;
    }
    uint8_t *b = (uint8_t *)malloc((size_t)sz);
    if (b == NULL) {
        (void)fclose(f);
        return NULL;
    }
    const size_t got = fread(b, 1, (size_t)sz, f);
    (void)fclose(f);
    if (got != (size_t)sz) {
        free(b);
        return NULL;
    }
    *out_n = (size_t)sz;
    return b;
}

// 讀 header：magic／ver／count／records CRC 都要對（回 true 才代表檔案「真係好」）。
static bool file_ok(uint16_t *ver, uint32_t *count)
{
    size_t n = 0;
    uint8_t *b = read_all(NC_MODE_PATH, &n);
    bool ok = false;
    static const uint8_t magic[8] = {'N', 'C', 'M', 'O', 'D', 'E', 'S', 0};
    if (b != NULL && n >= 20 && memcmp(b, magic, 8) == 0) {
        const uint32_t rn = (uint32_t)(n - 20);
        if (rd_u32(b + 16) == crc32_of(b + 20, rn)) {
            if (ver != NULL) {
                *ver = rd_u16(b + 8);
            }
            if (count != NULL) {
                *count = rd_u32(b + 12);
            }
            ok = true;
        }
    }
    free(b);
    return ok;
}

static nc_mode_ent_t mk(uint16_t id, uint16_t maxF, uint32_t steps, const char *name)
{
    nc_mode_ent_t e;
    memset(&e, 0, sizeof e);
    e.id = id;
    e.maxF = maxF;
    e.steps = steps;
    (void)snprintf(e.name, sizeof e.name, "%s", name);
    return e;
}

// 手寫一個 ver 2 舊檔（id u16 | steps u32 | len u8 | name），驗相容性。
static void write_v2_file(void)
{
    static const uint8_t magic[8] = {'N', 'C', 'M', 'O', 'D', 'E', 'S', 0};
    uint8_t buf[128];
    size_t off = 20;
    struct {
        uint16_t id;
        uint32_t steps;
        const char *name;
    } const rec[2] = {{0x0101, 64, "old2"}, {0x0102, 0, ""}};
    for (int i = 0; i < 2; i++) {
        const size_t l = strlen(rec[i].name);
        wr_u16(buf + off, rec[i].id);
        wr_u32(buf + off + 2, rec[i].steps);
        buf[off + 6] = (uint8_t)l;
        memcpy(buf + off + 7, rec[i].name, l);
        off += 7 + l;
    }
    memcpy(buf, magic, 8);
    wr_u16(buf + 8, 2);                 // ver 2
    buf[10] = 2;                        // source=remote
    buf[11] = 0;
    wr_u32(buf + 12, 2);
    wr_u32(buf + 16, crc32_of(buf + 20, off - 20));
    FILE *f = fopen(NC_MODE_PATH, "wb");
    if (f != NULL) {
        (void)fwrite(buf, 1, off, f);
        (void)fclose(f);
    }
}

// 把 main 檔的 records CRC 改壞（模擬半寫／壞卡）。
static void corrupt_crc(void)
{
    size_t n = 0;
    uint8_t *b = read_all(NC_MODE_PATH, &n);
    if (b == NULL || n < 20) {
        free(b);
        return;
    }
    b[16] ^= 0xFFu;
    FILE *f = fopen(NC_MODE_PATH, "wb");
    if (f != NULL) {
        (void)fwrite(b, 1, n, f);
        (void)fclose(f);
    }
    free(b);
}

int main(void)
{
    (void)remove(NC_MODE_PATH);
    (void)remove(TMP_PATH);
    (void)remove(BAK_PATH);
    host_esp_timer_reset();

    // ① 空目錄（未有檔案）
    nc_mode_catalog_reload();
    check(nc_mode_catalog_count() == 0, "空目錄：count 0");
    check(nc_mode_catalog_source() == NC_MODE_SRC_NONE, "空目錄：source NONE");

    // ② set_local → 落盤 ver 3
    nc_mode_ent_t loc[3];
    loc[0] = mk(0x0101, 100, 256, "breathe");
    loc[1] = mk(0x0102, 0, 128, "color");
    loc[2] = mk(0x0103, 0, 0, "demo");
    const uint32_t g0 = nc_mode_catalog_gen();
    check(nc_mode_catalog_set_local(loc, 3) == ESP_OK, "set_local：回 ESP_OK");
    check(nc_mode_catalog_count() == 3, "set_local：3 筆");
    check(nc_mode_catalog_source() == NC_MODE_SRC_LOCAL, "set_local：source LOCAL");
    check(nc_mode_catalog_gen() == g0 + 1, "set_local：gen +1");
    uint16_t ver = 0;
    uint32_t cnt = 0;
    check(file_ok(&ver, &cnt) && ver == 3 && cnt == 3, "落盤：ver 3、3 筆、CRC 對");

    // ③ reload：round-trip
    nc_mode_catalog_reload();
    const nc_mode_ent_t *e = nc_mode_catalog_find(0x0101);
    check(e != NULL && e->steps == 256 && e->maxF == 100 && strcmp(e->name, "breathe") == 0,
          "reload：id／steps／maxF／名 round-trip");
    e = nc_mode_catalog_find(0x0102);
    check(e != NULL && e->steps == 128 && e->maxF == 0 && strcmp(e->name, "color") == 0,
          "reload：第二筆");
    check(nc_mode_catalog_source() == NC_MODE_SRC_LOCAL, "reload：source 保留 LOCAL");

    // ④ set_remote 整份覆寫：0 就係 0（唔會偷偷保留）
    nc_mode_ent_t rem[3];
    rem[0] = mk(0x0101, 0, 0, "");
    rem[1] = mk(0x0102, 0, 0, "");
    rem[2] = mk(0x0103, 0, 0, "");
    check(nc_mode_catalog_set_remote(rem, 3) == ESP_OK, "set_remote：回 ESP_OK");
    e = nc_mode_catalog_find(0x0101);
    check(e != NULL && e->steps == 0 && e->maxF == 0 && e->name[0] == '\0',
          "set_remote：整份覆寫（0 就係 0）");
    check(nc_mode_catalog_source() == NC_MODE_SRC_REMOTE, "set_remote：source REMOTE");

    // ⑤ fill_known：已知值唔會被 0／空字串清走
    nc_mode_catalog_set_local(loc, 3);
    nc_mode_ent_t rem2[3];
    rem2[0] = mk(0x0101, 0, 0, "");        // 對方冇報
    rem2[1] = mk(0x0102, 0, 0, "color2");  // 有報新名
    rem2[2] = mk(0x0103, 0, 0, "");
    nc_mode_catalog_fill_known(rem2, 3);
    check(rem2[0].steps == 256 && rem2[0].maxF == 100 &&
              strcmp(rem2[0].name, "breathe") == 0,
          "fill_known：steps／maxF／名 由目錄補回");
    check(strcmp(rem2[1].name, "color2") == 0, "fill_known：有新名唔會被舊名蓋");
    check(rem2[2].steps == 0, "fill_known：真正未知（0）保持 0");
    nc_mode_catalog_set_remote(rem2, 3);
    e = nc_mode_catalog_find(0x0101);
    check(e != NULL && e->steps == 256 && e->maxF == 100 &&
              strcmp(e->name, "breathe") == 0,
          "fill_known＋set_remote：0x3107 的 total_ms 唔會變 0");

    // ⑥ set_remote_ids：清單先到（名／步數留空、id 升序）
    const uint16_t ids[3] = {0x0103, 0x0101, 0x0102};
    check(nc_mode_catalog_set_remote_ids(ids, 3) == ESP_OK, "set_remote_ids：回 ESP_OK");
    check(nc_mode_catalog_count() == 3 && nc_mode_catalog_at(0)->id == 0x0101 &&
              nc_mode_catalog_at(1)->id == 0x0102 && nc_mode_catalog_at(2)->id == 0x0103,
          "set_remote_ids：id 升序");
    check(nc_mode_catalog_at(0)->steps == 0 && nc_mode_catalog_at(0)->name[0] == '\0',
          "set_remote_ids：名／步數留空");

    // ⑦ ver 2 舊檔讀得；flush 之後重寫 ver 3
    write_v2_file();
    nc_mode_catalog_reload();
    e = nc_mode_catalog_find(0x0101);
    check(nc_mode_catalog_count() == 2 && e != NULL && e->steps == 64 && e->maxF == 0 &&
              strcmp(e->name, "old2") == 0,
          "ver 2 舊檔：讀得（maxF 當 0）");
    check(nc_mode_catalog_flush(true) == ESP_OK, "ver 2 → flush 回 ESP_OK");
    check(file_ok(&ver, &cnt) && ver == 3 && cnt == 2, "ver 2 → 重寫做 ver 3");

    // ⑧ 壞檔：連 .bak 都冇 → 當空目錄（唔會爆）
    (void)remove(BAK_PATH);
    corrupt_crc();
    nc_mode_catalog_reload();
    check(nc_mode_catalog_count() == 0 && nc_mode_catalog_source() == NC_MODE_SRC_NONE,
          "壞 CRC（冇 .bak）→ 當空目錄");

    // ⑨ .bak 好 → 由 .bak 復原
    nc_mode_catalog_set_local(loc, 3);     // 第一次寫：main 好、.bak 未有
    nc_mode_catalog_set_local(loc, 3);     // 第二次寫：舊 main 變 .bak
    corrupt_crc();
    nc_mode_catalog_reload();
    check(nc_mode_catalog_count() == 3, "壞 CRC（有 .bak）→ 由 .bak 復原");

    // ⑩ clear：連 source 一齊清
    nc_mode_catalog_clear();
    check(nc_mode_catalog_count() == 0 && nc_mode_catalog_source() == NC_MODE_SRC_NONE,
          "clear：清空 count／source");

    (void)remove(NC_MODE_PATH);
    (void)remove(TMP_PATH);
    (void)remove(BAK_PATH);

    if (g_fail != 0) {
        printf("—— modecat_test：%d 項 FAIL\n", g_fail);
        return 1;
    }
    printf("—— modecat_test：全部 PASS\n");
    return 0;
}
