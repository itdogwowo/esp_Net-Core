// nc_ui_registry.c — page 自動登記（embedded＋FAT），同 ui.json 全域設定。
#include "nc_cache_tbl.h"
#include "nc_cache_dict.h"
#include "nc_ui_registry.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "cJSON.h"
#include "esp_log.h"

#if defined(ESP_PLATFORM)
#include "esp_heap_caps.h"
#endif
#include "nc_ui_pages_gen.h"
#include "nc_cache.h"

static const char *TAG = "ui_reg";

#define UI_CFG_PATH   "/data/ui/ui.json"
#define UI_PAGES_DIR  "/data/ui/pages"
#define UI_REG_SCAN_MS 1000u
#define UI_PAGE_JSON_MAX (24u * 1024u)
#define UI_REG_CACHE_PATH "/data/cache/ui_registry.ncst"
// 舊版 UI registry cache（NCRED payload／magic 不變，只係檔名 `.ncr` → `.ncst`）：
// 新 `.ncst` 成功寫入／讀到之後清走；`.ncr` 之前有 note 入 NCMANIF，刪成功要 forget。
#define UI_REG_CACHE_LEGACY     "/data/cache/ui_registry.ncr"
#define UI_REG_CACHE_LEGACY_BAK UI_REG_CACHE_LEGACY ".bak"
#define UI_REG_CACHE_LEGACY_TMP UI_REG_CACHE_LEGACY ".tmp"
// payload 版本（同時係 nc_cache key->version）：nc_cache_load 用 key->version 比對
// header version，唔會硬 compare NC_CACHE_VERSION（舊 bug 令 ver 2 cache 永遠 miss
// 而且每次開機都被當 header 壞刪檔）。版本唔夾只會 miss→rebuild 覆寫，唔會刪檔。
#define UI_REG_CACHE_VER  2u
#define UI_REG_REC_BYTES  (NC_UI_REG_ID_MAX + NC_UI_REG_STR_MAX * 3 + 16 + \
                           NC_UI_REG_ID_MAX + 2 + 1 + 1 + 4 + 4)

static nc_ui_reg_entry_t s_ent[NC_UI_REG_MAX];
static int      s_n;
static nc_ui_reg_cat_t s_cat[NC_UI_CAT_MAX];
static int      s_ncat;
static char     s_start[NC_UI_REG_ID_MAX];
static int8_t   s_mode_on_end = -1;   // ui.json on_end
static char     s_filter[NC_UI_REG_ID_MAX];
static uint32_t s_refresh_ms = 16;
static uint32_t s_page_cache = 3;
static uint32_t s_gen = 1;
static uint32_t s_last_scan;
static bool     s_inited;
static uint32_t s_src_hash;
static uint32_t s_src_count;

static void copy_s(char *dst, size_t cap, const char *src)
{
    if (dst == NULL || cap == 0) {
        return;
    }
    snprintf(dst, cap, "%s", (src != NULL) ? src : "");
}

static bool hidden_id(const char *id)
{
    return id != NULL && (strcmp(id, "home") == 0 || strcmp(id, "category") == 0 ||
                            strcmp(id, "launcher") == 0);   // launcher = 舊版相容 hidden
}

static char *read_alloc(const char *path, size_t *out_len)
{
    struct stat st;
    if (stat(path, &st) != 0 || st.st_size <= 0 || st.st_size > (long)UI_PAGE_JSON_MAX) {
        return NULL;
    }
    const size_t n = (size_t)st.st_size;
#if defined(ESP_PLATFORM)
    char *buf = (char *)heap_caps_malloc(n + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        buf = (char *)malloc(n + 1);
    }
#else
    char *buf = (char *)malloc(n + 1);
#endif
    if (buf == NULL) {
        return NULL;
    }
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        free(buf);
        return NULL;
    }
    const size_t got = fread(buf, 1, n, f);
    fclose(f);
    if (got != n) {
        free(buf);
        return NULL;
    }
    buf[n] = '\0';
    if (out_len != NULL) {
        *out_len = n;
    }
    return buf;
}

