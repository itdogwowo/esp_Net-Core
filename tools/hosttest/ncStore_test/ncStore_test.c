// ncStore_test — NCSTORE 權威 DB（/data/config/store.ncst）＋ WiFi 憑證。
//
// 覆蓋：
//   1. 空 DB（未有檔）→ 可用，唔會自己建立檔案
//   2. put／get（bytes＋u32）→ flush → 檔案 magic = NCSTORE、reload 讀得返
//   3. delete → reload 之後真係冇
//   4. 壞主檔 → 有 .bak 就由 .bak 救返；冇 .bak 就報錯＋空 DB，
//      兩種情況都**唔會覆寫原檔**（用家資料優先）
//   5. 憑證：多組 SSID、重複即移到最後、mark_good 保留密碼、remove、clear
//   6. 憑證上限 10（滿了丟最舊）
//   7. cred_json：只有 ssid、唔露密碼、有轉義
//   8. generation：每次成功 flush +1，reload 之後讀得返
//   9. .bak 復原後第一次寫入，唔會拿壞主檔去蓋走好備份
//  10. 同值寫入唔算 dirty（唔會白白重寫 FAT）；clear 連 .bak 一齊刪
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "nc_cred.h"
#include "nc_state_db.h"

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

static char g_dir[] = "/tmp/ncstore_test_XXXXXX";
static char g_path[200];

static void write_file(const char *path, const void *data, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (f != NULL) {
        (void)fwrite(data, 1, n, f);
        (void)fclose(f);
    }
}

static size_t read_file(const char *path, void *out, size_t cap)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return 0;
    }
    const size_t n = fread(out, 1, cap, f);
    (void)fclose(f);
    return n;
}

static void reopen(void)
{
    nc_db_reset();
    (void)nc_db_load(g_path);
}

