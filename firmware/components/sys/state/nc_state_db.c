// NCSTORE 實作：一個檔案、一堆自描述記錄、原子覆寫。
//
// RAM 表示：每筆記錄自己 malloc 一份 value（字串／bytes 直接存），
// 因為 DB 細（≤32 筆、每個 ≤96 B）而且寫入好少（用家改 WiFi／模式），
// 唔值得為佢做 arena 或者長駐大緩衝。
#include "nc_state_db.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>        // mkdir／stat（遷移舊路徑用）
#include <unistd.h>          // fsync／fileno（ESP-IDF VFS 同 host 都有）

#include "esp_heap_caps.h"
#include "esp_log.h"

#include "nc_state_blob.h"

static const char *TAG = "ncstore";

typedef struct {
    uint32_t key;
    uint8_t  type;
    uint16_t len;
    void    *val;            // malloc'd（len 可以係 0：唔配）
    uint32_t u;              // UINT／BOOL 的快取（唔用 val 都讀得到）
} db_rec_t;

static db_rec_t s_rec[NC_DB_MAX_RECS];
static uint16_t s_n;
static bool     s_loaded;
static bool     s_dirty;
static uint32_t s_gen;
static char     s_path[64] = NC_DB_PATH;
static bool     s_from_bak;      // 今次 load 係由 .bak 救返嚟（flush 要保護好備份）

static void free_all(void)
{
    for (uint16_t i = 0; i < s_n; i++) {
        if (s_rec[i].val != NULL) {
            heap_caps_free(s_rec[i].val);
            s_rec[i].val = NULL;
        }
    }
    s_n = 0;
}

static db_rec_t *find(uint32_t key)
{
    for (uint16_t i = 0; i < s_n; i++) {
        if (s_rec[i].key == key) {
            return &s_rec[i];
        }
    }
    return NULL;
}

// decode callback：copy 一份 value 入 RAM 表。
static esp_err_t on_rec(void *ud, const nc_state_rec_t *r)
{
    (void)ud;
    if (s_n >= NC_DB_MAX_RECS) {
        return ESP_ERR_INVALID_SIZE;
    }
    db_rec_t *e = &s_rec[s_n];
    memset(e, 0, sizeof(*e));
    e->key = r->key;
    e->type = r->type;
    switch (r->type) {
    case NC_STATE_T_UINT:
    case NC_STATE_T_BOOL:
        e->u = r->u;
        break;
    case NC_STATE_T_SINT:
        e->u = (uint32_t)r->i;
        break;
    case NC_STATE_T_BYTES: {
        const uint16_t n = r->bytes_len;
        if (n > NC_DB_VAL_MAX || (n > 0 && r->bytes == NULL)) {
            return ESP_ERR_INVALID_SIZE;
        }
        if (n > 0) {
            void *p = heap_caps_malloc(n, MALLOC_CAP_8BIT);
            if (p == NULL) {
                return ESP_ERR_NO_MEM;
            }
            memcpy(p, r->bytes, n);
            e->val = p;
        }
        e->len = n;
        break;
    }
    default:
        return ESP_OK;             // 未知 type：跳過（向前兼容）
    }
    s_n++;
    return ESP_OK;
}

// /data/cache 可能未存在（空目錄唔會入 FAT 映像）→ 寫入前自己建一層。
static void ensure_parent_dir(const char *path)
{
    const char *slash = strrchr(path, '/');
    if (slash == NULL || slash == path) {
        return;
    }
    char dir[96];
    const size_t n = (size_t)(slash - path);
    if (n == 0 || n >= sizeof(dir)) {
        return;
    }
    memcpy(dir, path, n);
    dir[n] = '\0';
    if (mkdir(dir, 0777) != 0 && errno != EEXIST) {
        ESP_LOGW(TAG, "NCSTORE：建目錄失敗 %s（errno=%d）", dir, errno);
    }
}

