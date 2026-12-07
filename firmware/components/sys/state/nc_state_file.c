// NCSTATE 檔案層實作：stdio（ESP-IDF VFS FAT 同 host 都用得）。
#include "nc_state_file.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>   // fsync／fileno（ESP-IDF VFS 同 host 都有）

#include "esp_log.h"

static const char *TAG = "state";

#define NC_STATE_FILE_MAX (64u * 1024u)   // 狀態檔上限（實際 ~3 KB 以內）

// 鏈式 CRC：crc 傳「未做最終 XOR」的狀態（第一次用 0xFFFFFFFF，最後 ~）。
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

// 寫入前確保父目錄存在：NC_STATE_PATH = /data/cache/state.ncst，但 /data 嘅
// FAT 映像冇 cache/（空目錄唔會入 image）→ 每次開機 self-heal 寫檔都 E log：
// "NCSTATE 寫入開檔失敗"。呢度自己建一次（EEXIST 當成功）。
// 只處理 path 內一層父目錄（"foo.ncst" 冇 slash → 唔動作）。
static void ensure_parent_dir(const char *path)
{
    const char *slash = strrchr(path, '/');
    if (slash == NULL || slash == path) {
        return;
    }
    char dir[64];
    const size_t n = (size_t)(slash - path);
    if (n >= sizeof(dir)) {
        return;
    }
    memcpy(dir, path, n);
    dir[n] = 0;
    if (mkdir(dir, 0777) != 0 && errno != EEXIST) {
        ESP_LOGW(TAG, "cache 目錄建立失敗 %s（errno=%d）", dir, errno);
    }
}

static const char *basename_of(const char *path)
{
    const char *s = strrchr(path, '/');
    return (s != NULL) ? s + 1 : path;
}

static uint8_t *read_file(const char *path, size_t *out_len)
{
    *out_len = 0;
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    const long sz = ftell(f);
    if (sz <= 0 || (unsigned long)sz > NC_STATE_FILE_MAX) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (buf == NULL) {
        fclose(f);
        return NULL;
    }
    const size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (got != (size_t)sz) {
        free(buf);
        return NULL;
    }
    *out_len = got;
    return buf;
}

esp_err_t nc_state_file_hash_files(const char *const *paths, size_t npaths, uint32_t *out)
{
    if (out == NULL || (npaths > 0 && paths == NULL)) {
        return ESP_ERR_INVALID_ARG;
    }
    uint32_t h = 0xFFFFFFFFu;
    for (size_t i = 0; i < npaths; i++) {
        if (paths[i] == NULL) {
            continue;
        }
        size_t len = 0;
        uint8_t *buf = read_file(paths[i], &len);
        if (buf == NULL) {
            continue;   // 缺檔唔算錯（首次開機／未 seed）
        }
        const char *name = basename_of(paths[i]);
        h = crc32_update(h, name, strlen(name));
        const uint8_t sep = 0;   // 分隔（name NUL）
        h = crc32_update(h, &sep, 1);
        h = crc32_update(h, buf, len);
        free(buf);
    }
    *out = ~h;
    return ESP_OK;
}

size_t nc_state_file_size(const char *path)
{
    if (path == NULL) {
        return 0;
    }
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return 0;
    }
    size_t sz = 0;
    if (fseek(f, 0, SEEK_END) == 0) {
        const long n = ftell(f);
        if (n > 0) {
            sz = (size_t)n;
        }
    }
    fclose(f);
    return sz;
}

esp_err_t nc_state_file_read(const char *path, uint8_t **out_buf, size_t *out_len)
{
    if (path == NULL || out_buf == NULL || out_len == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_buf = NULL;
    *out_len = 0;
    size_t len = 0;
    uint8_t *buf = read_file(path, &len);
    if (buf == NULL) {
        // read_file 分唔到「冇檔」同「太細」；再 stat 一次只係為咗報得準。
        return (nc_state_file_size(path) == 0) ? ESP_ERR_NOT_FOUND : ESP_ERR_INVALID_SIZE;
    }
    *out_buf = buf;
    *out_len = len;
    return ESP_OK;
}

esp_err_t nc_state_file_load(const char *path, nc_state_rec_cb_t cb, void *ud,
                             nc_state_info_t *info)
{
    if (path == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    size_t len = 0;
    uint8_t *buf = read_file(path, &len);
    if (buf == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
    const esp_err_t e = nc_state_blob_decode(buf, len, cb, ud, info);
    free(buf);
    return e;
}

esp_err_t nc_state_file_peek(const char *path, nc_state_info_t *info)
{
    if (path == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    // 只讀 header：開機要靠它判斷「要唔要 rebuild」，唔想為咗一個判斷讀成個檔。
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
    uint8_t hdr[NC_STATE_BLOB_HDR];
    const size_t got = fread(hdr, 1, sizeof(hdr), f);
    long total = -1;
    if (got == sizeof(hdr) && fseek(f, 0, SEEK_END) == 0) {
        total = ftell(f);
    }
    (void)fclose(f);
    if (got < sizeof(hdr) || total < (long)NC_STATE_BLOB_HDR) {
        return ESP_ERR_INVALID_SIZE;
    }
    return nc_state_blob_peek_hdr(hdr, (size_t)total, info);
}

esp_err_t nc_state_file_save(const char *path, const nc_state_meta_t *meta,
                             const nc_state_rec_t *recs, size_t nrec)
{
    if (path == NULL || meta == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    ensure_parent_dir(path);
    const size_t need = nc_state_blob_size(recs, nrec);
    if (need == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t *buf = (uint8_t *)malloc(need);
    if (buf == NULL) {
        return ESP_ERR_NO_MEM;
    }
    const size_t n = nc_state_blob_encode(buf, need, meta, recs, nrec);
    if (n != need) {
        free(buf);
        return ESP_FAIL;
    }

    char tmp[160];
    char bak[160];
    (void)snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    (void)snprintf(bak, sizeof(bak), "%s.bak", path);

    FILE *f = fopen(tmp, "wb");
    if (f == NULL) {
        free(buf);
        ESP_LOGW(TAG, "NCSTATE 寫入開檔失敗：%s", tmp);
        return ESP_FAIL;
    }
    const size_t w = fwrite(buf, 1, n, f);
    const int flushed = fflush(f);
    // 落盤（fsync）：rename 係原子的，但 rename 之前資料仍可能只喺 VFS cache；
    // 斷電會變成「新檔名＋舊／空內容」——比唔寫更差，所以寧願慢幾 ms。
    const int synced = (flushed == 0) ? fsync(fileno(f)) : -1;
    const int closed = fclose(f);
    free(buf);
    if (w != n || flushed != 0 || synced != 0 || closed != 0) {
        (void)remove(tmp);
        return ESP_FAIL;
    }
    // 舊檔 → .bak（last-known-good）；冇舊檔都唔算錯
    (void)remove(bak);
    (void)rename(path, bak);
    if (rename(tmp, path) != 0) {
        (void)remove(tmp);
        ESP_LOGW(TAG, "NCSTATE rename 失敗：%s", path);
        return ESP_FAIL;
    }
    return ESP_OK;
}
