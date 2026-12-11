// nc_px_asset_scan.c — 檔案系統外殼：掃一個目錄，逐個檔交去 nc_px_asset.c。
//
// 解析邏輯全部在 nc_px_asset.c（PC 上可測）；呢一支只做 I/O：
//   · 掃描順序：`effects.json` → `*.json`（檔名排序）→ `*.nce`
//   · `*.json` 冇寫 name → 用檔名（去副檔名）
//   · `*.nce` 只登記一個 kind=NCE 的資產（manifest 由 ncm 自己解析；唔重複讀檔）
//   · 壞檔／讀唔到／過大：跳過 + log（計入 rejected），唔會令整張表失效
//
// 呼叫端（pixel_task）自己決定根路徑：APP 模式 = `nc_store_fs_base()` ＋ `/pixel/effects`。
#include "nc_px_asset.h"
#include "nc_px_utf8.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"

static const char *TAG = "px_asset";

#define SCAN_FILE_MAX   16384        // 單一 json 最大（effects.json 現時 ~4 KB）
#define SCAN_ENTRIES    48           // 一個目錄最多收幾個檔
#define SCAN_NAME_LEN   32           // 檔名上限（FAT 8.3 或長檔名都夠）
#define SCAN_PATH_LEN   192



static bool ends_with(const char *s, const char *suffix)
{
    const size_t n = strlen(s);
    const size_t m = strlen(suffix);
    return n >= m && strcmp(s + (n - m), suffix) == 0;
}

// "breathing.json" → "breathing"
static void file_stem(const char *name, char *out, size_t cap)
{
    size_t i = 0;
    for (; name[i] != '\0' && name[i] != '.' && i + 1 < cap; i++) {
        out[i] = name[i];
    }
    i = nc_px_utf8_trim(out, i);
    out[i] = '\0';
}

static int cmp_name(const void *a, const void *b)
{
    return strcmp((const char *)a, (const char *)b);
}

// 讀一個檔 → nc_px_asset_add_json()。hint = 檔名（可選）。
static void load_file(const char *dir, const char *fn, const char *hint, esp_err_t *result)
{
    char path[SCAN_PATH_LEN];
    const int n = snprintf(path, sizeof(path), "%s/%s", dir, fn);
    if (n < 0 || (size_t)n >= sizeof(path)) {
        ESP_LOGW(TAG, "路徑太長：%s/%s", dir, fn);
        nc_px_asset_note_reject();
        return;
    }

    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        ESP_LOGW(TAG, "%s：開唔到", path);
        nc_px_asset_note_reject();
        return;
    }
    // 暫存緩衝：掃描係開機／換場才做，用完即刻還（唔佔住 16 KB BSS）
    char *buf = (char *)malloc(SCAN_FILE_MAX);
    if (buf == NULL) {
        fclose(f);
        nc_px_asset_note_reject();
        return;
    }
    const size_t got = fread(buf, 1, SCAN_FILE_MAX, f);
    const bool too_big = (got == SCAN_FILE_MAX) && (fgetc(f) != EOF);
    fclose(f);
    if (too_big) {
        ESP_LOGW(TAG, "%s：大過 %d B，跳過", path, SCAN_FILE_MAX);
        free(buf);
        nc_px_asset_note_reject();
        return;
    }

    const esp_err_t e = nc_px_asset_add_json(buf, got, hint);
    free(buf);
    if (e != ESP_OK && e != ESP_ERR_INVALID_STATE) {   // 撞名已經有自己的 log
        ESP_LOGW(TAG, "%s：解析失敗（%s）", path, esp_err_to_name(e));
    }
    if (e == ESP_OK) {
        *result = ESP_OK;
    }
}