int main(void)
{
    if (mkdtemp(g_dir) == NULL) {
        printf("ncStore_test FAIL：mkdtemp\n");
        return 1;
    }
    (void)snprintf(g_path, sizeof(g_path), "%s/store.ncst", g_dir);

    printf("[1] 未有檔 → 空 DB，唔會建立檔案\n");
    CHECK(nc_db_load(g_path) == ESP_OK, "load 缺檔應該 OK");
    CHECK(nc_db_count() == 0, "count %u", (unsigned)nc_db_count());
    CHECK(nc_db_generation() == 0, "gen %u", (unsigned)nc_db_generation());
    CHECK(access(g_path, F_OK) != 0, "唔應該自己建檔");
    CHECK(!nc_db_dirty(), "未改唔應該 dirty");

    printf("[2] put／get／flush／reload\n");
    CHECK(nc_db_put(0x0E000101u, "hello", 5) == ESP_OK, "put bytes");
    CHECK(nc_db_put_u32(0x0E000102u, 123456u) == ESP_OK, "put u32");
    CHECK(nc_db_dirty(), "改過應該 dirty");
    char got[16] = {0};
    uint16_t len = 0;
    CHECK(nc_db_get(0x0E000101u, got, sizeof(got), &len), "get bytes");
    CHECK(len == 5 && memcmp(got, "hello", 5) == 0, "值唔對（len=%u）", len);
    bool ok = false;
    CHECK(nc_db_get_u32(0x0E000102u, &ok) == 123456u && ok, "u32 唔對");
    CHECK(!nc_db_get(0x0E0001FFu, NULL, 0, NULL), "冇的 key 應該 false");
    CHECK(nc_db_flush() == ESP_OK, "flush");
    CHECK(!nc_db_dirty(), "flush 後唔應該 dirty");
    CHECK(nc_db_generation() == 1, "gen %u", (unsigned)nc_db_generation());

    uint8_t hdr[8] = {0};
    CHECK(read_file(g_path, hdr, 8) == 8, "檔案應該存在");
    CHECK(memcmp(hdr, "NCSTORE\0", 8) == 0, "magic 唔係 NCSTORE");

    reopen();
    CHECK(nc_db_count() == 2, "reload count %u", (unsigned)nc_db_count());
    CHECK(nc_db_generation() == 1, "reload gen %u", (unsigned)nc_db_generation());
    memset(got, 0, sizeof(got));
    CHECK(nc_db_get(0x0E000101u, got, sizeof(got), &len), "reload get");
    CHECK(len == 5 && memcmp(got, "hello", 5) == 0, "reload 值唔對");
    ok = false;
    CHECK(nc_db_get_u32(0x0E000102u, &ok) == 123456u && ok, "reload u32 唔對");

    printf("[3] delete\n");
    CHECK(nc_db_del(0x0E000101u) == ESP_OK, "del");
    CHECK(nc_db_del(0x0E000101u) == ESP_ERR_NOT_FOUND, "再 del 應該 NOT_FOUND");
    CHECK(nc_db_flush() == ESP_OK, "flush");
    reopen();
    CHECK(nc_db_count() == 1, "delete 後 count %u", (unsigned)nc_db_count());
    CHECK(!nc_db_get(0x0E000101u, NULL, 0, NULL), "delete 後仍然讀到");

    printf("[4] 壞主檔：唔可以覆寫用家資料（.bak 有就救返）\n");
    char gbk[220];
    (void)snprintf(gbk, sizeof(gbk), "%s.bak", g_path);
    write_file(g_path, "garbage-not-a-store-file", 24);
    nc_db_reset();
    CHECK(nc_db_load(g_path) == ESP_OK, "壞主檔＋好 .bak：應該由 .bak 救返");
    CHECK(access(gbk, F_OK) == 0, "這一步需要 .bak（上一節 flush 應該造了）");
    // .bak 係 [3] 之前那份（2 筆：hello＋u32），即 last-known-good 生效。
    CHECK(nc_db_count() == 2, "由 .bak 救返上一份（實際 %u 筆）", (unsigned)nc_db_count());
    memset(got, 0, sizeof(got));
    CHECK(nc_db_get(0x0E000101u, got, sizeof(got), &len) && len == 5 &&
          memcmp(got, "hello", 5) == 0, "救返嘅應該係上一份 hello");
    char raw[64] = {0};
    CHECK(read_file(g_path, raw, sizeof(raw)) == 24, "壞主檔長度應該唔變");
    CHECK(memcmp(raw, "garbage-not-a-store-file", 24) == 0, "壞主檔內容唔應該被改");
    CHECK(!nc_db_dirty(), "救返唔算 dirty");

    printf("[4b] 冇 .bak：壞檔要報錯、當空 DB，原檔仍然唔可以改\n");
    (void)remove(gbk);
    nc_db_reset();
    CHECK(nc_db_load(g_path) != ESP_OK, "壞檔應該報錯");
    CHECK(nc_db_count() == 0, "壞檔當空 DB");
    memset(raw, 0, sizeof(raw));
    CHECK(read_file(g_path, raw, sizeof(raw)) == 24, "原檔長度應該唔變");
    CHECK(memcmp(raw, "garbage-not-a-store-file", 24) == 0, "原檔內容唔應該被改");
    CHECK(!nc_db_dirty(), "讀壞檔唔算 dirty");
    CHECK(nc_db_flush() == ESP_OK, "冇改 → flush 應該 no-op");
    CHECK(read_file(g_path, raw, sizeof(raw)) == 24, "no-op flush 之後原檔仍然要保持");

    printf("[5] 憑證：add／重複移最後／mark_good 保留密碼／remove／clear\n");
    (void)remove(g_path);
    nc_db_reset();
    (void)nc_db_load(g_path);
    CHECK(nc_cred_count() == 0, "初始 0 組");
    CHECK(nc_cred_add("home", "pw1") == ESP_OK, "add home");
    CHECK(nc_cred_add("office", "pw2") == ESP_OK, "add office");
    CHECK(nc_cred_add("lab", "pw3") == ESP_OK, "add lab");
    CHECK(nc_cred_count() == 3, "count %d", nc_cred_count());
    {
        char s[64] = {0};
        CHECK(nc_cred_get(0, s, sizeof(s), NULL, 0) == ESP_OK && strcmp(s, "home") == 0,
              "slot0 = %s", s);
        CHECK(nc_cred_get(2, s, sizeof(s), NULL, 0) == ESP_OK && strcmp(s, "lab") == 0,
              "slot2 = %s", s);
    }
    // 重複 add：更新密碼 + 移去最後
    CHECK(nc_cred_add("home", "pw1b") == ESP_OK, "重複 add");
    CHECK(nc_cred_count() == 3, "重複 add 唔應該加多一組（%d）", nc_cred_count());
    {
        char s[64] = {0};
        char p[64] = {0};
        CHECK(nc_cred_get(2, s, sizeof(s), p, sizeof(p)) == ESP_OK, "get slot2");
        CHECK(strcmp(s, "home") == 0, "重複 add 應該移去最後（slot2=%s）", s);
        CHECK(strcmp(p, "pw1b") == 0, "密碼應該更新（%s）", p);
    }
    // mark_good：pw 傳空 → 保留舊密碼，排最後
    CHECK(nc_cred_mark_good("office") == ESP_OK, "mark_good");
    {
        char s[64] = {0};
        char p[64] = {0};
        CHECK(nc_cred_get(2, s, sizeof(s), p, sizeof(p)) == ESP_OK, "get slot2");
        CHECK(strcmp(s, "office") == 0, "mark_good 應該排最後（%s）", s);
        CHECK(strcmp(p, "pw2") == 0, "mark_good 唔應該清走密碼（%s）", p);
        CHECK(strcmp(nc_cred_last_good(), "office") == 0, "last_good=%s",
              nc_cred_last_good());
    }
    reopen();
    CHECK(nc_cred_count() == 3, "reload count %d", nc_cred_count());
    CHECK(strcmp(nc_cred_last_good(), "office") == 0, "reload last_good=%s",
          nc_cred_last_good());
    CHECK(nc_cred_remove("lab") == ESP_OK, "remove lab");
    CHECK(nc_cred_remove("lab") == ESP_ERR_NOT_FOUND, "再 remove 應該 NOT_FOUND");
    CHECK(nc_cred_count() == 2, "remove 後 count %d", nc_cred_count());
    CHECK(nc_cred_clear() == ESP_OK, "clear");
    CHECK(nc_cred_count() == 0, "clear 後 count %d", nc_cred_count());
    CHECK(strcmp(nc_cred_last_good(), "") == 0, "clear 後 last_good");

    printf("[5b] last_good 跟 slot 移位（刪前面一組／重複 add 都唔可以指錯）\n");
    CHECK(nc_cred_add("aa", "p") == ESP_OK, "add aa");
    CHECK(nc_cred_add("bb", "p") == ESP_OK, "add bb");
    CHECK(nc_cred_add("cc", "p") == ESP_OK, "add cc");          // aa, bb, cc
    CHECK(nc_cred_mark_good("cc") == ESP_OK, "mark_good cc");
    CHECK(nc_cred_remove("aa") == ESP_OK, "remove aa");         // bb, cc
    CHECK(strcmp(nc_cred_last_good(), "cc") == 0,
          "刪走前面一組之後 last_good 應該仍然係 cc（%s）", nc_cred_last_good());
    CHECK(nc_cred_remove("cc") == ESP_OK, "remove cc");         // 刪走 last_good 本身
    CHECK(strcmp(nc_cred_last_good(), "") == 0,
          "刪走 last_good 之後應該清空（%s）", nc_cred_last_good());
    CHECK(nc_cred_add("dd", "p") == ESP_OK, "add dd");          // bb, dd
    CHECK(nc_cred_mark_good("dd") == ESP_OK, "mark_good dd");
    CHECK(nc_cred_add("bb", "p3") == ESP_OK, "重複 add bb（移去最後）");  // dd, bb
    {
        char s[64] = {0};
        CHECK(nc_cred_get(0, s, sizeof(s), NULL, 0) == ESP_OK && strcmp(s, "dd") == 0,
              "重排後 slot0=%s", s);
    }
    CHECK(strcmp(nc_cred_last_good(), "dd") == 0,
          "重複 add 之後 last_good 仍然係 dd（%s）", nc_cred_last_good());
    CHECK(nc_cred_clear() == ESP_OK, "clear（5b 收尾）");

    printf("[6] 上限 10 組（滿了丟最舊）\n");
    for (int i = 0; i < 11; i++) {
        char ssid[16];
        (void)snprintf(ssid, sizeof(ssid), "ap%d", i);
        CHECK(nc_cred_add(ssid, "p") == ESP_OK, "add %s", ssid);
    }
    CHECK(nc_cred_count() == NC_CRED_MAX, "count %d", nc_cred_count());
    {
        char s[64] = {0};
        CHECK(nc_cred_get(0, s, sizeof(s), NULL, 0) == ESP_OK, "get slot0");
        CHECK(strcmp(s, "ap1") == 0, "最舊（ap0）應該被丟（slot0=%s）", s);
        CHECK(nc_cred_get(9, s, sizeof(s), NULL, 0) == ESP_OK, "get slot9");
        CHECK(strcmp(s, "ap10") == 0, "最新應該喺最後（slot9=%s）", s);
    }

    printf("[7] cred_json：只露 ssid、唔露密碼、有轉義\n");
    CHECK(nc_cred_clear() == ESP_OK, "clear");
    CHECK(nc_cred_add("a\"b", "secret") == ESP_OK, "加奇怪 ssid");
    {
        char js[512] = {0};
        const size_t n = nc_cred_json(js, sizeof(js));
        CHECK(n > 0, "json 應該有輸出");
        CHECK(strstr(js, "\"count\":1") != NULL, "json=%s", js);
        CHECK(strstr(js, "a\\\"b") != NULL, "ssid 要轉義：%s", js);
        CHECK(strstr(js, "secret") == NULL, "**唔可以漏密碼**：%s", js);
        CHECK(strstr(js, "ssids") != NULL, "要有 ssids：%s", js);
    }

    printf("[8] 長度限制\n");
    {
        char long_ssid[NC_CRED_SSID_MAX + 2];
        memset(long_ssid, 'x', sizeof(long_ssid) - 1);
        long_ssid[sizeof(long_ssid) - 1] = '\0';
        CHECK(nc_cred_add(long_ssid, "p") == ESP_ERR_INVALID_ARG, "33 字 ssid 要拒絕");
        CHECK(nc_cred_add("ok", NULL) == ESP_OK, "pw=NULL 應該當冇密碼");
        CHECK(nc_db_put(0x0E000201u, "0123456789", 10) == ESP_OK, "put 10 B");
        CHECK(nc_db_flush() == ESP_OK, "flush");
    }

    printf("[9] .bak 復原後第一次寫入：修好主檔但保留好備份\n");
    CHECK(nc_cred_clear() == ESP_OK, "clear（順便刪 .bak）");
    CHECK(access(gbk, F_OK) != 0, "clear 之後 .bak 應該冇咗（唔可以救返舊密碼）");
    CHECK(nc_cred_add("baktest", "pwA") == ESP_OK, "add baktest");
    CHECK(nc_cred_add("bak2", "pwB") == ESP_OK, "add bak2");   // .bak = 只有 baktest 的那份
    write_file(g_path, "corrupt", 7);
    nc_db_reset();
    CHECK(nc_db_load(g_path) == ESP_OK, "壞主檔 → .bak 救返");
    CHECK(nc_cred_count() == 1, "救返一份舊快照（%d 組）", nc_cred_count());
    {
        char s[64] = {0};
        CHECK(nc_cred_get(0, s, sizeof(s), NULL, 0) == ESP_OK && strcmp(s, "baktest") == 0,
              "救返嘅應該係 baktest（%s）", s);
    }
    CHECK(nc_cred_add("bak3", "pwC") == ESP_OK, "救返後寫新資料");
    CHECK(read_file(g_path, raw, sizeof(raw)) > 8, "主檔應該修好");
    memset(raw, 0, sizeof(raw));
    CHECK(read_file(g_path, raw, 8) == 8, "主檔應該存在");
    CHECK(memcmp(raw, "NCSTORE\0", 8) == 0, "主檔 magic 要係 NCSTORE");
    CHECK(access(gbk, F_OK) == 0, "好備份要保留");
    reopen();
    CHECK(nc_cred_count() == 2, "reload 之後 2 組（%d）", nc_cred_count());

    printf("[10] 同值寫入唔算 dirty；clear 刪 .bak\n");
    CHECK(nc_cred_mark_good("bak3") == ESP_OK, "第一次 mark_good（LAST 會變）");
    const uint32_t gen_after = nc_db_generation();
    CHECK(nc_cred_mark_good("bak3") == ESP_OK, "第二次 mark_good");
    CHECK(nc_db_generation() == gen_after,
          "同值 mark_good 唔應該寫盤（gen %u → %u）",
          (unsigned)gen_after, (unsigned)nc_db_generation());
    CHECK(nc_db_put(0x0E000301u, "same", 4) == ESP_OK, "put same");
    CHECK(nc_db_flush() == ESP_OK, "flush");
    const uint32_t gen_same = nc_db_generation();
    CHECK(!nc_db_dirty(), "先清 dirty");
    CHECK(nc_db_put(0x0E000301u, "same", 4) == ESP_OK, "put same 第二次");
    CHECK(!nc_db_dirty(), "同值 put 唔應該 dirty");
    CHECK(nc_db_flush() == ESP_OK, "flush no-op");
    CHECK(nc_db_generation() == gen_same, "同值 put 唔應該加 gen");
    CHECK(nc_cred_clear() == ESP_OK, "clear");
    CHECK(access(gbk, F_OK) != 0, "clear 之後 .bak 要消失");

    // 清理
    char bak[220];
    char tmp[220];
    (void)snprintf(bak, sizeof(bak), "%s.bak", g_path);
    (void)snprintf(tmp, sizeof(tmp), "%s.tmp", g_path);
    (void)remove(g_path);
    (void)remove(bak);
    (void)remove(tmp);
    (void)rmdir(g_dir);

    if (g_fail == 0) {
        printf("ncStore_test OK\n");
        return 0;
    }
    printf("ncStore_test FAIL（%d 項）\n", g_fail);
    return 1;
}