static bool parse_page_meta(const char *id, const char *path, nc_ui_reg_entry_t *e)
{
    size_t len = 0;
    char *buf = read_alloc(path, &len);
    if (buf == NULL) {
        return false;
    }
    cJSON *root = cJSON_ParseWithLength(buf, len);
    free(buf);
    if (root == NULL) {
        ESP_LOGW(TAG, "%s：JSON 壞 → 不用這個 FAT meta", path);
        return false;
    }
    const cJSON *meta = cJSON_GetObjectItemCaseSensitive(root, "meta");
    const cJSON *mid = cJSON_GetObjectItemCaseSensitive(meta, "id");
    if (!cJSON_IsString(mid) || mid->valuestring == NULL || strcmp(mid->valuestring, id) != 0) {
        ESP_LOGW(TAG, "%s：meta.id 同檔名 %s 不符 → 跳過", path, id);
        cJSON_Delete(root);
        return false;
    }
    memset(e, 0, sizeof(*e));
    copy_s(e->id, sizeof(e->id), id);
    const cJSON *title = cJSON_GetObjectItemCaseSensitive(meta, "title");
    const cJSON *desc = cJSON_GetObjectItemCaseSensitive(meta, "desc");
    const cJSON *icon = cJSON_GetObjectItemCaseSensitive(meta, "icon");
    const cJSON *accent = cJSON_GetObjectItemCaseSensitive(meta, "accent");
    const cJSON *cat = cJSON_GetObjectItemCaseSensitive(meta, "category");
    const cJSON *order = cJSON_GetObjectItemCaseSensitive(meta, "order");
    copy_s(e->title, sizeof(e->title), cJSON_IsString(title) ? title->valuestring : id);
    copy_s(e->desc, sizeof(e->desc), cJSON_IsString(desc) ? desc->valuestring : "");
    copy_s(e->icon, sizeof(e->icon), cJSON_IsString(icon) ? icon->valuestring : "layout-dashboard");
    copy_s(e->accent, sizeof(e->accent), cJSON_IsString(accent) ? accent->valuestring : "primary");
    copy_s(e->category, sizeof(e->category), cJSON_IsString(cat) ? cat->valuestring : "system");
    e->order = cJSON_IsNumber(order) ? (uint16_t)order->valueint : 0;
    e->hidden = hidden_id(id);
    e->valid = true;
    e->fat = true;
    cJSON_Delete(root);
    return true;
}

typedef struct {
    char start[NC_UI_REG_ID_MAX];
    uint32_t refresh_ms;
    uint32_t page_cache;
    int8_t mode_on_end;
    int ncat;
    nc_ui_reg_cat_t cat[NC_UI_CAT_MAX];
} ui_cfg_t;

static void ui_cfg_defaults(ui_cfg_t *c)
{
    memset(c, 0, sizeof(*c));
    c->refresh_ms = 16;
    c->page_cache = 3;
    c->mode_on_end = -1;
}

// 解析去 temporary：FAT 檔壞／半寫時可以完整保留上一份已生效 ui.json。
static bool parse_ui_cfg(const char *buf, ui_cfg_t *out)
{
    cJSON *root = cJSON_Parse(buf);
    if (root == NULL || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return false;
    }
    ui_cfg_t t;
    ui_cfg_defaults(&t);
    const cJSON *start = cJSON_GetObjectItemCaseSensitive(root, "start");
    if (cJSON_IsString(start) && start->valuestring != NULL) {
        char tmp[NC_UI_REG_ID_MAX];
        copy_s(tmp, sizeof(tmp), start->valuestring);
        char *slash = strrchr(tmp, '/');
        if (slash != NULL) {
            memmove(tmp, slash + 1, strlen(slash + 1) + 1);
        }
        char *dot = strrchr(tmp, '.');
        if (dot != NULL) {
            *dot = '\0';
        }
        if (tmp[0] != '\0') {
            copy_s(t.start, sizeof(t.start), tmp);
            if (strcmp(t.start, "launcher") == 0) {
                // 舊 FAT ui.json 相容：launcher 已正名 home。
                copy_s(t.start, sizeof(t.start), "home");
            }
        }
    }
    const cJSON *refresh = cJSON_GetObjectItemCaseSensitive(root, "refresh_ms");
    if (cJSON_IsNumber(refresh) && refresh->valueint >= 5 && refresh->valueint <= 1000) {
        t.refresh_ms = (uint32_t)refresh->valueint;
    }
    const cJSON *cache = cJSON_GetObjectItemCaseSensitive(root, "page_cache");
    if (cJSON_IsNumber(cache) && cache->valueint >= 0 && cache->valueint <= 8) {
        t.page_cache = (uint32_t)cache->valueint;
    }
    const cJSON *on_end = cJSON_GetObjectItemCaseSensitive(root, "on_end");
    if (cJSON_IsString(on_end) && on_end->valuestring != NULL) {
        if (strcmp(on_end->valuestring, "next") == 0) {
            t.mode_on_end = 1;
        } else if (strcmp(on_end->valuestring, "stop") == 0) {
            t.mode_on_end = 2;
        } else if (strcmp(on_end->valuestring, "loop") == 0) {
            t.mode_on_end = 0;
        }
    }
    const cJSON *cats = cJSON_GetObjectItemCaseSensitive(root, "categories");
    const cJSON *c = NULL;
    cJSON_ArrayForEach(c, cats) {
        if (t.ncat >= NC_UI_CAT_MAX || !cJSON_IsObject(c)) {
            break;
        }
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(c, "id");
        if (!cJSON_IsString(id) || id->valuestring == NULL || id->valuestring[0] == '\0' ||
            strcmp(id->valuestring, "main") == 0) {
            continue;
        }
        nc_ui_reg_cat_t *d = &t.cat[t.ncat++];
        memset(d, 0, sizeof(*d));
        copy_s(d->id, sizeof(d->id), id->valuestring);
        const cJSON *title = cJSON_GetObjectItemCaseSensitive(c, "title");
        const cJSON *icon = cJSON_GetObjectItemCaseSensitive(c, "icon");
        const cJSON *order = cJSON_GetObjectItemCaseSensitive(c, "order");
        copy_s(d->title, sizeof(d->title), cJSON_IsString(title) ? title->valuestring : d->id);
        copy_s(d->icon, sizeof(d->icon), cJSON_IsString(icon) ? icon->valuestring : "layout-dashboard");
        d->order = cJSON_IsNumber(order) ? (uint16_t)order->valueint : 1000;
    }
    cJSON_Delete(root);
    *out = t;
    return true;
}

