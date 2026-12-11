// 模式目錄實作（語義見 include/nc_mode_catalog.h）。
#include "nc_mode_catalog.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "cJSON.h"
#include "esp_log.h"
#include "esp_timer.h"

static const char *TAG = "modecat";

// 目錄檔位置。host test 用 -DNC_MODE_PATH="…" 覆寫（測試唔可以寫真 /data）；
// firmware 唔會定義，照用下面預設。
#ifndef NC_MODE_PATH
#define NC_MODE_PATH      "/data/cache/modes.ncst"
#endif
#define NC_MODE_TMP       NC_MODE_PATH ".tmp"
#define NC_MODE_BAK       NC_MODE_PATH ".bak"
#define NC_MODE_HDR       20
#define NC_MODE_VER       3        // ver 3：record 多 maxF（模式配置）；ver 2 有 steps；ver 1 得 id+名
#define NC_MODE_VER_V2    2
#define NC_MODE_VER_V1    1

static const uint8_t k_magic[8] = {'N', 'C', 'M', 'O', 'D', 'E', 'S', 0};

static nc_mode_ent_t s_ent[NC_MODE_CAT_MAX];
static uint32_t      s_n;
static uint8_t       s_src = NC_MODE_SRC_NONE;
static bool          s_dirty;
static bool          s_loaded;
static uint32_t      s_gen;            // 內容版本（每次寫入 +1）
static int64_t       s_last_save_us;      // 節流：對上一次成功落盤
#ifndef NC_MODE_DIR
#define NC_MODE_DIR    "/data/pixel/modes"
#endif
#define MODE_DIR       NC_MODE_DIR
#define MODE_SCAN_MS   2000

// ── CRC32（同 Python zlib.crc32 一致）────────────────────────────
static uint32_t crc32_update(uint32_t crc, const void *data, size_t n)
{
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < n; i++) {
        crc ^= p[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(crc & 1u)));
        }
    }
    return crc;
}