// *.nce：唔讀內容，只登記名字（manifest 由 ncm 解析；到時 name 可以由 manifest 覆寫）
static void add_nce(const char *fn)
{
    nc_px_asset_t a;
    memset(&a, 0, sizeof(a));
    a.kind = NC_PX_ASSET_NCE;
    char stem[SCAN_NAME_LEN];
    file_stem(fn, stem, sizeof(stem));
    a.name_id = nc_px_name_dict_global_intern(stem, strlen(stem));
    a.name = nc_px_name_dict_global_str(a.name_id);
    (void)nc_px_asset_add(&a);
}

// 由一個已排序／已過濾的檔名清單載入效果；caller 已經做過目錄掃描。
esp_err_t nc_px_asset_scan_names(const char *dir, const char *const *names, size_t n)
{
    if (dir == NULL || (n > 0 && names == NULL)) {
        return ESP_ERR_INVALID_ARG;
    }
    char batch[SCAN_NAME_LEN] = { 0 };
    static char jsons[SCAN_ENTRIES][SCAN_NAME_LEN];
    static char nces[SCAN_ENTRIES][SCAN_NAME_LEN];
    int nj = 0, nn = 0;

    for (size_t i = 0; i < n; i++) {
        const char *fn = names[i];
        if (fn == NULL || fn[0] == '.' || strlen(fn) >= SCAN_NAME_LEN) {
            continue;
        }
        if (strcmp(fn, "effects.json") == 0) {
            memcpy(batch, fn, sizeof(batch));
        } else if (ends_with(fn, ".json")) {
            if (nj < SCAN_ENTRIES) {
                memcpy(jsons[nj++], fn, sizeof(jsons[0]));
            }
        } else if (ends_with(fn, ".nce")) {
            if (nn < SCAN_ENTRIES) {
                memcpy(nces[nn++], fn, sizeof(nces[0]));
            }
        }
    }

    qsort(jsons, (size_t)nj, sizeof(jsons[0]), cmp_name);
    qsort(nces, (size_t)nn, sizeof(nces[0]), cmp_name);

    esp_err_t result = ESP_ERR_NOT_FOUND;
    if (batch[0] != '\0') {
        load_file(dir, batch, NULL, &result);
    }
    for (int i = 0; i < nj; i++) {
        char hint[SCAN_NAME_LEN];
        file_stem(jsons[i], hint, sizeof(hint));
        load_file(dir, jsons[i], hint, &result);
    }
    for (int i = 0; i < nn; i++) {
        add_nce(nces[i]);
        result = ESP_OK;
    }
    return result;
}

esp_err_t nc_px_asset_scan(const char *dir)
{
    if (dir == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    DIR *d = opendir(dir);
    if (d == NULL) {
        ESP_LOGW(TAG, "掃唔到 %s（當作冇效果）", dir);
        return ESP_ERR_NOT_FOUND;
    }

    char (*names)[SCAN_NAME_LEN] = NULL;
    size_t n = 0;
    size_t cap = 0;
    struct dirent *e = NULL;
    while ((e = readdir(d)) != NULL) {
        const char *fn = e->d_name;
        if (fn[0] == '.' || strlen(fn) >= SCAN_NAME_LEN) {
            continue;
        }
        if (strcmp(fn, "effects.json") != 0 &&
            !ends_with(fn, ".json") && !ends_with(fn, ".nce")) {
            continue;
        }
        if (n >= cap) {
            const size_t ncap = (cap == 0) ? 16 : cap * 2;
            char (*tmp)[SCAN_NAME_LEN] = realloc(names, ncap * sizeof(*names));
            if (tmp == NULL) {
                break;
            }
            names = tmp;
            cap = ncap;
        }
        memcpy(names[n++], fn, SCAN_NAME_LEN);
    }
    closedir(d);

    const char **list = NULL;
    if (n > 0) {
        list = malloc(n * sizeof(*list));
        if (list == NULL) {
            free(names);
            return ESP_ERR_NO_MEM;
        }
        for (size_t i = 0; i < n; i++) {
            list[i] = names[i];
        }
    }
    const esp_err_t r = nc_px_asset_scan_names(dir, list, n);
    free(list);
    free(names);
    return r;
}