static void ui_cfg_commit(const ui_cfg_t *c)
{
    copy_s(s_start, sizeof(s_start), c->start);
    s_refresh_ms = c->refresh_ms;
    s_page_cache = c->page_cache;
    s_mode_on_end = c->mode_on_end;
    s_ncat = c->ncat;
    for (int i = 0; i < c->ncat; i++) {
        s_cat[i] = c->cat[i];
    }
}

// 記住最後一次見到的 FAT 版本（包括壞版本）：同一個 mtime／size 唔重試；
// 刪檔就 mtime=size=0。叫之前做過 stat 的地方可以傳 0 用這個 snapshot。
static uint32_t s_ui_cfg_mtime;
static long s_ui_cfg_size;

static void ui_cfg_watch_snapshot(void)
{
    struct stat st;
    if (stat(UI_CFG_PATH, &st) == 0) {
        s_ui_cfg_mtime = (uint32_t)st.st_mtime;
        s_ui_cfg_size = (long)st.st_size;
    } else {
        s_ui_cfg_mtime = 0;
        s_ui_cfg_size = 0;
    }
}

static void load_ui_cfg(void)
{
    ui_cfg_t cfg;
    char *buf = read_alloc(UI_CFG_PATH, NULL);
    const bool had_fat = (buf != NULL);
    const char *src = "fat";
    bool ok = had_fat && parse_ui_cfg(buf, &cfg);
    free(buf);
    if (!ok) {
        src = had_fat ? "embed-fallback" : "embed";
        ok = parse_ui_cfg(nc_ui_global_json(), &cfg);
    }
    if (!ok) {
        ESP_LOGW(TAG, "ui.json 壞 → 用內建預設");
        ui_cfg_defaults(&cfg);
    }
    ui_cfg_commit(&cfg);
    ESP_LOGI(TAG, "ui.json（%s）：start=%s、refresh=%u ms、page_cache=%u、on_end=%d、categories=%d",
             src, s_start[0] ? s_start : "(default)", (unsigned)s_refresh_ms,
             (unsigned)s_page_cache, (int)s_mode_on_end, s_ncat);
    ui_cfg_watch_snapshot();
}

// 熱更新：FAT 新版先 parse 落 temporary；成功才 commit 並 gen++（home／category
// 由 nc_ui_tick 按 gen 重建）。parse 失敗 caller 會保留舊 cfg 並記住壞版本。
static bool ui_cfg_reload_from_fat(void)
{
    ui_cfg_t cfg;
    char *buf = read_alloc(UI_CFG_PATH, NULL);
    if (buf == NULL) {
        return false;
    }
    const bool ok = parse_ui_cfg(buf, &cfg);
    free(buf);
    if (!ok) {
        return false;
    }
    ui_cfg_commit(&cfg);
    s_gen++;
    ESP_LOGI(TAG, "熱載入 ui.json：start=%s、refresh=%u ms、page_cache=%u、on_end=%d、categories=%d",
             s_start[0] ? s_start : "(default)", (unsigned)s_refresh_ms,
             (unsigned)s_page_cache, (int)s_mode_on_end, s_ncat);
    return true;
}

static void ui_cfg_watch_file(void)
{
    struct stat st;
    if (stat(UI_CFG_PATH, &st) == 0) {
        if ((uint32_t)st.st_mtime != s_ui_cfg_mtime || (long)st.st_size != s_ui_cfg_size) {
            if (!ui_cfg_reload_from_fat()) {
                ESP_LOGW(TAG, "ui.json 新版無效 → 保留上一份（%s）", UI_CFG_PATH);
            }
            s_ui_cfg_mtime = (uint32_t)st.st_mtime;
            s_ui_cfg_size = (long)st.st_size;
        }
    } else if (s_ui_cfg_mtime != 0 || s_ui_cfg_size != 0) {
        ui_cfg_t cfg;
        s_ui_cfg_mtime = 0;
        s_ui_cfg_size = 0;
        if (parse_ui_cfg(nc_ui_global_json(), &cfg)) {
            ui_cfg_commit(&cfg);
            s_gen++;
            ESP_LOGI(TAG, "ui.json 已刪 → 回到內嵌設定");
        } else {
            ESP_LOGE(TAG, "ui.json 刪除後內嵌設定都 parse 唔到");
        }
    }
}