static uint32_t crc32_of(const void *data, size_t n)
{
    return ~crc32_update(0xFFFFFFFFu, data, n);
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

static void ensure_cache_dir(void)
{
    if (mkdir("/data/cache", 0777) != 0 && errno != EEXIST) {
        ESP_LOGW(TAG, "建 /data/cache 失敗（errno=%d）", errno);
    }
}

static size_t rec_bytes(void)
{
    size_t n = 0;
    for (uint32_t i = 0; i < s_n; i++) {
        const size_t l = strlen(s_ent[i].name);
        n += 2 + 2 + 4 + 1 + (l > NC_MODE_NAME_MAX ? NC_MODE_NAME_MAX : l);
    }
    return n;
}

static esp_err_t save_now(void)
{
    if (!s_dirty) {
        return ESP_OK;
    }
    ensure_cache_dir();
    const size_t rn = rec_bytes();
    const size_t total = NC_MODE_HDR + rn;
    uint8_t *buf = malloc(total);
    if (buf == NULL) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(buf, k_magic, sizeof k_magic);
    wr_u16(buf + 8, NC_MODE_VER);
    buf[10] = s_src;
    buf[11] = 0;
    wr_u32(buf + 12, s_n);
    size_t off = NC_MODE_HDR;
    for (uint32_t i = 0; i < s_n; i++) {
        size_t l = strlen(s_ent[i].name);
        if (l > NC_MODE_NAME_MAX) {
            l = NC_MODE_NAME_MAX;
        }
        wr_u16(buf + off, s_ent[i].id);
        wr_u16(buf + off + 2, s_ent[i].maxF);
        wr_u32(buf + off + 4, s_ent[i].steps);
        buf[off + 8] = (uint8_t)l;
        memcpy(buf + off + 9, s_ent[i].name, l);
        off += 9 + l;
    }
    wr_u32(buf + 16, crc32_of(buf + NC_MODE_HDR, rn));

    FILE *f = fopen(NC_MODE_TMP, "wb");
    if (f == NULL) {
        free(buf);
        ESP_LOGW(TAG, "開唔到 %s", NC_MODE_TMP);
        return ESP_FAIL;
    }
    bool ok = (fwrite(buf, 1, total, f) == total) && (fflush(f) == 0) &&
              (fsync(fileno(f)) == 0) && (fclose(f) == 0);
    if (!ok) {
        (void)remove(NC_MODE_TMP);
        free(buf);
        ESP_LOGW(TAG, "寫 %s 失敗", NC_MODE_TMP);
        return ESP_FAIL;
    }
    (void)remove(NC_MODE_BAK);
    (void)rename(NC_MODE_PATH, NC_MODE_BAK);   // last-known-good（有舊檔先會成功）
    // FatFS 的 f_rename 唔會覆蓋已存在的目標：主檔若仍存在（例如上面 rename
    // 因某些原因冇搬走），先 remove 再 rename，否則會靜靜失敗、檔案消失。
    esp_err_t mv = (rename(NC_MODE_TMP, NC_MODE_PATH) == 0) ? ESP_OK : ESP_FAIL;
    if (mv != ESP_OK) {
        (void)remove(NC_MODE_PATH);
        mv = (rename(NC_MODE_TMP, NC_MODE_PATH) == 0) ? ESP_OK : ESP_FAIL;
    }
    if (mv != ESP_OK) {
        // 最後手段：非原子直接寫（寧願有一份，也不要消失）。
        FILE *f2 = fopen(NC_MODE_PATH, "wb");
        if (f2 != NULL) {
            const bool ok2 = (fwrite(buf, 1, total, f2) == total) &&
                             (fflush(f2) == 0) && (fsync(fileno(f2)) == 0) &&
                             (fclose(f2) == 0);
            if (ok2) {
                mv = ESP_OK;
                ESP_LOGW(TAG, "rename 失敗 → 已用直接寫補回 %s", NC_MODE_PATH);
            }
        }
    }
    (void)remove(NC_MODE_TMP);
    free(buf);
    if (mv != ESP_OK) {
        ESP_LOGW(TAG, "寫 %s 失敗（rename＋直接寫都唔得）", NC_MODE_PATH);
        return ESP_FAIL;
    }
    s_dirty = false;
    s_last_save_us = esp_timer_get_time();
    ESP_LOGI(TAG, "目錄已存：source=%u、%u 筆、%u B", (unsigned)s_src,
             (unsigned)s_n, (unsigned)total);
    return ESP_OK;
}

esp_err_t nc_mode_catalog_flush(bool force)
{
    if (!s_dirty) {
        return ESP_OK;
    }
    if (!force) {
        const int64_t now = esp_timer_get_time();
        if (s_last_save_us != 0 && (now - s_last_save_us) < 2000000) {
            return ESP_OK;                 // 節流：最多 2 s 一次
        }
    }
    return save_now();
}

// ── /pixel/modes/*.json：開機＋每 2 秒的 local watcher ──────────────
// 為什麼唔等 pixel 任務：CP-F 冇 pixel 任務，但 UI 仍然要見到本機 mode 檔。
// 呢個掃描只讀 metadata（id/name/maxF/index），唔需要 effects／map；steps
// 先用 maxF 暫代，真正 pixel 掃描成功後會用實際 steps 覆蓋。
#ifndef NC_MODE_NO_LOCAL_SCAN
static uint32_t s_mode_fp;
static int64_t  s_mode_scan_us;
typedef struct {
    uint16_t id;
    uint16_t maxF;
    uint32_t steps;
    int      index;
    char     name[NC_MODE_NAME_MAX + 1];
} local_mode_t;

static local_mode_t s_local_mode[NC_MODE_CAT_MAX];

static uint32_t mode_dir_fingerprint(void)
{
    DIR *d = opendir(MODE_DIR);
    if (d == NULL) {
        return 0;
    }
    uint32_t h = 2166136261u;
    uint32_t count = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        const size_t nl = strlen(de->d_name);
        if (nl < 6 || strcasecmp(de->d_name + nl - 5, ".json") != 0) {
            continue;
        }
        char path[160];
        const int w = snprintf(path, sizeof path, "%s/%s", MODE_DIR, de->d_name);
        if (w < 0 || (size_t)w >= sizeof path) {
            continue;
        }
        struct stat st;
        if (stat(path, &st) != 0) {
            continue;
        }
        for (size_t i = 0; i < nl; i++) {
            h ^= (uint8_t)de->d_name[i];
            h *= 16777619u;
        }
        h ^= (uint32_t)st.st_size;
        h *= 16777619u;
        h ^= (uint32_t)st.st_mtime;
        h *= 16777619u;
        count++;
    }
    closedir(d);
    h ^= count;
    return (h != 0) ? h : 1u;
}

