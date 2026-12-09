// nc_ui_registry.c — page 自動登記（embedded＋FAT），同 ui.json 全域設定。
#include "nc_ui_registry.h"

#include <dirent.h>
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

static const char *TAG = "ui_reg";

#define UI_CFG_PATH   "/data/ui/ui.json"
#define UI_PAGES_DIR  "/data/ui/pages"
#define UI_REG_SCAN_MS 1000u
#define UI_PAGE_JSON_MAX (24u * 1024u)

static nc_ui_reg_entry_t s_ent[NC_UI_REG_MAX];
static int      s_n;
static nc_ui_reg_cat_t s_cat[NC_UI_CAT_MAX];
static int      s_ncat;
static char     s_start[NC_UI_REG_ID_MAX];
static char     s_filter[NC_UI_REG_ID_MAX];
static uint32_t s_refresh_ms = 16;
static uint32_t s_page_cache = 3;
static uint32_t s_gen = 1;
static uint32_t s_last_scan;
static bool     s_inited;

static void copy_s(char *dst, size_t cap, const char *src)
{
    if (dst == NULL || cap == 0) {
        return;
    }
    snprintf(dst, cap, "%s", (src != NULL) ? src : "");
}

static bool hidden_id(const char *id)
{
    return id != NULL && (strcmp(id, "launcher") == 0 || strcmp(id, "category") == 0);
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
    const cJSON *cat = cJSON_GetObjectItemCaseSensitive(meta, "category");
    const cJSON *order = cJSON_GetObjectItemCaseSensitive(meta, "order");
    copy_s(e->title, sizeof(e->title), cJSON_IsString(title) ? title->valuestring : id);
    copy_s(e->desc, sizeof(e->desc), cJSON_IsString(desc) ? desc->valuestring : "");
    copy_s(e->icon, sizeof(e->icon), cJSON_IsString(icon) ? icon->valuestring : "layout-dashboard");
    copy_s(e->category, sizeof(e->category), cJSON_IsString(cat) ? cat->valuestring : "system");
    e->order = cJSON_IsNumber(order) ? (uint16_t)order->valueint : 0;
    e->hidden = hidden_id(id);
    e->valid = true;
    e->fat = true;
    cJSON_Delete(root);
    return true;
}

static void load_ui_cfg(void)
{
    char *buf = read_alloc(UI_CFG_PATH, NULL);
    const char *src = "fat";
    if (buf == NULL) {
        const char *emb = nc_ui_global_json();
        const size_t el = strlen(emb);
        buf = (char *)malloc(el + 1);
        if (buf != NULL) {
            memcpy(buf, emb, el + 1);
        }
        src = "embed";
    }
    if (buf == NULL) {
        return;
    }
    cJSON *root = cJSON_Parse(buf);
    if (root == NULL && strcmp(src, "fat") == 0) {
        free(buf);
        const char *emb = nc_ui_global_json();
        const size_t el = strlen(emb);
        buf = (char *)malloc(el + 1);
        if (buf != NULL) {
            memcpy(buf, emb, el + 1);
        }
        src = "embed-fallback";
        if (buf != NULL) {
            root = cJSON_Parse(buf);
        }
    }
    if (root == NULL) {
        free(buf);
        ESP_LOGW(TAG, "ui.json 壞 → 用內建預設");
        return;
    }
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
            copy_s(s_start, sizeof(s_start), tmp);
        }
    }
    const cJSON *refresh = cJSON_GetObjectItemCaseSensitive(root, "refresh_ms");
    if (cJSON_IsNumber(refresh) && refresh->valueint >= 5 && refresh->valueint <= 1000) {
        s_refresh_ms = (uint32_t)refresh->valueint;
    }
    const cJSON *cache = cJSON_GetObjectItemCaseSensitive(root, "page_cache");
    if (cJSON_IsNumber(cache) && cache->valueint >= 0 && cache->valueint <= 8) {
        s_page_cache = (uint32_t)cache->valueint;
    }
    s_ncat = 0;
    const cJSON *cats = cJSON_GetObjectItemCaseSensitive(root, "categories");
    const cJSON *c = NULL;
    cJSON_ArrayForEach(c, cats) {
        if (s_ncat >= NC_UI_CAT_MAX || !cJSON_IsObject(c)) {
            break;
        }
        const cJSON *id = cJSON_GetObjectItemCaseSensitive(c, "id");
        if (!cJSON_IsString(id) || id->valuestring == NULL || id->valuestring[0] == '\0' ||
            strcmp(id->valuestring, "main") == 0) {
            continue;
        }
        nc_ui_reg_cat_t *d = &s_cat[s_ncat++];
        memset(d, 0, sizeof(*d));
        copy_s(d->id, sizeof(d->id), id->valuestring);
        const cJSON *title = cJSON_GetObjectItemCaseSensitive(c, "title");
        const cJSON *icon = cJSON_GetObjectItemCaseSensitive(c, "icon");
        const cJSON *order = cJSON_GetObjectItemCaseSensitive(c, "order");
        copy_s(d->title, sizeof(d->title), cJSON_IsString(title) ? title->valuestring : d->id);
        copy_s(d->icon, sizeof(d->icon), cJSON_IsString(icon) ? icon->valuestring : "layout-dashboard");
        d->order = cJSON_IsNumber(order) ? (uint16_t)order->valueint : 1000;
    }
    ESP_LOGI(TAG, "ui.json（%s）：start=%s、refresh=%u ms、categories=%d",
             src, s_start[0] ? s_start : "(default)", (unsigned)s_refresh_ms, s_ncat);
    cJSON_Delete(root);
    free(buf);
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
            // 壞檔：如果之前有 FAT override，移除（fallback embedded）。
            if (old != NULL && old->fat && old->mtime != 0) {
                old->fat = false;
                old->mtime = 0;
                old->size = 0;
                old->valid = false;   // 稍後由 embedded 補回（若存在）
                s_gen++;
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

void nc_ui_registry_init(void)
{
    if (s_inited) {
        return;
    }
    s_n = 0;
    s_ncat = 0;
    s_gen = 1;
    load_ui_cfg();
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
        copy_s(e->category, sizeof(e->category),
               em[i].category ? em[i].category : "system");
        e->order = em[i].order;
        e->hidden = hidden_id(em[i].id);
        e->valid = true;
    }
    scan_fat();
    rebuild_categories();
    s_last_scan = 0;
    s_inited = true;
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
    scan_fat();
    rebuild_categories();
    if (s_gen != gen0) {
        ESP_LOGI(TAG, "registry 更新：%d page(s)、%d category、gen=%u",
                 s_n, s_ncat, (unsigned)s_gen);
    }
}

uint32_t nc_ui_registry_gen(void) { return s_gen; }
int nc_ui_registry_count(void) { return s_n; }

const nc_ui_reg_entry_t *nc_ui_registry_at(int idx)
{
    return (idx >= 0 && idx < s_n) ? &s_ent[idx] : NULL;
}

const nc_ui_reg_entry_t *nc_ui_registry_find(const char *id)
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

const char *nc_ui_registry_start_page(void)
{
    if (s_start[0] != '\0') {
        return s_start;
    }
    return nc_ui_start_page();
}

uint32_t nc_ui_registry_refresh_ms(void) { return s_refresh_ms; }
uint32_t nc_ui_registry_page_cache(void) { return s_page_cache; }