static uint32_t fnv1a(uint32_t h, const void *data, size_t n)
{
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

// fingerprint = 目錄內每個 .json 的 name/mtime/size ＋ ui.json（FAT 或 embedded）。
static void compute_src_fingerprint(void)
{
    uint32_t h = 2166136261u;
    uint32_t count = 0;
    DIR *d = opendir(UI_PAGES_DIR);
    if (d != NULL) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            const char *fn = de->d_name;
            const size_t fl = strlen(fn);
            if (fl < 6 || strcmp(fn + fl - 5, ".json") != 0) {
                continue;
            }
            char path[192];
            snprintf(path, sizeof(path), "%s/%s", UI_PAGES_DIR, fn);
            struct stat st;
            if (stat(path, &st) != 0) {
                continue;
            }
            h = fnv1a(h, fn, fl);
            h = fnv1a(h, &st.st_mtime, sizeof(st.st_mtime));
            h = fnv1a(h, &st.st_size, sizeof(st.st_size));
            count++;
        }
        closedir(d);
    }
    struct stat st;
    if (stat(UI_CFG_PATH, &st) == 0) {
        h = fnv1a(h, "ui.json", 7);
        h = fnv1a(h, &st.st_mtime, sizeof(st.st_mtime));
        h = fnv1a(h, &st.st_size, sizeof(st.st_size));
    } else {
        const char *emb = nc_ui_global_json();
        h = fnv1a(h, "embed", 5);
        h = fnv1a(h, emb, strlen(emb));
    }
    s_src_hash = h;
    s_src_count = count;
}

static void put_fixed(uint8_t *p, const char *s, size_t n)
{
    memset(p, 0, n);
    if (s != NULL) {
        size_t l = strlen(s);
        if (l >= n) {
            l = n - 1;
        }
        memcpy(p, s, l);
    }
}

static size_t cache_payload_size(void)
{
    return 4u + (size_t)s_n * UI_REG_REC_BYTES + 0u;
}

// 清舊 `.ncr`（連 `.ncr.bak`／殘留 `.ncr.tmp`）：只喺新 `.ncst` 成功寫入或讀到之後叫。
//   · `.ncr` 之前有入 NCMANIF → 刪成功先 forget，令 manifest 推 DEL（唔留 ghost）；
//   · `.bak`／`.tmp` 本身被索引 filter 排除，靜默刪走，唔會累積。
static void cleanup_legacy_cache(void)
{
    struct stat st;
    if (stat(UI_REG_CACHE_LEGACY, &st) == 0) {
        if (remove(UI_REG_CACHE_LEGACY) == 0) {
            nc_cache_tbl_forget_file("/cache/ui_registry.ncr");
        } else {
            ESP_LOGW(TAG, "舊 registry cache 刪唔到：%s（errno=%d）",
                     UI_REG_CACHE_LEGACY, errno);
        }
    }
    (void)remove(UI_REG_CACHE_LEGACY_BAK);
    (void)remove(UI_REG_CACHE_LEGACY_TMP);
}

static bool save_registry_cache(void)
{
    if (s_n <= 0) {
        return false;
    }
    const size_t len = cache_payload_size();
    uint8_t *buf = (uint8_t *)malloc(len);
    if (buf == NULL) {
        return false;
    }
    size_t off = 0;
    buf[off++] = (uint8_t)(UI_REG_CACHE_VER & 0xFF);
    buf[off++] = (uint8_t)(UI_REG_CACHE_VER >> 8);
    buf[off++] = (uint8_t)(s_n & 0xFF);
    buf[off++] = (uint8_t)(s_n >> 8);
    for (int i = 0; i < s_n; i++) {
        const nc_ui_reg_entry_t *e = &s_ent[i];
        put_fixed(buf + off, e->id, NC_UI_REG_ID_MAX); off += NC_UI_REG_ID_MAX;
        put_fixed(buf + off, e->title, NC_UI_REG_STR_MAX); off += NC_UI_REG_STR_MAX;
        put_fixed(buf + off, e->desc, NC_UI_REG_STR_MAX); off += NC_UI_REG_STR_MAX;
        put_fixed(buf + off, e->icon, NC_UI_REG_STR_MAX); off += NC_UI_REG_STR_MAX;
        put_fixed(buf + off, e->accent, 16); off += 16;
        put_fixed(buf + off, e->category, NC_UI_REG_ID_MAX); off += NC_UI_REG_ID_MAX;
        buf[off++] = (uint8_t)(e->order & 0xFF);
        buf[off++] = (uint8_t)(e->order >> 8);
        buf[off++] = e->fat ? 1 : 0;
        buf[off++] = e->hidden ? 1 : 0;
        memcpy(buf + off, &e->mtime, 4); off += 4;
        const uint32_t sz = (uint32_t)e->size;
        memcpy(buf + off, &sz, 4); off += 4;
    }
    nc_cache_key_t key = {
        .version = UI_REG_CACHE_VER,
        .codec = NC_CACHE_CODEC_NONE,
        .src_size = s_src_hash,
        .src_mtime = s_src_count,
    };
    const esp_err_t err = nc_cache_save(UI_REG_CACHE_PATH, &key, buf, off);
    free(buf);
    if (err != ESP_OK) {
        // 寫入失敗如果連主檔都冇（舊檔被移走／rename 失敗），manifest 唔可以留 ghost。
        struct stat st;
        if (stat(UI_REG_CACHE_PATH, &st) != 0) {
            nc_cache_tbl_forget_file("/cache/ui_registry.ncst");
        }
        ESP_LOGW(TAG, "registry cache 儲存失敗：%s", esp_err_to_name(err));
        return false;
    }
    nc_cache_tbl_note_file("/cache/ui_registry.ncst");  // 新路徑自動入 NCMANIF
    // 統一字典 fixed UI_REGISTRY：寫入成功 → touch（source_fp = 來源指紋 s_src_hash）。
    (void)nc_cache_dict_touch(NC_CACHE_KIND_UI_REGISTRY, 0, s_src_hash,
                              (uint8_t)UI_REG_CACHE_VER, NC_CACHE_TBL_VALID, 0);
    cleanup_legacy_cache();   // 新 .ncst 已寫好 → 舊 .ncr 可以清（連 manifest forget）
    return true;
}

