// catalog_test — effects.json 的 "catalog" 目錄（生成／併入／寫檔）host 測試。
//
// 驗的是 nc_px_catalog 的契約：
//   ① 目錄只加／換一個 top-level member，effects.json 其餘內容原封不動；
//   ② 目錄內容冇變 → 唔寫檔（開機零 flash 寫入）；
//   ③ 目錄有變 → 換走舊的、唔會重複；
//   ④ 加咗目錄之後 paint 的 asset 解析照收（未知 member 跳過）。
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nc_px_asset.h"
#include "nc_px_catalog.h"

static int g_fail;

static void check(bool cond, const char *name)
{
    printf("  %s %s\n", cond ? "PASS" : "FAIL", name);
    if (!cond) {
        g_fail++;
    }
}

#define DIR "tools/hosttest/catalog_test/build"

static const char k_json[] =
    "{\n"
    "  \"version\": 1,\n"
    "  \"_comment\": [\"hand-written demo\"],\n"
    "  \"effects\": [\n"
    "    {\"id\": 1, \"name\": \"breath_r\", \"pixel_n\": 64,\n"
    "     \"program\": [{\"type\": \"math_now\", \"end_Time\": 160}]}\n"
    "  ]\n"
    "}\n";

// 假 ncm 自述：rainbow_effects（2 個示範 slot）、many_effects（26 個 slot，
// 驗證目錄唔再受 16 上限限制）。
static void fill_param(nc_px_cat_param_t *p, uint8_t slot, const char *key, uint16_t def)
{
    memset(p, 0, sizeof(*p));
    p->slot = slot;
    p->type = NC_PX_CAT_TYPE_U16;
    p->min = 0;
    p->max = 4095;
    p->def = def;
    snprintf(p->key, sizeof(p->key), "%s", key);
}

static bool lookup(const char *name, nc_px_cat_head_t *head,
                   nc_px_cat_param_t *param, uint8_t cap)
{
    if (head != NULL) {
        head->ok = true;
        head->px = 600;
        head->nparam = (strcmp(name, "many_effects") == 0) ? 26 : 2;
    }
    if (param == NULL || cap == 0) {
        return true;
    }
    if (strcmp(name, "rainbow_effects") == 0) {
        if (cap < 2) {
            return false;
        }
        fill_param(&param[0], 1, "speed", 1);
        fill_param(&param[1], 6, "hue", 0);
        return true;
    }
    if (strcmp(name, "many_effects") == 0) {
        if (cap < 26) {
            return false;
        }
        char k[8];
        for (int i = 0; i < 26; i++) {
            snprintf(k, sizeof(k), "k%d", i);
            fill_param(&param[i], (uint8_t)i, k, (uint16_t)i);
        }
        return true;
    }
    return false;
}

static char *read_all(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return NULL;
    }
    (void)fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    (void)fseek(f, 0, SEEK_SET);
    char *b = (char *)malloc((size_t)n + 1);
    if (b == NULL) {
        fclose(f);
        return NULL;
    }
    const size_t got = fread(b, 1, (size_t)n, f);
    b[got] = '\0';
    fclose(f);
    return b;
}

static void write_all(const char *path, const char *s)
{
    FILE *f = fopen(path, "wb");
    if (f != NULL) {
        (void)fputs(s, f);
        (void)fclose(f);
    }
}

static char *dup_str(const char *s)
{
    const size_t n = strlen(s) + 1;
    char *d = (char *)malloc(n);
    if (d != NULL) {
        memcpy(d, s, n);
    }
    return d;
}

static int count_str(const char *hay, const char *needle)
{
    int n = 0;
    const size_t m = strlen(needle);
    for (const char *p = hay; (p = strstr(p, needle)) != NULL; p += m) {
        n++;
    }
    return n;
}

static void add_nce(const char *name)
{
    nc_px_asset_t a;
    memset(&a, 0, sizeof(a));
    a.kind = NC_PX_ASSET_NCE;
    a.name_id = nc_px_name_dict_global_intern(name, strlen(name));
    a.name = nc_px_name_dict_global_str(a.name_id);
    (void)nc_px_asset_add(&a);
}

static void add_assets(void)
{
    nc_px_asset_clear();
    (void)nc_px_asset_add_json(k_json, strlen(k_json), NULL);
    add_nce("rainbow_effects");
    add_nce("many_effects");        // 26 個 slot：驗證目錄冇 16 上限
}