// 一次性遷移（2026-12-07 用家定案：機器累積一律放 cache）：
//   舊 /data/config/store.ncst → 新 /data/cache/store.ncst。
// 只在「新路徑未有檔、舊路徑有」時做，用 rename（唔 copy、唔留兩份）。
// 回傳「今次要讀邊個檔」：正常係新路徑；rename 失敗就照讀舊檔（唔可以冇咗憑證）。
static const char *migrate_legacy(const char *path)
{
    if (strcmp(path, NC_DB_PATH) != 0) {
        return path;                 // 測試／自訂 path 唔搬
    }
    struct stat st;
    if (stat(NC_DB_PATH, &st) == 0) {
        return path;                 // 已經在新位
    }
    if (stat(NC_DB_PATH_LEGACY, &st) != 0) {
        return path;                 // 全新機：兩邊都冇
    }
    ensure_parent_dir(NC_DB_PATH);
    if (rename(NC_DB_PATH_LEGACY, NC_DB_PATH) != 0) {
        ESP_LOGW(TAG, "NCSTORE：搬 %s → %s 失敗（errno=%d）→ 今次照讀舊檔",
                 NC_DB_PATH_LEGACY, NC_DB_PATH, errno);
        return NC_DB_PATH_LEGACY;
    }
    char bak_new[96];
    char bak_old[96];
    (void)snprintf(bak_new, sizeof(bak_new), "%s.bak", NC_DB_PATH);
    (void)snprintf(bak_old, sizeof(bak_old), "%s.bak", NC_DB_PATH_LEGACY);
    (void)rename(bak_old, bak_new);  // 舊備份有就一齊搬
    ESP_LOGW(TAG, "NCSTORE：已由 %s 搬到 %s（config 只放人改的 JSON）",
             NC_DB_PATH_LEGACY, NC_DB_PATH);
    return path;
}

// 讀一個檔入 RAM 表：ESP_OK＝成功；ESP_ERR_NOT_FOUND＝冇檔；其他＝壞／讀唔到。
// 唔會改 s_path（s_path 永遠係主檔）。
static esp_err_t load_file(const char *path)
{
    free_all();
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        (void)fclose(f);
        return ESP_FAIL;
    }
    const long sz = ftell(f);
    if (sz <= 0 || (unsigned long)sz > NC_DB_FILE_MAX) {
        (void)fclose(f);
        ESP_LOGW(TAG, "NCSTORE：%s 大小 %ld 唔合理 → 當唔可用", path, sz);
        return ESP_ERR_INVALID_SIZE;
    }
    rewind(f);
    uint8_t *buf = (uint8_t *)heap_caps_malloc((size_t)sz, MALLOC_CAP_8BIT);
    if (buf == NULL) {
        (void)fclose(f);
        return ESP_ERR_NO_MEM;
    }
    const size_t got = fread(buf, 1, (size_t)sz, f);
    (void)fclose(f);
    if (got != (size_t)sz) {
        heap_caps_free(buf);
        return ESP_FAIL;
    }

    nc_state_info_t info;
    const esp_err_t e = nc_state_blob_decode_as(NC_MAGIC_STORE, buf, got, on_rec,
                                                NULL, &info);
    heap_caps_free(buf);
    if (e != ESP_OK) {
        free_all();
        return e;
    }
    s_gen = info.flags;      // flags 存 generation（見 flush）
    return ESP_OK;
}