static bool load_registry_cache(void)
{
    uint8_t *buf = NULL;
    size_t len = 0;
    nc_cache_info_t info;
    nc_cache_key_t key = {
        .version = UI_REG_CACHE_VER,
        .codec = NC_CACHE_CODEC_NONE,
        .src_size = s_src_hash,
        .src_mtime = s_src_count,
    };
    const esp_err_t err = nc_cache_load(UI_REG_CACHE_PATH, &key, false, &buf, &len, &info);
    if (err != ESP_OK) {
        // 壞檔（header／payload CRC 錯）→ nc_cache_load 已 unlink；manifest 要同步 DEL，
        // 否則舊 SET 會變 ghost。key 唔夾（version／fingerprint）檔仍在 → 唔好 forget，
        // 等下面 rebuild save 成功後 note SET 覆寫。
        if (err == ESP_ERR_INVALID_STATE) {
            struct stat st;
            if (stat(UI_REG_CACHE_PATH, &st) != 0) {
                nc_cache_tbl_forget_file("/cache/ui_registry.ncst");
            }
        }
        return false;
    }
    (void)info;
    if (len < 4) {
        free(buf);
        return false;
    }
    const uint16_t ver = (uint16_t)(buf[0] | (buf[1] << 8));
    const uint16_t n = (uint16_t)(buf[2] | (buf[3] << 8));
    if (ver != UI_REG_CACHE_VER || n > NC_UI_REG_MAX ||
        len != 4u + (size_t)n * UI_REG_REC_BYTES) {
        free(buf);
        return false;
    }
    s_n = 0;
    size_t off = 4;
    for (uint16_t i = 0; i < n; i++) {
        nc_ui_reg_entry_t *e = &s_ent[s_n];
        memset(e, 0, sizeof(*e));
        memcpy(e->id, buf + off, NC_UI_REG_ID_MAX); off += NC_UI_REG_ID_MAX;
        memcpy(e->title, buf + off, NC_UI_REG_STR_MAX); off += NC_UI_REG_STR_MAX;
        memcpy(e->desc, buf + off, NC_UI_REG_STR_MAX); off += NC_UI_REG_STR_MAX;
        memcpy(e->icon, buf + off, NC_UI_REG_STR_MAX); off += NC_UI_REG_STR_MAX;
        memcpy(e->accent, buf + off, 16); off += 16;
        memcpy(e->category, buf + off, NC_UI_REG_ID_MAX); off += NC_UI_REG_ID_MAX;
        e->id[sizeof(e->id) - 1] = '\0';
        e->title[sizeof(e->title) - 1] = '\0';
        e->desc[sizeof(e->desc) - 1] = '\0';
        e->icon[sizeof(e->icon) - 1] = '\0';
        e->accent[sizeof(e->accent) - 1] = '\0';
        e->category[sizeof(e->category) - 1] = '\0';
        e->order = (uint16_t)(buf[off] | (buf[off + 1] << 8)); off += 2;
        e->fat = buf[off++] != 0;
        e->hidden = buf[off++] != 0;
        memcpy(&e->mtime, buf + off, 4); off += 4;
        uint32_t sz = 0;
        memcpy(&sz, buf + off, 4); off += 4;
        e->size = (long)sz;
        e->valid = (e->id[0] != '\0');
        if (e->valid) {
            s_n++;
        }
    }
    free(buf);
    if (s_n <= 0) {
        return false;
    }
    // 新 `.ncst` 讀到（NCRED payload 不變）→ 記字典 fixed 項，並清走舊 `.ncr`。
    (void)nc_cache_dict_touch(NC_CACHE_KIND_UI_REGISTRY, 0, s_src_hash,
                              (uint8_t)UI_REG_CACHE_VER, NC_CACHE_TBL_VALID, 0);
    cleanup_legacy_cache();
    return true;
}

static nc_ui_reg_entry_t *find_mut(const char *id)
{
    for (int i = 0; i < s_n; i++) {
        if (s_ent[i].valid && strcmp(s_ent[i].id, id) == 0) {
            return &s_ent[i];
        }
    }
    return NULL;
}