int main(void)
{
    printf("catalog_test — effects.json catalog 生成／併入／寫檔\n");
    if (system("mkdir -p " DIR) != 0) {
        printf("  （建目錄失敗，仍繼續）\n");
    }
    add_assets();
    check(nc_px_asset_count() == 3, "3 個效果（1 JSON ＋ 2 .nce）");

    write_all(DIR "/effects.json", k_json);
    check(nc_px_catalog_write(DIR, lookup) == ESP_OK, "catalog_write 成功");
    char *t1 = read_all(DIR "/effects.json");
    check(t1 != NULL && strstr(t1, "\"catalog\"") != NULL, "寫入 catalog member");
    check(t1 != NULL && strstr(t1, "\"rainbow_effects\"") != NULL, "列出 .nce 效果");
    check(t1 != NULL && strstr(t1, "\"hue\"") != NULL, "列出 extra key（hue）");
    check(t1 != NULL && strstr(t1, "\"k25\"") != NULL, "26 個 slot 全部列出（冇 16 上限）");
    check(t1 != NULL && strstr(t1, "\"_comment\"") != NULL, "原有 _comment 保留");
    check(t1 != NULL && strstr(t1, "\"breath_r\"") != NULL, "原有 JSON 效果保留");
    check(t1 != NULL && count_str(t1, "\"catalog\"") == 1, "catalog 只有一份");
    check(t1 != NULL && strstr(t1, "\"examples\"") != NULL, "catalog 附示範");
    check(t1 != NULL && strstr(t1, "\"e_EXAMPLE\"") != NULL, "示範：effect entry");
    check(t1 != NULL && strstr(t1, "\"my_gen\"") != NULL, "示範：generator 段落");

    // ② 冇變 → 唔寫（比較位元組）
    char *before = (t1 != NULL) ? dup_str(t1) : NULL;
    check(nc_px_catalog_write(DIR, lookup) == ESP_OK, "第二次寫（內容冇變）");
    char *t2 = read_all(DIR "/effects.json");
    check(before != NULL && t2 != NULL && strcmp(before, t2) == 0, "冇變就唔重寫");

    // ④ 加咗 catalog 之後 paint 仍 parse 得（未知 member 跳過）
    nc_px_asset_clear();
    check(nc_px_asset_add_json(t2, strlen(t2), NULL) == ESP_OK,
          "有 catalog 的 effects.json 仍可被 paint 解析");
    check(nc_px_asset_count() == 1, "JSON 效果照入表（catalog 唔會變效果）");

    // ③ 目錄內容改變 → 換掉舊的，唔會重複
    add_assets();
    write_all(DIR "/effects.json", k_json);
    check(nc_px_catalog_write(DIR, NULL) == ESP_OK, "冇 lookup → 仍然出目錄（params 空）");
    char *t3 = read_all(DIR "/effects.json");
    check(t3 != NULL && count_str(t3, "\"catalog\"") == 1, "重寫後 catalog 仍只有一份");
    check(t3 != NULL && strstr(t3, "\"hue\"") == NULL, "舊目錄已換走");

    // 冇 effects 的檔案（只有 version）→ 插入之後 paint 照 parse（batch 空陣列）
    write_all(DIR "/effects.json", "{\"version\": 1, \"effects\": []}");
    check(nc_px_catalog_write(DIR, lookup) == ESP_OK, "空 effects 陣列都可寫");
    char *t4 = read_all(DIR "/effects.json");
    nc_px_asset_clear();
    check(t4 != NULL && nc_px_asset_add_json(t4, strlen(t4), NULL) == ESP_OK,
          "version＋catalog 係合法 JSON");

    // 壞 JSON → 唔併、唔覆蓋
    char *out = NULL;
    bool changed = true;
    check(nc_px_catalog_merge("{bad", 4, "{\"version\":1}", &out, &changed) != ESP_OK,
          "壞 JSON → 明示拒絕（唔會覆蓋原檔）");
    check(out == NULL && !changed, "壞 JSON 時冇輸出緩衝");

    free(t1);
    free(t2);
    free(t3);
    free(t4);
    free(before);

    printf("\n%s（%d 個失敗）\n", g_fail ? "FAILED" : "ALL PASS", g_fail);
    return g_fail ? 1 : 0;
}