static void local_modes_sort(local_mode_t *a, uint32_t n)
{
    for (uint32_t i = 1; i < n; i++) {
        local_mode_t v = a[i];
        uint32_t j = i;
        while (j > 0 && (a[j - 1].index > v.index ||
                         (a[j - 1].index == v.index && a[j - 1].id > v.id))) {
            a[j] = a[j - 1];
            j--;
        }
        a[j] = v;
    }
}

static bool read_text(const char *path, char **out, size_t *out_len)
{
    *out = NULL;
    *out_len = 0;
    struct stat st;
    if (stat(path, &st) != 0 || st.st_size <= 0 || st.st_size > 16384) {
        return false;
    }
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return false;
    }
    char *buf = malloc((size_t)st.st_size + 1);
    if (buf == NULL) {
        fclose(f);
        return false;
    }
    const size_t got = fread(buf, 1, (size_t)st.st_size, f);
    fclose(f);
    if (got != (size_t)st.st_size) {
        free(buf);
        return false;
    }
    buf[got] = '\0';
    *out = buf;
    *out_len = got;
    return true;
}

static uint32_t scan_local_modes(void)
{
    DIR *d = opendir(MODE_DIR);
    if (d == NULL) {
        return 0;
    }
    uint32_t n = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && n < NC_MODE_CAT_MAX) {
        const size_t nl = strlen(de->d_name);
        if (nl < 6 || strcasecmp(de->d_name + nl - 5, ".json") != 0) {
            continue;
        }
        char path[160];
        const int w = snprintf(path, sizeof path, "%s/%s", MODE_DIR, de->d_name);
        if (w < 0 || (size_t)w >= sizeof path) {
            continue;
        }
        char *txt = NULL;
        size_t len = 0;
        if (!read_text(path, &txt, &len)) {
            continue;
        }
        cJSON *root = cJSON_ParseWithLength(txt, len);
        free(txt);
        if (!cJSON_IsObject(root)) {
            cJSON_Delete(root);
            continue;
        }
        const cJSON *jid = cJSON_GetObjectItemCaseSensitive(root, "id");
        const cJSON *jname = cJSON_GetObjectItemCaseSensitive(root, "name");
        const cJSON *jmaxf = cJSON_GetObjectItemCaseSensitive(root, "maxF");
        const cJSON *jindex = cJSON_GetObjectItemCaseSensitive(root, "index");
        if (!cJSON_IsNumber(jid)) {
            cJSON_Delete(root);
            continue;
        }
        const int raw_id = jid->valueint;
        if (raw_id <= 0 || raw_id > 255) {
            cJSON_Delete(root);
            continue;
        }
        bool dup = false;
        for (uint32_t i = 0; i < n; i++) {
            if (s_local_mode[i].id == (uint16_t)(0x0100 | raw_id)) {
                dup = true;
                break;
            }
        }
        if (dup) {
            cJSON_Delete(root);
            continue;
        }
        local_mode_t *m = &s_local_mode[n];
        memset(m, 0, sizeof(*m));
        m->id = (uint16_t)(0x0100 | raw_id);
        m->maxF = cJSON_IsNumber(jmaxf) ? (uint16_t)jmaxf->valueint : 0;
        m->steps = m->maxF;                  // 冇 effects 時先用 maxF 暫代
        m->index = cJSON_IsNumber(jindex) ? jindex->valueint : raw_id;
        if (cJSON_IsString(jname) && jname->valuestring != NULL) {
            snprintf(m->name, sizeof m->name, "%s", jname->valuestring);
        } else {
            snprintf(m->name, sizeof m->name, "%.*s",
                     (int)(nl - 5), de->d_name);
        }
        cJSON_Delete(root);
        n++;
    }
    closedir(d);
    return n;
}