static void add_or_replace(const nc_ui_reg_entry_t *ne, uint32_t mtime, long size)
{
    nc_ui_reg_entry_t *e = find_mut(ne->id);
    if (e != NULL) {
        const bool changed = (strcmp(e->title, ne->title) != 0 ||
                              strcmp(e->desc, ne->desc) != 0 ||
                              strcmp(e->icon, ne->icon) != 0 ||
                              strcmp(e->accent, ne->accent) != 0 ||
                              strcmp(e->category, ne->category) != 0 ||
                              e->order != ne->order || !e->fat ||
                              e->mtime != mtime || e->size != size);
        *e = *ne;
        e->fat = true;
        e->mtime = mtime;
        e->size = size;
        if (changed) {
            s_gen++;
        }
        return;
    }
    if (s_n >= NC_UI_REG_MAX) {
        ESP_LOGW(TAG, "page registry 滿（%d）→ 跳過 %s", NC_UI_REG_MAX, ne->id);
        return;
    }
    s_ent[s_n++] = *ne;
    s_gen++;
}

static void scan_fat(void)
{
    DIR *d = opendir(UI_PAGES_DIR);
    if (d == NULL) {
        return;
    }
    bool seen[NC_UI_REG_MAX] = {0};
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        const char *fn = de->d_name;
        const size_t fl = strlen(fn);
        if (fl < 6 || strcmp(fn + fl - 5, ".json") != 0) {
            continue;
        }
        char id[NC_UI_REG_ID_MAX];
        const size_t il = fl - 5;
        if (il == 0 || il >= sizeof(id)) {
            continue;
        }
        memcpy(id, fn, il);
        id[il] = '\0';
        char path[192];
        snprintf(path, sizeof(path), "%s/%s", UI_PAGES_DIR, fn);
        struct stat st;
        if (stat(path, &st) != 0) {
            continue;
        }
        nc_ui_reg_entry_t *old = find_mut(id);
        int seen_i = -1;
        for (int i = 0; i < s_n; i++) {
            if (s_ent[i].valid && strcmp(s_ent[i].id, id) == 0) {
                seen_i = i;
                break;
            }
        }
        if (old != NULL && old->fat && old->mtime == (uint32_t)st.st_mtime &&
            old->size == (long)st.st_size) {
            if (seen_i >= 0) {
                seen[seen_i] = true;
            }
            continue;
        }
        nc_ui_reg_entry_t ne;
        if (!parse_page_meta(id, path, &ne)) {
            // 壞檔唔可以令 current FAT 頁嘅 metadata 消失，否則 nc_ui_tick 會
            // 見 gen 變／find NULL 而 fallback embedded，違反「壞檔保留舊畫面」。
            // 保留上次 valid metadata；只記住壞版本 mtime/size 等檔案再改才 parse。
            if (old != NULL && old->fat) {
                if (seen_i >= 0) {
                    seen[seen_i] = true;   // 唔好被下面「FAT 已刪」loop 當成消失
                }
                old->mtime = (uint32_t)st.st_mtime;
                old->size = (long)st.st_size;
            }
            continue;
        }
        add_or_replace(&ne, (uint32_t)st.st_mtime, (long)st.st_size);
        for (int i = 0; i < s_n; i++) {
            if (s_ent[i].valid && strcmp(s_ent[i].id, id) == 0) {
                seen[i] = true;
                break;
            }
        }
    }
    closedir(d);
    // 移除已消失的 FAT 頁；embedded 同名頁要復活，所以由 embedded 表重抄。
    for (int i = 0; i < s_n; i++) {
        if (s_ent[i].fat && !seen[i]) {
            s_ent[i].valid = false;
            s_gen++;
        }
    }
    size_t emn = 0;
    const nc_ui_page_meta_t *em = nc_ui_pages_meta(&emn);
    for (size_t i = 0; i < emn; i++) {
        nc_ui_reg_entry_t *e = find_mut(em[i].id);
        if (e == NULL) {
            if (s_n >= NC_UI_REG_MAX) {
                continue;
            }
            e = &s_ent[s_n++];
            memset(e, 0, sizeof(*e));
            copy_s(e->id, sizeof(e->id), em[i].id);
            s_gen++;
        }
        if (e->valid && e->fat) {
            continue;   // FAT 覆蓋中
        }
        e->valid = true;
        e->fat = false;
        e->hidden = hidden_id(em[i].id);
        copy_s(e->title, sizeof(e->title), em[i].title ? em[i].title : em[i].id);
        copy_s(e->desc, sizeof(e->desc), em[i].desc ? em[i].desc : "");
        copy_s(e->icon, sizeof(e->icon), em[i].icon ? em[i].icon : "layout-dashboard");
        copy_s(e->accent, sizeof(e->accent), em[i].accent ? em[i].accent : "primary");
        copy_s(e->category, sizeof(e->category),
               em[i].category ? em[i].category : "system");
        e->order = em[i].order;
    }
    // compact
    int w = 0;
    for (int i = 0; i < s_n; i++) {
        if (s_ent[i].valid) {
            if (w != i) {
                s_ent[w] = s_ent[i];
            }
            w++;
        }
    }
    if (w != s_n) {
        s_n = w;
        s_gen++;
    }
}

