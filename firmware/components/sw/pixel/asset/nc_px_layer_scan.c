// nc_px_layer_scan.c — map／modes 目錄掃描、登記、排序；registry.json 讀取。
//
// 同 MP 的行為對齊：
//   · 檔名排序（qsort）→ 結果確定，唔靠檔案系統次序
//   · map：id／name 重複 → 跳過（保留第一個）
//   · mode：按 index 排序（冇 index 用 id）；id／name 重複 → 跳過
//   · 壞檔／讀唔到／過大 → rejected++，唔會令整張表失效
#include "nc_px_layer_scan.h"

#include "nc_px_asset.h"
#include "nc_px_name_dict.h"
#include "nc_px_layout.h"

#include <dirent.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "nc_cache_tbl.h"
#include "nc_cache_dict.h"

#if defined(ESP_PLATFORM)
#include "esp_heap_caps.h"
#endif

static const char *TAG = "px_layer";

#define SCAN_NAME_LEN 64
#define SCAN_PATH_LEN 256

static nc_px_map_tbl_t  s_maps;
static nc_px_mode_tbl_t s_modes;
static nc_px_show_t     s_show;

// map 的 group／sel 由檔案決定（可能 500 組 × 幾段），所以用一個 bump pool：
// 開機先數總數、一次過配，解析時只向前推。pool 是 BULK（讀一次、之後由 plan 編譯），
// 唔係熱路徑，所以放 PSRAM；HOT 的只有編譯後的 runs。
static nc_px_map_pool_t s_map_pool;
static nc_px_mode_entry_t *s_mode_pool;
static uint32_t            s_mode_pool_cap;

static void *map_pool_alloc_bytes(size_t n)
{
#if defined(ESP_PLATFORM)
    void *p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p != NULL) {
        return p;
    }
#endif
    return malloc(n);
}

static void map_pool_free(void)
{
    free(s_map_pool.group);
    free(s_map_pool.sel);
    memset(&s_map_pool, 0, sizeof(s_map_pool));
}

static bool map_pool_alloc(uint32_t ngroups, uint32_t nsels)
{
    map_pool_free();
    if (ngroups == 0) {
        return true;
    }
    if (nsels == 0) {
        nsels = 1;                     // parse 要求非 NULL（0 段都用不到）
    }
    s_map_pool.group = (nc_px_group_t *)map_pool_alloc_bytes(
        (size_t)ngroups * sizeof(nc_px_group_t));
    s_map_pool.sel = (nc_px_group_sel_t *)map_pool_alloc_bytes(
        (size_t)nsels * sizeof(nc_px_group_sel_t));
    if (s_map_pool.group == NULL || s_map_pool.sel == NULL) {
        map_pool_free();
        return false;
    }
    s_map_pool.cap_group = ngroups;
    s_map_pool.cap_sel = nsels;
    return true;
}

static bool ends_with(const char *s, const char *suffix)
{
    const size_t n = strlen(s);
    const size_t m = strlen(suffix);
    return n >= m && strcmp(s + (n - m), suffix) == 0;
}

static int cmp_name(const void *a, const void *b)
{
    return strcmp((const char *)a, (const char *)b);
}
// 掃目錄的 .json 檔名（動態；唔再固定 32 個）。回傳排序好的陣列，*out_n=數量。
static char (*scan_json_names(const char *dir, uint32_t *out_n))[SCAN_NAME_LEN]
{
    *out_n = 0;
    DIR *d = opendir(dir);
    if (d == NULL) {
        return NULL;
    }
    uint32_t n = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        const char *fn = e->d_name;
        if (fn[0] != '.' && strlen(fn) < SCAN_NAME_LEN && ends_with(fn, ".json")) {
            n++;
        }
    }
    rewinddir(d);
    char (*names)[SCAN_NAME_LEN] = NULL;
    if (n > 0) {
        names = malloc((size_t)n * sizeof(*names));
        if (names == NULL) {
            closedir(d);
            return NULL;
        }
        uint32_t k = 0;
        while ((e = readdir(d)) != NULL) {
            const char *fn = e->d_name;
            if (fn[0] == '.' || strlen(fn) >= SCAN_NAME_LEN || !ends_with(fn, ".json")) {
                continue;
            }
            memcpy(names[k++], fn, SCAN_NAME_LEN);
        }
        qsort(names, n, sizeof(*names), cmp_name);
        *out_n = n;
    }
    closedir(d);
    return names;
}