static void local_modes_scan(bool force)
{
    const uint32_t fp = mode_dir_fingerprint();
    if (!force && fp == s_mode_fp) {
        return;
    }
    s_mode_fp = fp;
    const uint32_t n = scan_local_modes();
    if (n > 0) {
        local_modes_sort(s_local_mode, n);
        static nc_mode_ent_t list[NC_MODE_CAT_MAX];
        for (uint32_t i = 0; i < n; i++) {
            list[i].id = s_local_mode[i].id;
            list[i].maxF = s_local_mode[i].maxF;
            list[i].steps = s_local_mode[i].steps;
            snprintf(list[i].name, sizeof list[i].name, "%s", s_local_mode[i].name);
        }
        const esp_err_t e = nc_mode_catalog_set_local(list, n);
        ESP_LOGI(TAG, "local modes → 目錄：%u 筆（%s）", (unsigned)n,
                 esp_err_to_name(e));
    } else if (s_src == NC_MODE_SRC_LOCAL) {
        // 之前係 local，現在檔案冇了 → 清空並令 source=NONE；
        // 咁 remote feed 可以再次寫入（唔好被「local 空目錄」鎖死）。
        const esp_err_t e = nc_mode_catalog_clear();
        ESP_LOGI(TAG, "local modes 已清空（source=none，%s）", esp_err_to_name(e));
    }
}

#endif  // NC_MODE_NO_LOCAL_SCAN

void nc_mode_catalog_tick(void)
{
    (void)nc_mode_catalog_flush(false);
#ifndef NC_MODE_NO_LOCAL_SCAN
    if (!s_loaded) {
        return;
    }
    const int64_t now = esp_timer_get_time();
    if (s_mode_scan_us != 0 &&
        (now - s_mode_scan_us) < (int64_t)MODE_SCAN_MS * 1000) {
        return;
    }
    s_mode_scan_us = now;
    local_modes_scan(false);
#endif
}

static esp_err_t load_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        (void)fclose(f);
        return ESP_FAIL;
    }
    const long sz = ftell(f);
    if (sz < NC_MODE_HDR || sz > 64 * 1024) {
        (void)fclose(f);
        return ESP_ERR_INVALID_SIZE;
    }
    rewind(f);
    uint8_t *buf = malloc((size_t)sz);
    if (buf == NULL) {
        (void)fclose(f);
        return ESP_ERR_NO_MEM;
    }
    const size_t got = fread(buf, 1, (size_t)sz, f);
    (void)fclose(f);
    const uint16_t ver = rd_u16(buf + 8);
    if (got != (size_t)sz || memcmp(buf, k_magic, sizeof k_magic) != 0 ||
        (ver < NC_MODE_VER_V1 || ver > NC_MODE_VER)) {
        free(buf);
        return ESP_ERR_INVALID_STATE;
    }
    const uint32_t count = rd_u32(buf + 12);
    const size_t rn = (size_t)sz - NC_MODE_HDR;
    if (count > NC_MODE_CAT_MAX || rd_u32(buf + 16) != crc32_of(buf + NC_MODE_HDR, rn)) {
        free(buf);
        return ESP_ERR_INVALID_CRC;
    }
    uint32_t i = 0;
    size_t off = NC_MODE_HDR;
    while (i < count) {
        if (off + 3 > (size_t)sz) {
            free(buf);
            return ESP_ERR_INVALID_SIZE;
        }
        const uint16_t id = rd_u16(buf + off);
        uint32_t steps = 0;
        uint16_t maxf = 0;
        size_t name_off;
        size_t l;
        if (ver >= NC_MODE_VER) {
            if (off + 9 > (size_t)sz) {
                free(buf);
                return ESP_ERR_INVALID_SIZE;
            }
            maxf = rd_u16(buf + off + 2);
            steps = rd_u32(buf + off + 4);
            l = buf[off + 8];
            name_off = off + 9;
        } else if (ver == NC_MODE_VER_V2) {
            if (off + 7 > (size_t)sz) {
                free(buf);
                return ESP_ERR_INVALID_SIZE;
            }
            steps = rd_u32(buf + off + 2);
            l = buf[off + 6];
            name_off = off + 7;
        } else {
            l = buf[off + 2];          // ver 1：id u16 | len u8 | name
            name_off = off + 3;
        }
        if (l > NC_MODE_NAME_MAX || name_off + l > (size_t)sz) {
            free(buf);
            return ESP_ERR_INVALID_SIZE;
        }
        s_ent[i].id = id;
        s_ent[i].steps = steps;
        s_ent[i].maxF = maxf;
        memcpy(s_ent[i].name, buf + name_off, l);
        s_ent[i].name[l] = '\0';
        off = name_off + l;
        i++;
    }
    s_n = i;
    s_src = buf[10];
    if (ver < NC_MODE_VER) {
        s_dirty = true;                // 下次 tick 用 ver 3 重寫（舊檔缺 maxF）
    }
    free(buf);
    return ESP_OK;
}