// 讀入 DB（缺檔 → 空 DB，仍然 ESP_OK）。
// 主檔壞／唔見 → 試 `.bak`（last-known-good）；救得返就記住 s_from_bak，
// 下次 flush 唔可以再用壞主檔去蓋走好備份。
esp_err_t nc_db_load(const char *path)
{
    if (path == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    free_all();
    s_dirty = false;
    s_gen = 0;
    s_from_bak = false;
    (void)snprintf(s_path, sizeof(s_path), "%s", path);
    s_loaded = true;

    const char *read_path = migrate_legacy(path);
    const esp_err_t e = load_file(read_path);
    if (e == ESP_OK) {
        ESP_LOGI(TAG, "NCSTORE：%s 讀到 %u 筆、gen=%u", read_path, (unsigned)s_n,
                 (unsigned)s_gen);
        return ESP_OK;
    }

    // 主檔唔可用：再試 .bak。唔會寫任何東西（覆寫要等真係有 API 改資料）。
    char bak[96];
    (void)snprintf(bak, sizeof(bak), "%s.bak", read_path);
    const esp_err_t be = load_file(bak);
    if (be == ESP_OK) {
        s_from_bak = true;
        ESP_LOGW(TAG, "NCSTORE：主檔 %s 唔可用（%s）→ 由 %s 復原 %u 筆、gen=%u",
                 path, esp_err_to_name(e), bak, (unsigned)s_n, (unsigned)s_gen);
        return ESP_OK;
    }
    if (e == ESP_ERR_NOT_FOUND && be == ESP_ERR_NOT_FOUND) {
        ESP_LOGI(TAG, "NCSTORE：未有 %s → 空 DB（第一次寫入時建立）", path);
        return ESP_OK;
    }
    free_all();
    ESP_LOGW(TAG, "NCSTORE：%s 解唔到（%s；.bak 亦唔得）→ 當空 DB；"
             "**唔會覆寫原檔**，直到有 API 真正改資料", path, esp_err_to_name(e));
    return (e != ESP_ERR_NOT_FOUND) ? e : be;
}

const char *nc_db_path(void)
{
    return s_path;
}

bool nc_db_ready(void)
{
    return s_loaded;
}

bool nc_db_dirty(void)
{
    return s_dirty;
}

uint32_t nc_db_count(void)
{
    return s_n;
}

uint32_t nc_db_generation(void)
{
    return s_gen;
}

bool nc_db_get(uint32_t key, void *out, size_t cap, uint16_t *out_len)
{
    const db_rec_t *e = find(key);
    if (e == NULL) {
        return false;
    }
    if (out_len != NULL) {
        *out_len = e->len;
    }
    if (out == NULL) {
        return true;
    }
    if (e->len > cap) {
        return false;
    }
    if (e->len > 0 && e->val != NULL) {
        memcpy(out, e->val, e->len);
    }
    return true;
}

uint32_t nc_db_get_u32(uint32_t key, bool *ok)
{
    const db_rec_t *e = find(key);
    if (ok != NULL) {
        *ok = (e != NULL);
    }
    return (e != NULL) ? e->u : 0;
}

// 內部：set 一筆（唔 flush）。type = DB_DEL → 刪除。
#define DB_DEL 0xFFu

static esp_err_t set_rec(uint32_t key, uint8_t type, const void *data, uint16_t len,
                         uint32_t u)
{
    db_rec_t *e = find(key);
    if (type == DB_DEL) {
        if (e == NULL) {
            return ESP_ERR_NOT_FOUND;
        }
        if (e->val != NULL) {
            heap_caps_free(e->val);
        }
        *e = s_rec[--s_n];          // 用尾記錄補位（唔保持次序）
        memset(&s_rec[s_n], 0, sizeof(s_rec[0]));
        s_dirty = true;
        return ESP_OK;
    }
    if (len > NC_DB_VAL_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }
    // 同值唔算改動：唔 mark dirty（否則每次開機 mark_good 都會重寫 FAT）。
    if (e != NULL && e->type == type && e->len == len) {
        bool same;
        if (type == NC_STATE_T_BYTES) {
            same = (len == 0) ||
                   (e->val != NULL && data != NULL && memcmp(e->val, data, len) == 0);
        } else {
            same = (e->u == u);
        }
        if (same) {
            return ESP_OK;
        }
    }
    void *copy = NULL;
    if (len > 0) {
        copy = heap_caps_malloc(len, MALLOC_CAP_8BIT);
        if (copy == NULL) {
            return ESP_ERR_NO_MEM;
        }
        memcpy(copy, data, len);
    }
    if (e == NULL) {
        if (s_n >= NC_DB_MAX_RECS) {
            if (copy != NULL) {
                heap_caps_free(copy);
            }
            return ESP_ERR_INVALID_SIZE;
        }
        e = &s_rec[s_n++];
        memset(e, 0, sizeof(*e));
        e->key = key;
    } else if (e->val != NULL) {
        heap_caps_free(e->val);
    }
    e->type = type;
    e->val = copy;
    e->len = len;
    e->u = u;
    s_dirty = true;
    return ESP_OK;
}

esp_err_t nc_db_put(uint32_t key, const void *data, uint16_t len)
{
    if (data == NULL || len == 0) {
        return nc_db_del(key);
    }
    return set_rec(key, NC_STATE_T_BYTES, data, len, 0);
}

esp_err_t nc_db_put_u32(uint32_t key, uint32_t v)
{
    return set_rec(key, NC_STATE_T_UINT, NULL, 0, v);
}

esp_err_t nc_db_del(uint32_t key)
{
    return set_rec(key, DB_DEL, NULL, 0, 0);
}

esp_err_t nc_db_iter(nc_db_iter_cb_t cb, void *ud)
{
    if (cb == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    for (uint16_t i = 0; i < s_n; i++) {
        const esp_err_t e = cb(ud, s_rec[i].key, s_rec[i].type,
                               s_rec[i].val, s_rec[i].len);
        if (e != ESP_OK) {
            return e;
        }
    }
    return ESP_OK;
}

// 由 RAM 表砌 meta（flags 借嚟存 generation；NCSTATE 用 file_fp，NCSTORE 唔需要）。
static void build_meta(nc_state_meta_t *m)
{
    memset(m, 0, sizeof(*m));
    m->ver = NC_STATE_BLOB_VER;
    m->flags = (uint16_t)(s_gen & 0xFFFFu);
    m->src_hash = 0;
    m->file_fp = 0;
}

esp_err_t nc_db_flush(void)
{
    if (!s_loaded) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!s_dirty) {
        return ESP_OK;
    }
    // 砌 nc_state_rec_t[]（BYTES 指住自己 RAM 表；encode 只用一次）
    nc_state_rec_t recs[NC_DB_MAX_RECS];
    for (uint16_t i = 0; i < s_n; i++) {
        memset(&recs[i], 0, sizeof(recs[i]));
        recs[i].key = s_rec[i].key;
        recs[i].type = s_rec[i].type;
        if (s_rec[i].type == NC_STATE_T_BYTES) {
            recs[i].bytes = s_rec[i].val;
            recs[i].bytes_len = s_rec[i].len;
        } else {
            recs[i].u = s_rec[i].u;
        }
    }
    const size_t need = nc_state_blob_size(recs, s_n);
    if (need == 0 || need > NC_DB_FILE_MAX) {
        return ESP_ERR_INVALID_SIZE;
    }
    uint8_t *buf = (uint8_t *)heap_caps_malloc(need, MALLOC_CAP_8BIT);
    if (buf == NULL) {
        return ESP_ERR_NO_MEM;
    }
    const uint16_t gen_next = (uint16_t)(s_gen + 1u);
    nc_state_meta_t meta;
    build_meta(&meta);
    meta.flags = gen_next;
    const size_t n = nc_state_blob_encode_as(NC_MAGIC_STORE, buf, need, &meta,
                                             recs, s_n);
    if (n != need) {
        heap_caps_free(buf);
        return ESP_FAIL;
    }

    const char *path = s_path;
    ensure_parent_dir(path);
    char tmp[96];
    char bak[96];
    (void)snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    (void)snprintf(bak, sizeof(bak), "%s.bak", path);

    esp_err_t rc = ESP_OK;
    FILE *f = fopen(tmp, "wb");
    if (f == NULL) {
        ESP_LOGW(TAG, "NCSTORE 寫入開檔失敗：%s", tmp);
        heap_caps_free(buf);
        return ESP_FAIL;
    }
    const size_t w = fwrite(buf, 1, n, f);
    const int flushed = fflush(f);
    const int synced = (flushed == 0) ? fsync(fileno(f)) : -1;
    const int closed = fclose(f);
    heap_caps_free(buf);
    if (w != n || flushed != 0 || synced != 0 || closed != 0) {
        (void)remove(tmp);
        return ESP_FAIL;
    }
    if (s_from_bak) {
        // 今次讀入係靠 .bak：主檔本身就壞／唔見，唔可以再 rename 它去覆蓋好備份。
        // 直接丟掉壞主檔，保留 .bak（上一個 last-known-good）直到下次乾淨寫入。
        (void)remove(path);
    } else {
        (void)remove(bak);
        (void)rename(path, bak);
    }
    if (rename(tmp, path) != 0) {
        (void)remove(tmp);
        ESP_LOGW(TAG, "NCSTORE rename 失敗：%s", path);
        return ESP_FAIL;
    }
    s_gen = gen_next;
    s_dirty = false;
    s_from_bak = false;      // 主檔已寫返好
    ESP_LOGI(TAG, "NCSTORE：寫入 %u 筆、%u B、gen=%u", (unsigned)s_n, (unsigned)n,
             (unsigned)s_gen);
    return rc;
}

void nc_db_reset(void)
{
    free_all();
    s_dirty = false;
    s_loaded = false;
    s_gen = 0;
    s_from_bak = false;
}
