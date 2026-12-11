// State manager 的 FAT resource 索引（Phase 1）。
//
// 設計邊界：
//   · 只 index metadata（path／kind／size／mtime）；
//   · 唔讀內容、唔 hash、唔 parse、唔存 parsed object／handle；
//   · /data/cache 係 derived cache，唔當 resource 掃；
//   · JSON 由 domain parse；.nce／.nct 由 effect／task manager load。
#include "nc_state_files.h"

#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "statefiles";

#define SCAN_INTERVAL_US (2000 * 1000)

#ifndef NC_STATE_FILES_PREFIX
#define NC_STATE_FILES_PREFIX "/data"
#endif

typedef struct {
    char *path;
    bool  recursive;
} root_t;

static const root_t k_roots[] = {
    { NC_STATE_FILES_PREFIX "/config",        false },
    { NC_STATE_FILES_PREFIX "/ui",            false },
    { NC_STATE_FILES_PREFIX "/ui/pages",      false },
    { NC_STATE_FILES_PREFIX "/ui/fonts",      false },
    { NC_STATE_FILES_PREFIX "/pixel",         false },
    { NC_STATE_FILES_PREFIX "/pixel/effects", false },
    { NC_STATE_FILES_PREFIX "/pixel/map",     false },
    { NC_STATE_FILES_PREFIX "/pixel/modes",   false },
    { NC_STATE_FILES_PREFIX "/tasks",         false },
};

static nc_state_file_t s_files[NC_STATE_FILE_MAX];
static bool            s_seen[NC_STATE_FILE_MAX];
static size_t          s_count;
static uint32_t        s_gen = 1;
static int64_t         s_last_scan_us;
static bool            s_booted;

static bool skip_name(const char *name)
{
    if (name == NULL || name[0] == '\0' || name[0] == '.') {
        return true;
    }
    const size_t n = strlen(name);
    static const char *const bad[] = { ".tmp", ".part", ".bak", ".swp" };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        const size_t bl = strlen(bad[i]);
        if (n > bl && strcasecmp(name + n - bl, bad[i]) == 0) {
            return true;
        }
    }
    return false;
}

static uint8_t kind_of(const char *name)
{
    const size_t n = strlen(name);
    if (n >= 5 && strcasecmp(name + n - 5, ".json") == 0) return NC_STATE_FILE_JSON;
    if (n >= 4 && strcasecmp(name + n - 4, ".nce") == 0)  return NC_STATE_FILE_NCE;
    if (n >= 4 && strcasecmp(name + n - 4, ".nct") == 0)  return NC_STATE_FILE_NCT;
    if (n >= 4 && strcasecmp(name + n - 4, ".bin") == 0)  return NC_STATE_FILE_BIN;
    return NC_STATE_FILE_OTHER;
}

static int find_path(const char *path)
{
    for (size_t i = 0; i < s_count; i++) {
        if (strcmp(s_files[i].path, path) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static void mark_seen(const char *path, const struct stat *st)
{
    if (path == NULL || st == NULL) {
        return;
    }
    int idx = find_path(path);
    bool changed = false;
    if (idx < 0) {
        if (s_count >= NC_STATE_FILE_MAX) {
            return;
        }
        idx = (int)s_count++;
        memset(&s_files[idx], 0, sizeof(s_files[idx]));
        snprintf(s_files[idx].path, sizeof(s_files[idx].path), "%s", path);
        changed = true;
    }
    s_seen[idx] = true;
    const uint8_t kind = kind_of(path);
    if (s_files[idx].size != (uint32_t)st->st_size ||
        s_files[idx].mtime != (uint32_t)st->st_mtime ||
        s_files[idx].kind != kind) {
        changed = true;
    }
    s_files[idx].size = (uint32_t)st->st_size;
    s_files[idx].mtime = (uint32_t)st->st_mtime;
    s_files[idx].kind = kind;
    if (changed) {
        s_gen++;
    }
}

static void scan_file(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
        return;
    }
    mark_seen(path, &st);
}

static void scan_root(const root_t *r)
{
    DIR *d = opendir(r->path);
    if (d == NULL) {
        return;
    }
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (skip_name(de->d_name)) {
            continue;
        }
        char path[NC_STATE_FILE_PATH_MAX];
        const int w = snprintf(path, sizeof(path), "%s/%s", r->path, de->d_name);
        if (w < 0 || (size_t)w >= sizeof(path)) {
            continue;
        }
        struct stat st;
        if (stat(path, &st) != 0) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            continue;   // 每個子目錄都係獨立 root，避免 recursive 重複
        }
        if (S_ISREG(st.st_mode)) {
            mark_seen(path, &st);
        }
    }
    closedir(d);
}