static void rebuild_categories(void)
{
    for (int i = 0; i < s_ncat; i++) {
        s_cat[i].count = 0;
    }
    for (int i = 0; i < s_n; i++) {
        const nc_ui_reg_entry_t *e = &s_ent[i];
        if (!e->valid || e->hidden || e->category[0] == '\0' ||
            strcmp(e->category, "main") == 0) {
            continue;
        }
        nc_ui_reg_cat_t *c = NULL;
        for (int j = 0; j < s_ncat; j++) {
            if (strcmp(s_cat[j].id, e->category) == 0) {
                c = &s_cat[j];
                break;
            }
        }
        if (c == NULL) {
            if (s_ncat >= NC_UI_CAT_MAX) {
                continue;
            }
            c = &s_cat[s_ncat++];
            memset(c, 0, sizeof(*c));
            copy_s(c->id, sizeof(c->id), e->category);
            copy_s(c->title, sizeof(c->title), e->category);
            copy_s(c->icon, sizeof(c->icon), "layout-dashboard");
            c->order = 1000;
        }
        c->count++;
    }
}

// ── 統一狀態管理器：UI page registry 經 cache_tbl 查詢（owner=lvgl）──
enum { UI_K_PAGE = 0 };
static nc_cache_tbl_lookup_t s_ui_ops;
static bool s_ui_ops_ok;

static const nc_ui_reg_entry_t *ui_find_internal(const char *id)
{
    if (id == NULL) {
        return NULL;
    }
    for (int i = 0; i < s_n; i++) {
        if (s_ent[i].valid && strcmp(s_ent[i].id, id) == 0) {
            return &s_ent[i];
        }
    }
    return NULL;
}

static const void *ui_ops_find(uint32_t kind, const char *q, void *ctx)
{
    (void)ctx;
    return (kind == UI_K_PAGE) ? ui_find_internal(q) : NULL;
}
static const void *ui_ops_at(uint32_t kind, uint32_t i, void *ctx)
{
    (void)ctx;
    return (kind == UI_K_PAGE && i < (uint32_t)s_n) ? &s_ent[i] : NULL;
}
static uint32_t ui_ops_count(uint32_t kind, void *ctx)
{
    (void)ctx;
    return (kind == UI_K_PAGE) ? (uint32_t)s_n : 0u;
}

static void ui_ops_ensure(void)
{
    if (s_ui_ops_ok) {
        return;
    }
    s_ui_ops.find = ui_ops_find;
    s_ui_ops.at = ui_ops_at;
    s_ui_ops.count = ui_ops_count;
    s_ui_ops.ctx = NULL;
    s_ui_ops_ok = nc_cache_tbl_set_lookup(NC_CACHE_TBL_UI_PAGES,
                                          NC_CACHE_TBL_OWNER_LVGL, &s_ui_ops);
}

static void ui_publish(void)
{
    ui_ops_ensure();
    (void)nc_cache_tbl_publish(NC_CACHE_TBL_UI_PAGES, NC_CACHE_TBL_OWNER_LVGL,
                               NC_CACHE_TBL_VALID, s_src_hash ? s_src_hash : 1u,
                               0, 0, (size_t)s_n);
}

void nc_ui_registry_init(void)
{
    if (s_inited) {
        return;
    }
    ui_ops_ensure();
    // 舊 `.ncr` 已經唔會再讀：一開機就清走（連 manifest forget），唔好等新 cache
    // 成功寫入；新 cache 寫唔到都冇理由留低一個冇人讀嘅舊格式檔。
    cleanup_legacy_cache();
    s_n = 0;
    s_ncat = 0;
    s_gen = 1;
    load_ui_cfg();
    compute_src_fingerprint();
    if (load_registry_cache()) {
        rebuild_categories();
        s_last_scan = 0;
        s_inited = true;
        ui_publish();
        ESP_LOGI(TAG, "registry cache hit：%d page(s)、%d category（src %08x/%u）",
                 s_n, s_ncat, (unsigned)s_src_hash, (unsigned)s_src_count);
        return;
    }
    // embedded 先入表（hidden 頁照入，provider 會過濾）。
    size_t emn = 0;
    const nc_ui_page_meta_t *em = nc_ui_pages_meta(&emn);
    for (size_t i = 0; i < emn && s_n < NC_UI_REG_MAX; i++) {
        nc_ui_reg_entry_t *e = &s_ent[s_n++];
        memset(e, 0, sizeof(*e));
        copy_s(e->id, sizeof(e->id), em[i].id);
        copy_s(e->title, sizeof(e->title), em[i].title ? em[i].title : em[i].id);
        copy_s(e->desc, sizeof(e->desc), em[i].desc ? em[i].desc : "");
        copy_s(e->icon, sizeof(e->icon), em[i].icon ? em[i].icon : "layout-dashboard");
        copy_s(e->accent, sizeof(e->accent), em[i].accent ? em[i].accent : "primary");
        copy_s(e->category, sizeof(e->category),
               em[i].category ? em[i].category : "system");
        e->order = em[i].order;
        e->hidden = hidden_id(em[i].id);
        e->valid = true;
    }
    scan_fat();
    rebuild_categories();
    (void)save_registry_cache();
    s_last_scan = 0;
    s_inited = true;
    ui_publish();
    ESP_LOGI(TAG, "registry：%d page(s)、%d category、gen=%u（FAT %s）",
             s_n, s_ncat, (unsigned)s_gen, UI_PAGES_DIR);
}