esp_err_t nc_mode_catalog_boot(void)
{
    if (s_loaded) {
        return ESP_OK;
    }
    s_loaded = true;
    s_n = 0;
    s_src = NC_MODE_SRC_NONE;
    s_dirty = false;
    esp_err_t e = load_file(NC_MODE_PATH);
    if (e != ESP_OK) {
        e = load_file(NC_MODE_BAK);        // 主檔壞／唔見 → 試 .bak
        if (e == ESP_OK) {
            ESP_LOGW(TAG, "目錄主檔唔得 → 由 .bak 復原（%u 筆）", (unsigned)s_n);
            s_dirty = true;                // 下次 tick 寫返主檔
        }
    }
    if (e == ESP_ERR_NOT_FOUND) {
        ESP_LOGI(TAG, "未有目錄（%s）→ 空（等 local／remote 寫入）", NC_MODE_PATH);
    } else if (e != ESP_OK) {
        ESP_LOGW(TAG, "目錄解唔到（%s）→ 當空", esp_err_to_name(e));
        s_n = 0;
        s_src = NC_MODE_SRC_NONE;
    } else {
        ESP_LOGI(TAG, "目錄：source=%u、%u 筆", (unsigned)s_src, (unsigned)s_n);
    }
    // 開機標準掃描：本機 /pixel/modes/*.json 有檔就係 local（最後寫入者勝）；
    // 冇檔就保留 cache（remote feed 仍然有效）。host 測試可用
    // -DNC_MODE_NO_LOCAL_SCAN 關掉，專注 cache 語義。
#ifndef NC_MODE_NO_LOCAL_SCAN
    local_modes_scan(true);
    s_mode_scan_us = esp_timer_get_time();
#endif
    return ESP_OK;
}

uint32_t nc_mode_catalog_gen(void)
{
    return s_gen;
}

esp_err_t nc_mode_catalog_reload(void)
{
    s_gen++;
    s_loaded = false;
    s_n = 0;
    s_src = NC_MODE_SRC_NONE;
    s_dirty = false;
    return nc_mode_catalog_boot();
}

uint8_t nc_mode_catalog_source(void)
{
    return s_src;
}

uint32_t nc_mode_catalog_count(void)
{
    return s_n;
}

const nc_mode_ent_t *nc_mode_catalog_at(uint32_t i)
{
    return (i < s_n) ? &s_ent[i] : NULL;
}

const nc_mode_ent_t *nc_mode_catalog_find(uint16_t id)
{
    for (uint32_t i = 0; i < s_n; i++) {
        if (s_ent[i].id == id) {
            return &s_ent[i];
        }
    }
    return NULL;
}

esp_err_t nc_mode_catalog_set_local(const nc_mode_ent_t *list, uint32_t n)
{
    if (n > NC_MODE_CAT_MAX || (n > 0 && list == NULL)) {
        return ESP_ERR_INVALID_ARG;
    }
    for (uint32_t i = 0; i < n; i++) {
        s_ent[i] = list[i];
        s_ent[i].name[NC_MODE_NAME_MAX] = '\0';
    }
    s_n = n;
    s_src = NC_MODE_SRC_LOCAL;
    s_dirty = true;
    s_gen++;
    return save_now();                     // 整份覆蓋：立即落盤
}