static int cmp_mode_index(const void *a, const void *b)
{
    const nc_px_mode_t *x = (const nc_px_mode_t *)a;
    const nc_px_mode_t *y = (const nc_px_mode_t *)b;
    const int ix = x->id;                  // index 未存：用 id 排序（同 MP 預設）
    const int iy = y->id;
    return (ix < iy) ? -1 : (ix > iy) ? 1 : 0;
}

// 讀檔入 malloc 緩衝：先問檔案大小，再配剛好（唔再固定 8 KB）。
// 上限 SCAN_FILE_MAX 只係擋壞檔；16×600 的 map／mode 可以幾十 KB。
static char *read_all(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    const long end = ftell(f);
    if (end <= 0) {
        fclose(f);
        return NULL;
    }
    // 唔再固定 256 KB：由檔案實際大小決定；唯一失敗原因係 malloc 冇記憶體。
    if (fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    char *buf = (char *)malloc((size_t)end);
    if (buf == NULL) {
        fclose(f);
        return NULL;
    }
    const size_t got = fread(buf, 1, (size_t)end, f);
    fclose(f);
    *len = got;
    return buf;
}

void nc_px_layer_clear(void)
{
// 字典亦要 reset：load_all 之後會由 names.ncst 重新載入（或重建）。
    nc_px_name_dict_global_reset();
    // ★ 效果表都要清：唔清就係「reload 之後仍然用舊效果」——
    //   nc_px_asset_scan() 會把同名效果當重複丟掉（log「撞名：…（保留第一個）」），
    //   結果改咗 effects.json 之後要 reboot 才生效，刪走的效果亦仍然留在 RAM。
    nc_px_asset_clear();
    free(s_maps.item);
    free(s_modes.item);
    memset(&s_maps, 0, sizeof(s_maps));
    memset(&s_modes, 0, sizeof(s_modes));
    nc_px_show_free(&s_show);
    memset(&s_show, 0, sizeof(s_show));
    map_pool_free();
    free(s_mode_pool);
    s_mode_pool = NULL;
    s_mode_pool_cap = 0;
}

esp_err_t nc_px_map_scan(const char *dir)
{
    if (dir == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    DIR *d = opendir(dir);
    if (d == NULL) {
        ESP_LOGW(TAG, "掃唔到 %s（當作冇 mapping）", dir);
        return ESP_ERR_NOT_FOUND;
    }
    closedir(d);
    uint32_t n = 0;
    char (*names)[SCAN_NAME_LEN] = scan_json_names(dir, &n);
    if (n == 0) {
        free(names);
        return ESP_OK;
    }

    // 表由檔案數決定；上限只剩 RAM。
    free(s_maps.item);
    s_maps.item = (nc_px_map_t *)map_pool_alloc_bytes((size_t)n * sizeof(*s_maps.item));
    s_maps.cap = (s_maps.item != NULL) ? n : 0;
    s_maps.n = 0;
    s_maps.rejected = 0;
    if (s_maps.item == NULL) {
        ESP_LOGW(TAG, "map 表配置失敗（%u 檔）", (unsigned)n);
        free(names);
        return ESP_ERR_NO_MEM;
    }

    // ── pass 1：數容量（group／sel 由檔案決定，唔用固定陣列）──
    uint32_t need_group = 0;
    uint32_t need_sel = 0;
    for (uint32_t i = 0; i < n; i++) {
        char path[SCAN_PATH_LEN];
        const int w = snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        if (w < 0 || (size_t)w >= sizeof(path)) {
            continue;                       // pass 2 會記 rejected
        }
        size_t len = 0;
        char *txt = read_all(path, &len);
        if (txt == NULL) {
            continue;
        }
        uint32_t g = 0;
        uint32_t sl = 0;
        if (nc_px_map_count(txt, len, &g, &sl) == ESP_OK) {
            need_group += g;
            need_sel += sl;
        }
        free(txt);
    }
    if (need_group > 0 && !map_pool_alloc(need_group, need_sel)) {
        ESP_LOGW(TAG, "map pool 配置失敗（groups=%u sels=%u）→ 冇 mapping",
                 (unsigned)need_group, (unsigned)need_sel);
        s_maps.rejected++;
        return ESP_ERR_NO_MEM;
    }

    // ── pass 2：解析＋登記 ──
    for (uint32_t i = 0; i < n; i++) {
        char path[SCAN_PATH_LEN];
        const int w = snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        if (w < 0 || (size_t)w >= sizeof(path)) {
            s_maps.rejected++;
            continue;
        }
        size_t len = 0;
        char *txt = read_all(path, &len);
        if (txt == NULL) {
            ESP_LOGW(TAG, "%s：讀唔到／過大", path);
            s_maps.rejected++;
            continue;
        }
        // 解析結果 m 只係小 header（groups／sels 指入 s_map_pool），放棧安全。
        nc_px_map_t m;
        const esp_err_t r = nc_px_map_parse(txt, len, &s_map_pool, &m);
        free(txt);
        if (r != ESP_OK) {
            ESP_LOGW(TAG, "%s：解析失敗（%s）", path, esp_err_to_name(r));
            s_maps.rejected++;
            continue;
        }
        if (m.ngroups == 0 || m.name_id == NC_PX_NAME_DICT_BAD_ID) {
            ESP_LOGW(TAG, "%s：冇 groups／name，跳過", path);
            s_maps.rejected++;
            continue;
        }
        bool dup = false;
        for (uint32_t k = 0; k < s_maps.n; k++) {
            if (s_maps.item[k].id == m.id || s_maps.item[k].name_id == m.name_id) {
                dup = true;
            }
        }
        if (dup) {
            ESP_LOGW(TAG, "mapping 重複（id=%u name=%s）— 跳過", (unsigned)m.id,
                     nc_px_name_dict_global_str(m.name_id));
            s_maps.rejected++;
            continue;
        }
        if (s_maps.n >= s_maps.cap) {
            s_maps.rejected++;
            continue;
        }
        s_maps.item[s_maps.n++] = m;
        ESP_LOGI(TAG, "mapping %u（%s）：%u group(s)", (unsigned)m.id,
                 nc_px_name_dict_global_str(m.name_id), (unsigned)m.ngroups);
    }
    free(names);
    return ESP_OK;
}

esp_err_t nc_px_mode_scan(const char *dir)
{
    if (dir == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    DIR *d = opendir(dir);
    if (d == NULL) {
        ESP_LOGW(TAG, "掃唔到 %s（當作冇 mode）", dir);
        return ESP_ERR_NOT_FOUND;
    }
    closedir(d);
    uint32_t n = 0;
    char (*names)[SCAN_NAME_LEN] = scan_json_names(dir, &n);
    if (n == 0) {
        free(names);
        return ESP_OK;
    }

    // 表由檔案數決定；上限只剩 RAM。
    free(s_modes.item);
    s_modes.item = (nc_px_mode_t *)map_pool_alloc_bytes((size_t)n * sizeof(*s_modes.item));
    s_modes.cap = (s_modes.item != NULL) ? n : 0;
    s_modes.n = 0;
    s_modes.rejected = 0;
    if (s_modes.item == NULL) {
        ESP_LOGW(TAG, "mode 表配置失敗（%u 檔）", (unsigned)n);
        free(names);
        return ESP_ERR_NO_MEM;
    }

    // ── pass 1：數 mode 條目（容量由檔案決定）──
    uint32_t need = 0;
    for (uint32_t i = 0; i < n; i++) {
        char path[SCAN_PATH_LEN];
        const int w = snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        if (w < 0 || (size_t)w >= SCAN_PATH_LEN) {
            continue;
        }
        size_t len = 0;
        char *txt = read_all(path, &len);
        if (txt == NULL) {
            continue;
        }
        uint32_t ne = 0;
        if (nc_px_mode_count(txt, len, &ne) == ESP_OK) {
            need += ne;
        }
        free(txt);
    }
    if (need > s_mode_pool_cap) {
        free(s_mode_pool);
        s_mode_pool = (nc_px_mode_entry_t *)map_pool_alloc_bytes(
            (size_t)need * sizeof(nc_px_mode_entry_t));
        if (s_mode_pool == NULL) {
            ESP_LOGW(TAG, "mode pool 配置失敗（%u 條目）", (unsigned)need);
            s_modes.rejected++;
            return ESP_ERR_NO_MEM;
        }
        s_mode_pool_cap = need;
    }
    uint32_t used = 0;

    // ── pass 2：解析＋登記（每個 mode 用 pool 的一段）──
    for (uint32_t i = 0; i < n; i++) {
        char path[SCAN_PATH_LEN];
        const int w = snprintf(path, sizeof(path), "%s/%s", dir, names[i]);
        if (w < 0 || (size_t)w >= SCAN_PATH_LEN) {
            s_modes.rejected++;
            continue;
        }
        size_t len = 0;
        char *txt = read_all(path, &len);
        if (txt == NULL) {
            ESP_LOGW(TAG, "%s：讀唔到／過大", path);
            s_modes.rejected++;
            continue;
        }
        nc_px_mode_t m;
        const esp_err_t r = nc_px_mode_parse(txt, len, s_mode_pool + used,
                                             s_mode_pool_cap - used, &m);
        free(txt);
        if (r != ESP_OK) {
            ESP_LOGW(TAG, "%s：解析失敗（%s）", path, esp_err_to_name(r));
            s_modes.rejected++;
            continue;
        }
        if (m.nentry == 0 || m.name_id == NC_PX_NAME_DICT_BAD_ID) {
            if (m.npixel_tracks > 0 || m.nvideo_tracks > 0 || m.naudio_tracks > 0) {
                ESP_LOGW(TAG, "%s：只有 media tracks（pixel=%u video=%u audio=%u），"
                              "playback runtime 未接 → 跳過", path,
                         (unsigned)m.npixel_tracks, (unsigned)m.nvideo_tracks,
                         (unsigned)m.naudio_tracks);
            } else {
                ESP_LOGW(TAG, "%s：冇有效委派項／name，跳過", path);
            }
            s_modes.rejected++;
            continue;
        }
        // 2026-12-31：tracks parser 已落地，但 pixel stream／video／audio 的
        // runtime 消費端未接。呢段時間 fail-closed，避免 load 完之後只係播 map、
        // 靜靜漏掉寫喺 mode JSON 的 media tracks。接好 runtime 之後再移除。
        if (m.npixel_tracks > 0 || m.nvideo_tracks > 0 || m.naudio_tracks > 0) {
            ESP_LOGW(TAG, "%s：media tracks 已 parse（pixel=%u video=%u audio=%u），"
                          "playback runtime 未接 → 跳過", path,
                     (unsigned)m.npixel_tracks, (unsigned)m.nvideo_tracks,
                     (unsigned)m.naudio_tracks);
            s_modes.rejected++;
            continue;
        }
        bool dup = false;
        for (uint32_t k = 0; k < s_modes.n; k++) {
            if (s_modes.item[k].id == m.id || s_modes.item[k].name_id == m.name_id) {
                dup = true;
            }
        }
        if (dup) {
            ESP_LOGW(TAG, "mode 重複（id=%u name=%s）— 跳過", (unsigned)m.id,
                     nc_px_name_dict_global_str(m.name_id));
            s_modes.rejected++;
            continue;
        }
        if (s_modes.n >= s_modes.cap) {
            s_modes.rejected++;
            continue;
        }
        s_modes.item[s_modes.n++] = m;
        used += m.nentry;
        ESP_LOGI(TAG, "mode %u（%s）：%u 項", (unsigned)m.id,
                 nc_px_name_dict_global_str(m.name_id), (unsigned)m.nentry);
    }
    free(names);
    qsort(s_modes.item, s_modes.n, sizeof(s_modes.item[0]), cmp_mode_index);
    return ESP_OK;
}

esp_err_t nc_px_show_load(const char *path)
{
    if (path == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t len = 0;
    char *txt = read_all(path, &len);
    if (txt == NULL) {
        ESP_LOGW(TAG, "%s：讀唔到／過大（當作冇播放清單）", path);
        return ESP_ERR_NOT_FOUND;
    }
    const esp_err_t r = nc_px_show_parse(txt, len, &s_show);
    free(txt);
    if (r != ESP_OK) {
        ESP_LOGW(TAG, "%s：解析失敗（%s）", path, esp_err_to_name(r));
        return r;
    }
    ESP_LOGI(TAG, "registry：auto_play=%d list=%u hold=%u ms",
             s_show.auto_play ? 1 : 0, (unsigned)s_show.nlist,
             (unsigned)s_show.hold_ms);
    return ESP_OK;
}

static bool join_path(char *out, size_t cap, const char *a, const char *b)
{
    const size_t la = (a != NULL) ? strlen(a) : 0;
    const size_t lb = (b != NULL) ? strlen(b) : 0;
    if (la + 1u + lb + 1u > cap) {
        return false;
    }
    memcpy(out, a, la);
    out[la] = '/';
    memcpy(out + la + 1u, b, lb + 1u);
    return true;
}

// 字典壞檔重建（ID 可能重排）時清走 layout cache，避免舊 name_id 對錯。
// Option A：dictionary 的 LAYOUT／MODE entries（payload = layout_<mode_id:04x>.ncst）
// 一齊清；另外掃走任何 layout_*.ncst（含舊未補零名）＋舊 <8hex>.ncc／*.layout。
#if defined(ESP_PLATFORM)
static void drop_layout_cache(void)
{
    if (nc_cache_dict_ready()) {
        while (nc_cache_dict_count_kind(NC_CACHE_KIND_LAYOUT) > 0) {
            const nc_cache_dict_entry_t *e =
                nc_cache_dict_at_kind(NC_CACHE_KIND_LAYOUT, 0);
            if (e == NULL || !nc_cache_dict_remove(NC_CACHE_KIND_LAYOUT, e->id, true)) {
                break;
            }
        }
        while (nc_cache_dict_count_kind(NC_CACHE_KIND_MODE) > 0) {
            const nc_cache_dict_entry_t *e =
                nc_cache_dict_at_kind(NC_CACHE_KIND_MODE, 0);
            if (e == NULL || !nc_cache_dict_remove(NC_CACHE_KIND_MODE, e->id, false)) {
                break;
            }
        }
    }
    char cdir[SCAN_PATH_LEN];
    (void)snprintf(cdir, sizeof(cdir), "%s", NC_CACHE_ROOT);
    DIR *d = opendir(cdir);
    if (d == NULL) {
        return;
    }
    struct dirent *de;
    uint32_t removed = 0;
    while ((de = readdir(d)) != NULL) {
        const char *fn = de->d_name;
        const size_t nl = strlen(fn);
        const size_t ol = sizeof(NC_PX_CACHE_OLD_LAYOUT) - 1;
        const bool legacy = (nl > ol && strcmp(fn + nl - ol, NC_PX_CACHE_OLD_LAYOUT) == 0);
        const bool layout_like = (nl > 12u && strncmp(fn, "layout_", 7) == 0 &&
                                  strcmp(fn + nl - 5, ".ncst") == 0);
        if (!legacy && !layout_like && !nc_px_layout_cache_file_key(fn, NULL)) {
            continue;
        }
        char path[SCAN_PATH_LEN];
        if (join_path(path, sizeof(path), cdir, fn) && unlink(path) == 0) {
            nc_cache_tbl_forget_file(path);   // manifest DEL
            removed++;
        }
    }
    closedir(d);
    if (removed > 0) {
        ESP_LOGW(TAG, "字典重建：清走 %u 個 layout cache", (unsigned)removed);
    }
}
#endif

static void names_load(const char *base)
{
#if defined(ESP_PLATFORM)
    (void)base;
    char cdir[SCAN_PATH_LEN];
    (void)snprintf(cdir, sizeof(cdir), "%s", NC_CACHE_ROOT);
    (void)mkdir(cdir, 0777);
    char path[SCAN_PATH_LEN];
    if (!join_path(path, sizeof(path), cdir, NC_PX_CACHE_NAMES)) {
        return;
    }
    const esp_err_t e = nc_px_name_dict_load(nc_px_name_dict_global(), path);
    if (e != ESP_OK) {
        if (e == ESP_ERR_INVALID_STATE) {
            // 壞格式：名表／ID 已唔可信 → 連 layout cache 一齊清，避免舊 name_id 對錯。
            ESP_LOGW(TAG, "names cache 壞檔 → 重建字典＋清舊 layout");
            nc_px_name_dict_global_reset();
            drop_layout_cache();
        } else {
            // NO_MEM／IO（例如開檔失敗）：字典照重建，但唔好因一次 I/O 失敗清光
            // 全部 layout。真係內容／ID 變咗 → assets_hash 會變 → key 唔夾，
            // 舊檔由 cleanup 清；內容冇變就仲可以安全重用。
            if (e == ESP_ERR_NOT_FOUND) {
                ESP_LOGI(TAG, "names cache 未有 → 由四層重建字典（保留 layout cache）");
            } else {
                ESP_LOGW(TAG, "names cache 讀唔到（%s）→ 重建字典（保留 layout cache）",
                         esp_err_to_name(e));
            }
            nc_px_name_dict_global_reset();
        }
    } else {
        (void)nc_cache_dict_touch(NC_CACHE_KIND_NAME_DICT, 0,
                                  (uint32_t)nc_px_name_dict_count(nc_px_name_dict_global()),
                                  NC_PX_NAMES_VER_HINT, NC_CACHE_TBL_VALID, 0);
    }
    // 舊 names.ncd／names.ncc：migration 清走，並通知 manifest DEL。
    {
        char oldp[SCAN_PATH_LEN];
        if (join_path(oldp, sizeof(oldp), cdir, NC_PX_CACHE_OLD_NAMES)) {
            if (unlink(oldp) == 0) {
                nc_cache_tbl_forget_file(oldp);
            }
        }
        if (join_path(oldp, sizeof(oldp), cdir, NC_PX_CACHE_OLD_NAMES_NCC)) {
            if (unlink(oldp) == 0) {
                nc_cache_tbl_forget_file(oldp);
            }
        }
    }
#else
    (void)base;
#endif
}

static void names_save(const char *base)
{
#if defined(ESP_PLATFORM)
    nc_px_name_dict_t *d = nc_px_name_dict_global();
    if (!nc_px_name_dict_dirty(d)) {
        return;
    }
    char cdir[SCAN_PATH_LEN];
    (void)snprintf(cdir, sizeof(cdir), "%s", NC_CACHE_ROOT);
    (void)mkdir(cdir, 0777);
    char path[SCAN_PATH_LEN];
    if (!join_path(path, sizeof(path), cdir, NC_PX_CACHE_NAMES)) {
        return;
    }
    if (nc_px_name_dict_save(d, path) != ESP_OK) {
        ESP_LOGW(TAG, "names cache 儲存失敗（%s）", path);
    } else {
        nc_cache_tbl_note_file("/cache/names.ncst");  // 自動入 NCMANIF
        (void)nc_cache_dict_touch(NC_CACHE_KIND_NAME_DICT, 0,
                                  (uint32_t)nc_px_name_dict_count(d),
                                  NC_PX_NAMES_VER_HINT, NC_CACHE_TBL_VALID, 0);
    }
#else
    (void)base;
#endif
}

// 舊 cache 曾住 pixel/cache；搬去 /data/cache 後只留一個 cache 根。
// 呢個 helper 清走舊 dir 的檔案（全部都係 cache，可重建），然後 rmdir。
static void cleanup_legacy_pixel_cache(const char *base)
{
    char cdir[128];
    if (!join_path(cdir, sizeof(cdir), base, "cache")) {
        return;
    }
    DIR *d = opendir(cdir);
    if (d == NULL) {
        return;
    }
    struct dirent *de;
    uint32_t removed = 0;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') {
            continue;
        }
        char path[192];
        if (join_path(path, sizeof(path), cdir, de->d_name) && unlink(path) == 0) {
            nc_cache_tbl_forget_file(path);   // manifest DEL（舊路徑唔好留 ghost）
            removed++;
        }
    }
    closedir(d);
    (void)rmdir(cdir);
    if (removed > 0) {
        ESP_LOGW(TAG, "舊 pixel/cache：清走 %u 個 cache 檔（已搬去 %s）",
                 (unsigned)removed, NC_CACHE_ROOT);
    }
}

// ── 統一狀態管理器：pixel 查詢入口全部經 cache_tbl 嘅 lookup ops ──
// （owner＝pixel_paint；實際寫入者係 paint 任務下面呼叫嘅 load_all）
enum {
    PXK_MODE_TBL = 0,
    PXK_MAP_TBL,
    PXK_SHOW,
    PXK_MODE_REF,
    PXK_MODE_ID,
    PXK_MAP_REF,
    PXK_MAP_ID,
    PXK_MODE_AT,
    PXK_MAP_AT,
    PXK_MODE_COUNT,
    PXK_MAP_COUNT,
};

static bool ref_is_number(const char *ref, uint16_t id)
{
    if (ref == NULL || ref[0] == '\0') {
        return false;
    }
    for (const char *p = ref; *p != '\0'; p++) {
        if (*p < '0' || *p > '9') {
            return false;
        }
    }
    return (uint16_t)atoi(ref) == id;
}

static const nc_px_map_t *map_find_id_internal(uint32_t name_id)
{
    for (uint32_t i = 0; i < s_maps.n; i++) {
        if (s_maps.item[i].name_id == name_id) {
            return &s_maps.item[i];
        }
    }
    return NULL;
}

static const nc_px_mode_t *mode_find_id_internal(uint32_t name_id)
{
    for (uint32_t i = 0; i < s_modes.n; i++) {
        if (s_modes.item[i].name_id == name_id) {
            return &s_modes.item[i];
        }
    }
    return NULL;
}

static const nc_px_map_t *map_find_ref_internal(const char *ref)
{
    if (ref == NULL) {
        return NULL;
    }
    const uint32_t id = nc_px_name_dict_find(nc_px_name_dict_global(), ref, strlen(ref));
    const nc_px_map_t *m = map_find_id_internal(id);
    if (m != NULL) {
        return m;
    }
    for (uint32_t i = 0; i < s_maps.n; i++) {
        if (ref_is_number(ref, s_maps.item[i].id)) {
            return &s_maps.item[i];
        }
    }
    return NULL;
}

static const nc_px_mode_t *mode_find_ref_internal(const char *ref)
{
    if (ref == NULL) {
        return NULL;
    }
    const uint32_t id = nc_px_name_dict_find(nc_px_name_dict_global(), ref, strlen(ref));
    const nc_px_mode_t *m = mode_find_id_internal(id);
    if (m != NULL) {
        return m;
    }
    for (uint32_t i = 0; i < s_modes.n; i++) {
        if (ref_is_number(ref, s_modes.item[i].id)) {
            return &s_modes.item[i];
        }
    }
    return NULL;
}

static const void *px_ops_find(uint32_t kind, const char *q, void *ctx)
{
    (void)ctx;
    switch (kind) {
    case PXK_MODE_TBL: return &s_modes;
    case PXK_MAP_TBL:  return &s_maps;
    case PXK_SHOW:     return &s_show;
    case PXK_MODE_REF: return mode_find_ref_internal(q);
    case PXK_MAP_REF:  return map_find_ref_internal(q);
    case PXK_MODE_ID:  return (q != NULL) ? mode_find_id_internal((uint32_t)strtoul(q, NULL, 10)) : NULL;
    case PXK_MAP_ID:   return (q != NULL) ? map_find_id_internal((uint32_t)strtoul(q, NULL, 10)) : NULL;
    default: return NULL;
    }
}

static const void *px_ops_at(uint32_t kind, uint32_t i, void *ctx)
{
    (void)ctx;
    if (kind == PXK_MODE_AT) return (i < s_modes.n) ? &s_modes.item[i] : NULL;
    if (kind == PXK_MAP_AT)  return (i < s_maps.n) ? &s_maps.item[i] : NULL;
    return NULL;
}

static uint32_t px_ops_count(uint32_t kind, void *ctx)
{
    (void)ctx;
    if (kind == PXK_MODE_COUNT) return s_modes.n;
    if (kind == PXK_MAP_COUNT)  return s_maps.n;
    return 0;
}

static nc_cache_tbl_lookup_t s_px_ops;
static bool s_px_ops_ok;

static void px_ops_ensure(void)
{
    if (s_px_ops_ok) {
        return;
    }
    s_px_ops.find = px_ops_find;
    s_px_ops.at = px_ops_at;
    s_px_ops.count = px_ops_count;
    s_px_ops.ctx = NULL;
    s_px_ops_ok = nc_cache_tbl_set_lookup(NC_CACHE_TBL_PX_ASSETS,
                                          NC_CACHE_TBL_OWNER_PIXEL_PAINT, &s_px_ops);
}

static uint32_t px_tables_key(void)
{
    uint32_t h = 2166136261u;
#define PX_FP(v) do { h ^= (uint32_t)(v); h *= 16777619u; } while (0)
    PX_FP(s_maps.n);
    for (uint32_t i = 0; i < s_maps.n; i++) {
        PX_FP(s_maps.item[i].id);
        PX_FP(s_maps.item[i].name_id);
        PX_FP(s_maps.item[i].hash);
    }
    PX_FP(s_modes.n);
    for (uint32_t i = 0; i < s_modes.n; i++) {
        PX_FP(s_modes.item[i].id);
        PX_FP(s_modes.item[i].name_id);
        PX_FP(s_modes.item[i].hash);
    }
    PX_FP(s_show.nlist);
    for (uint32_t i = 0; i < s_show.nlist; i++) {
        PX_FP(s_show.list_ids[i]);
    }
    PX_FP(nc_px_asset_count());
#undef PX_FP
    return h ? h : 1u;
}

esp_err_t nc_px_layer_load_all(const char *base)
{
    if (base == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    px_ops_ensure();
    nc_px_layer_clear();
    names_load(base);
    char path[SCAN_PATH_LEN];

    (void)snprintf(path, sizeof(path), "%s/effects", base);
    const esp_err_t ee = nc_px_asset_scan(path);
    if (ee != ESP_OK) {
        ESP_LOGW(TAG, "effects 掃唔到：%s", path);
    }
    (void)snprintf(path, sizeof(path), "%s/map", base);
    if (nc_px_map_scan(path) != ESP_OK) {
        ESP_LOGW(TAG, "map 掃唔到：%s", path);
    }
    (void)snprintf(path, sizeof(path), "%s/modes", base);
    if (nc_px_mode_scan(path) != ESP_OK) {
        ESP_LOGW(TAG, "modes 掃唔到：%s", path);
    }
    (void)snprintf(path, sizeof(path), "%s/registry.json", base);
    if (nc_px_show_load(path) != ESP_OK) {
        ESP_LOGW(TAG, "registry 讀唔到：%s", path);
    }
    ESP_LOGI(TAG, "pixel 樹：effects=%d maps=%u modes=%u list=%u",
             nc_px_asset_count(), (unsigned)s_maps.n, (unsigned)s_modes.n,
             (unsigned)s_show.nlist);
    names_save(base);
    cleanup_legacy_pixel_cache(base);

    const bool ok = (nc_px_asset_count() > 0);
    const uint32_t key = ok ? px_tables_key() : 0u;
    /* 由 state manager 記帳：px_assets＋px_names；派生 slot（mode_catalog／layout）
     * 由 owner 自己 publish／mark_stale。 */
    (void)nc_cache_tbl_publish(NC_CACHE_TBL_PX_ASSETS, NC_CACHE_TBL_OWNER_PIXEL_PAINT,
                               ok ? NC_CACHE_TBL_VALID : NC_CACHE_TBL_DEFAULT,
                               key, 0, 0, (size_t)nc_px_asset_count());
    nc_px_name_dict_t *nd = nc_px_name_dict_global();
    (void)nc_cache_tbl_publish(NC_CACHE_TBL_PX_NAMES, NC_CACHE_TBL_OWNER_PIXEL_PAINT,
                               ok ? NC_CACHE_TBL_VALID : NC_CACHE_TBL_DEFAULT,
                               key, 0, 0,
                               ok && nd != NULL ? (size_t)nc_px_name_dict_count(nd) : 0u);
    return ok ? ESP_OK : ESP_ERR_NOT_FOUND;
}

const nc_px_map_tbl_t *nc_px_map_table(void)
{
    px_ops_ensure();
    const void *p = nc_cache_tbl_find(NC_CACHE_TBL_PX_ASSETS, PXK_MAP_TBL, "");
    return (p != NULL) ? (const nc_px_map_tbl_t *)p : &s_maps;
}

const nc_px_mode_tbl_t *nc_px_mode_table(void)
{
    px_ops_ensure();
    const void *p = nc_cache_tbl_find(NC_CACHE_TBL_PX_ASSETS, PXK_MODE_TBL, "");
    return (p != NULL) ? (const nc_px_mode_tbl_t *)p : &s_modes;
}

const nc_px_show_t *nc_px_show(void)
{
    px_ops_ensure();
    const void *p = nc_cache_tbl_find(NC_CACHE_TBL_PX_ASSETS, PXK_SHOW, "");
    return (p != NULL) ? (const nc_px_show_t *)p : &s_show;
}

const nc_px_map_t *nc_px_map_find_id(uint32_t name_id)
{
    px_ops_ensure();
    char q[16];
    snprintf(q, sizeof(q), "%u", (unsigned)name_id);
    const void *p = nc_cache_tbl_find(NC_CACHE_TBL_PX_ASSETS, PXK_MAP_ID, q);
    if (p != NULL || s_px_ops_ok) {
        return (const nc_px_map_t *)p;
    }
    return map_find_id_internal(name_id);
}

const nc_px_mode_t *nc_px_mode_find_id(uint32_t name_id)
{
    px_ops_ensure();
    char q[16];
    snprintf(q, sizeof(q), "%u", (unsigned)name_id);
    const void *p = nc_cache_tbl_find(NC_CACHE_TBL_PX_ASSETS, PXK_MODE_ID, q);
    if (p != NULL || s_px_ops_ok) {
        return (const nc_px_mode_t *)p;
    }
    return mode_find_id_internal(name_id);
}

const nc_px_map_t *nc_px_map_find(const char *ref)
{
    if (ref == NULL) {
        return NULL;
    }
    px_ops_ensure();
    const void *p = nc_cache_tbl_find(NC_CACHE_TBL_PX_ASSETS, PXK_MAP_REF, ref);
    if (p != NULL || s_px_ops_ok) {
        return (const nc_px_map_t *)p;
    }
    return map_find_ref_internal(ref);
}

const nc_px_mode_t *nc_px_mode_find(const char *ref)
{
    if (ref == NULL) {
        return NULL;
    }
    px_ops_ensure();
    const void *p = nc_cache_tbl_find(NC_CACHE_TBL_PX_ASSETS, PXK_MODE_REF, ref);
    if (p != NULL || s_px_ops_ok) {
        return (const nc_px_mode_t *)p;
    }
    return mode_find_ref_internal(ref);
}