void nc_ui_registry_tick(uint32_t now_ms)
{
    if (!s_inited) {
        return;
    }
    if (now_ms - s_last_scan < UI_REG_SCAN_MS) {
        return;
    }
    s_last_scan = now_ms;
    const uint32_t gen0 = s_gen;
    // ui.json（start／categories／refresh／on_end）同 pages 用同一個 1 s cadence；
    // 只有 parse 成功才 commit，壞版本保留上一份並記住 mtime/size 唔重試。
    ui_cfg_watch_file();
    scan_fat();
    rebuild_categories();
    if (s_gen != gen0) {
        compute_src_fingerprint();
        (void)save_registry_cache();
        ESP_LOGI(TAG, "registry 更新：%d page(s)、%d category、gen=%u",
                 s_n, s_ncat, (unsigned)s_gen);
        ui_publish();
    } else if (nc_cache_tbl_state(NC_CACHE_TBL_UI_PAGES) == NC_CACHE_TBL_STALE) {
        ui_publish();       // 巡邏確認冇變／非 pages 檔改動 → 清除 STALE
    }
}

uint32_t nc_ui_registry_gen(void) { return s_gen; }
int nc_ui_registry_count(void)
{
    ui_ops_ensure();
    return s_ui_ops_ok
        ? (int)nc_cache_tbl_count(NC_CACHE_TBL_UI_PAGES, UI_K_PAGE) : s_n;
}

const nc_ui_reg_entry_t *nc_ui_registry_at(int idx)
{
    ui_ops_ensure();
    if (s_ui_ops_ok) {
        return (idx >= 0) ? (const nc_ui_reg_entry_t *)nc_cache_tbl_at(
                                NC_CACHE_TBL_UI_PAGES, UI_K_PAGE, (uint32_t)idx)
                          : NULL;
    }
    return (idx >= 0 && idx < s_n) ? &s_ent[idx] : NULL;
}

const nc_ui_reg_entry_t *nc_ui_registry_find(const char *id)
{
    if (id == NULL) {
        return NULL;
    }
    ui_ops_ensure();
    if (s_ui_ops_ok) {
        return (const nc_ui_reg_entry_t *)nc_cache_tbl_find(
            NC_CACHE_TBL_UI_PAGES, UI_K_PAGE, id);
    }
    return ui_find_internal(id);
}

bool nc_ui_registry_visible(const nc_ui_reg_entry_t *e)
{
    return e != NULL && e->valid && !e->hidden &&
           !(e->category[0] != '\0' && strcmp(e->category, "main") == 0);
}

int nc_ui_registry_categories(nc_ui_reg_cat_t *out, int cap)
{
    rebuild_categories();
    int n = 0;
    for (int i = 0; i < s_ncat && n < cap; i++) {
        if (s_cat[i].count > 0) {
            out[n++] = s_cat[i];
        }
    }
    // order 排序（stable）
    for (int i = 1; i < n; i++) {
        nc_ui_reg_cat_t key = out[i];
        int j = i - 1;
        while (j >= 0 && out[j].order > key.order) {
            out[j + 1] = out[j];
            j--;
        }
        out[j + 1] = key;
    }
    return n;
}

const nc_ui_reg_cat_t *nc_ui_registry_category(const char *id)
{
    if (id == NULL || id[0] == '\0') {
        return NULL;
    }
    for (int i = 0; i < s_ncat; i++) {
        if (strcmp(s_cat[i].id, id) == 0) {
            return &s_cat[i];
        }
    }
    return NULL;
}

const char *nc_ui_registry_category_title(const char *id)
{
    const nc_ui_reg_cat_t *c = nc_ui_registry_category(id);
    return (c != NULL) ? c->title : "分類";
}

void nc_ui_registry_set_category(const char *id)
{
    copy_s(s_filter, sizeof(s_filter), id);
    if (strcmp(s_filter, "main") == 0) {
        s_filter[0] = '\0';
    }
}

const char *nc_ui_registry_get_category(void) { return s_filter; }

int8_t nc_ui_registry_mode_on_end(void)
{
    return s_mode_on_end;
}

const char *nc_ui_registry_start_page(void)
{
    if (s_start[0] != '\0') {
        return s_start;
    }
    return nc_ui_start_page();
}

uint32_t nc_ui_registry_refresh_ms(void) { return s_refresh_ms; }
uint32_t nc_ui_registry_page_cache(void) { return s_page_cache; }