static void rescan(void)
{
    memset(s_seen, 0, sizeof(s_seen));
    const uint32_t gen_before = s_gen;
    for (size_t i = 0; i < sizeof(k_roots) / sizeof(k_roots[0]); i++) {
        scan_root(&k_roots[i]);
    }
    // 明確的單檔 root（目前只有 registry.json；root 掃描會跳過 dir）
    scan_file(NC_STATE_FILES_PREFIX "/pixel/registry.json");

    // 移除今次掃描未見的 entry
    size_t out = 0;
    for (size_t i = 0; i < s_count; i++) {
        if (!s_seen[i]) {
            s_gen++;
            continue;
        }
        if (out != i) {
            s_files[out] = s_files[i];
        }
        out++;
    }
    s_count = out;

    if (s_gen != gen_before) {
        size_t n_json = 0, n_nce = 0, n_nct = 0, n_bin = 0, n_other = 0;
        for (size_t i = 0; i < s_count; i++) {
            switch (s_files[i].kind) {
            case NC_STATE_FILE_JSON: n_json++; break;
            case NC_STATE_FILE_NCE:  n_nce++;  break;
            case NC_STATE_FILE_NCT:  n_nct++;  break;
            case NC_STATE_FILE_BIN:  n_bin++;  break;
            default:                 n_other++; break;
            }
        }
        ESP_LOGI(TAG, "state files: %u（json=%u nce=%u nct=%u bin=%u other=%u）gen=%u",
                 (unsigned)s_count, (unsigned)n_json, (unsigned)n_nce,
                 (unsigned)n_nct, (unsigned)n_bin, (unsigned)n_other,
                 (unsigned)s_gen);
    }
}

esp_err_t nc_state_files_boot(void)
{
    if (s_booted) {
        return ESP_OK;
    }
    s_booted = true;
    s_count = 0;
    s_gen++;
    rescan();
    s_last_scan_us = esp_timer_get_time();
    return ESP_OK;
}

void nc_state_files_tick(void)
{
    if (!s_booted) {
        return;
    }
    const int64_t now = esp_timer_get_time();
    if (s_last_scan_us != 0 &&
        (now - s_last_scan_us) < SCAN_INTERVAL_US) {
        return;
    }
    s_last_scan_us = now;
    rescan();
}

uint32_t nc_state_files_gen(void)
{
    return s_gen;
}

size_t nc_state_files_count(void)
{
    return s_count;
}

const nc_state_file_t *nc_state_files_at(size_t i)
{
    return (i < s_count) ? &s_files[i] : NULL;
}

const nc_state_file_t *nc_state_files_find(const char *path)
{
    if (path == NULL) {
        return NULL;
    }
    const int i = find_path(path);
    return (i >= 0) ? &s_files[i] : NULL;
}

size_t nc_state_files_count_kind(nc_state_file_kind_t kind)
{
    size_t n = 0;
    for (size_t i = 0; i < s_count; i++) {
        if (s_files[i].kind == (uint8_t)kind) {
            n++;
        }
    }
    return n;
}

const char *nc_state_files_kind_name(nc_state_file_kind_t kind)
{
    switch (kind) {
    case NC_STATE_FILE_JSON: return "json";
    case NC_STATE_FILE_NCE:  return "nce";
    case NC_STATE_FILE_NCT:  return "nct";
    case NC_STATE_FILE_BIN:  return "bin";
    default:                 return "other";
    }
}

esp_err_t nc_state_files_notify(const char *path)
{
    if (!s_booted) {
        s_booted = true;
    }
    if (path == NULL) {
        rescan();
        s_last_scan_us = esp_timer_get_time();
        return ESP_OK;
    }
    struct stat st;
    const int idx = find_path(path);
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
        if (idx >= 0) {
            for (size_t i = (size_t)idx; i + 1 < s_count; i++) {
                s_files[i] = s_files[i + 1];
            }
            s_count--;
            s_gen++;
        }
        return ESP_OK;
    }
    mark_seen(path, &st);
    s_last_scan_us = esp_timer_get_time();
    return ESP_OK;
}