esp_err_t nc_mode_catalog_set_remote_ids(const uint16_t *ids, uint32_t n)
{
    if (n > NC_MODE_CAT_MAX || (n > 0 && ids == NULL)) {
        return ESP_ERR_INVALID_ARG;
    }
    // 舊專案語義：整份替換、按 id 排序、名先留空（等 0x3107 補）。
    uint32_t k = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint16_t v = ids[i];
        if (v == 0) {
            continue;
        }
        uint32_t j = k;
        while (j > 0 && s_ent[j - 1].id > v) {
            s_ent[j] = s_ent[j - 1];
            j--;
        }
        s_ent[j].id = v;
        s_ent[j].steps = 0;                // remote 清單冇步數（等 0x3108 total_ms 補）
        s_ent[j].maxF = 0;                 // remote 協議冇 maxF（如實 0）
        s_ent[j].name[0] = '\0';
        k++;
    }
    s_n = k;
    s_src = NC_MODE_SRC_REMOTE;
    s_dirty = true;
    s_gen++;
    return save_now();
}

void nc_mode_catalog_fill_known(nc_mode_ent_t *list, uint32_t n)
{
    if (list == NULL) {
        return;
    }
    // 「0 = 未知」：remote 協議（0x3101／0x3107）本身冇 maxF，steps 要對方
    // 報咗 0x3108 才有。整份覆寫之前先用目錄已經知道的欄位補返，
    // 唔好因為一次查詢失敗（或者對方唔知行幾步）就把本機掃描的結果清成 0
    // ——0x3107 之後答 total_ms 就會變 0（用家 2026-12-08 指出）。
    for (uint32_t i = 0; i < n; i++) {
        const nc_mode_ent_t *o = nc_mode_catalog_find(list[i].id);
        if (o == NULL) {
            continue;
        }
        if (list[i].steps == 0) {
            list[i].steps = o->steps;
        }
        if (list[i].maxF == 0) {
            list[i].maxF = o->maxF;
        }
        if (list[i].name[0] == '\0') {
            snprintf(list[i].name, sizeof list[i].name, "%s", o->name);
        }
    }
}

esp_err_t nc_mode_catalog_set_remote(const nc_mode_ent_t *list, uint32_t n)
{
    if (n > NC_MODE_CAT_MAX || (n > 0 && list == NULL)) {
        return ESP_ERR_INVALID_ARG;
    }
    // 整份換（按 id 升序；同名／同步數一齊入，唔會出現「先清空再補」的中間態）。
    uint32_t k = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (list[i].id == 0) {
            continue;
        }
        uint32_t j = k;
        while (j > 0 && s_ent[j - 1].id > list[i].id) {
            s_ent[j] = s_ent[j - 1];
            j--;
        }
        s_ent[j] = list[i];
        s_ent[j].name[NC_MODE_NAME_MAX] = '\0';
        k++;
    }
    s_n = k;
    s_src = NC_MODE_SRC_REMOTE;
    s_dirty = true;
    s_gen++;
    return save_now();                     // 一次落盤
}

esp_err_t nc_mode_catalog_set_remote_name(uint16_t id, const char *name, uint32_t steps)
{
    if (name == NULL) {
        name = "";
    }
    nc_mode_ent_t *e = NULL;
    for (uint32_t i = 0; i < s_n; i++) {
        if (s_ent[i].id == id) {
            e = &s_ent[i];
            break;
        }
    }
    if (e == NULL) {
        // 清單未有都照記（避免細節遺失），按 id 插入
        if (s_n >= NC_MODE_CAT_MAX) {
            return ESP_ERR_INVALID_SIZE;
        }
        uint32_t j = s_n;
        while (j > 0 && s_ent[j - 1].id > id) {
            s_ent[j] = s_ent[j - 1];
            j--;
        }
        e = &s_ent[j];
        e->id = id;
        e->steps = 0;
        e->maxF = 0;
        s_n++;
    }
    if (steps > 0) {
        e->steps = steps;                  // 對方有報長度才覆蓋（0 = 未知，唔好清走）
    }
    snprintf(e->name, sizeof(e->name), "%s", name);
    if (s_src == NC_MODE_SRC_NONE) {
        s_src = NC_MODE_SRC_REMOTE;        // 有細節即係有遠端來源
    }
    s_dirty = true;
    s_gen++;
    return nc_mode_catalog_flush(false);   // 節流；最後一筆由 tick 補
}

esp_err_t nc_mode_catalog_clear(void)
{
    s_n = 0;
    s_src = NC_MODE_SRC_NONE;
    s_dirty = true;
    return save_now();
}
