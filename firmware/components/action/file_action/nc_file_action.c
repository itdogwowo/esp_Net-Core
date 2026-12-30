#include "nc_cache_tbl.h"
#include "nc_cache_dict.h"
#include "nc_file_action.h"
#include "nc_action.h"

#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>             // fsync／fileno（manifest append 落盤）

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "ff.h"                 // f_getfree：IDF 的 FATFS 沒有 statvfs
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "psa/crypto.h"
#include "nc_store.h"
#include "nc_boot.h"            // fs_format：狀態一律經 state manager
#include "nc_log.h"             // log_mode / log_level
#include "nc4_bus.h"    // nc4_bus_set_tick_hook：增量掃描 tick
#include "nc_state_api.h"       // S3：{"state":{key,value,persist}}
#include "nc_state_boot.h"
#include "nc_state_schema.h"
#include "nc_cred.h"            // {"wifi":{"cred":…}}：多組 SSID（NCSTORE）
#include "nc_manifest.h"       // NCMANIF：檔案索引（binary、逐筆 CRC、可 append）
#include "nc_mode_catalog.h"   // 模式目錄：節流落盤（tick）

static const char *TAG = "nc_file_action";

// ── 指令碼（與 mp_Net-Core slave/schema/*.json 對齊）──
#define FILE_BEGIN        0x2001
#define FILE_CHUNK        0x2002
#define FILE_END          0x2003
#define FILE_ACK          0x2004
#define FILE_QUERY        0x2005
#define FILE_QUERY_RSP    0x2006
#define FILE_READ         0x2007
#define FILE_CONFIRM      0x2008
#define FILE_DELETE       0x2009
#define FILE_UNDO         0x200A
#define FILE_SCAN         0x200B
#define FILE_MKDIR        0x200C   // 建目錄（連父目錄；lab 池部署用）
#define FILE_ERROR_RSP    0x2010
// 0x1103 STATUS_SET 已搬 action/status_action（2026-12-30）。
// 0x1104 STATUS_ACK 仍由 file_action 用：FILE_MKDIR（0x200C，esp 擴充）沿用呢個回覆。
#define STATUS_ACK        0x1104   // ok(u8) + message(str_u16len)

static void ack(nc4_ctx_t *ctx, bool ok, const char *msg);

#define PATH_MAX_LOCAL    192
#define FILE_FULL_MAX     208      // /data/ + path + ".part" 仍夠位
#define FILE_AUX_MAX      (FILE_FULL_MAX + 8)   // <path>.part / <path>.bak + NUL
#define FILE_CHUNK_MAX    4096     // USB rx.region 4,128；幀 = chunk + 19（4,096 → 4,115）
#define MANIFEST_MAX_FILES 200
#define MANIFEST_MAX_BYTES (32 * 1024)
#define MANIFEST_MAX_DEPTH 6

// ───────────────────────── 小工具 ─────────────────────────

// 回覆幀：**每次送出時才要**，所以用 heap 而不是 static。
// 以前是 static uint8_t s_tx[NC4_MAX_FRAME]（8,205 B）—— 全域一份，
// 兩個 decoder 同時回 FILE_READ 就會互相蓋掉對方正在送的幀。
// 這裡的 send 是同步的（lwIP / UART / CDC 都會即刻複製），所以送完就可以 free。
static void send_payload(nc4_ctx_t *ctx, uint16_t cmd, const uint8_t *p, size_t n)
{
    if (ctx == NULL || ctx->send == NULL || n > NC4_MAX_PAYLOAD) {
        return;
    }
    const size_t cap = (size_t)NC4_HDR_LEN + n + NC4_CRC_LEN;
    uint8_t *frame = malloc(cap);
    if (frame == NULL) {
        return;
    }
    const int len = nc4_pack_into(frame, cap, cmd, nc4_reply_addr(ctx), p, n);
    if (len > 0) {
        ctx->send(ctx->send_arg, frame, (size_t)len);
    }
    free(frame);
}

static size_t wr_u32(uint8_t *b, uint32_t v)
{
    b[0] = (uint8_t)v;
    b[1] = (uint8_t)(v >> 8);
    b[2] = (uint8_t)(v >> 16);
    b[3] = (uint8_t)(v >> 24);
    return 4;
}

static uint16_t rd_u16(const uint8_t *b)
{
    return (uint16_t)(b[0] | ((uint16_t)b[1] << 8));
}

static uint32_t rd_u32(const uint8_t *b)
{
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) |
           ((uint32_t)b[3] << 24);
}

// str_u16len：2B 長度 + UTF-8
static size_t wr_str(uint8_t *b, const char *s)
{
    const size_t n = strlen(s);
    b[0] = (uint8_t)n;
    b[1] = (uint8_t)(n >> 8);
    memcpy(b + 2, s, n);
    return 2 + n;
}

static size_t rd_str(const uint8_t *p, size_t len, char *out, size_t cap)
{
    if (len < 2) {
        return 0;
    }
    const size_t n = (size_t)p[0] | ((size_t)p[1] << 8);
    if (n + 2 > len || n >= cap) {
        return 0;
    }
    memcpy(out, p + 2, n);
    out[n] = '\0';
    return n + 2;
}

// 0x1104 STATUS_ACK：FILE_MKDIR（0x200C，esp 擴充）沿用呢個回覆格式。
// （0x1103 STATUS_SET 已搬去 action/status_action；ack 仲有 FILE_MKDIR 用。）
static void ack(nc4_ctx_t *ctx, bool ok, const char *msg)
{
    uint8_t b[1 + 2 + 160];
    b[0] = ok ? 1 : 0;
    const size_t n = 1 + wr_str(b + 1, msg ? msg : "");
    send_payload(ctx, STATUS_ACK, b, n);
}

// "/config.json" 或 "config.json" → "<base>/config.json"；拒絕 ".."
// base 由 store 決定：APP 模式 = /data（可寫）、USB 模式 = /ro（唯讀視圖）
static bool map_path(const char *in, char *out, size_t cap)
{
    const char *base = nc_store_fs_base();
    if (base == NULL || in == NULL || strstr(in, "..") != NULL) {
        return false;
    }
    const char *p = in;
    while (*p == '/') {
        p++;
    }
    if (*p == '\0') {
        return false;
    }
    const int n = snprintf(out, cap, "%s/%s", base, p);
    return n > 0 && (size_t)n < cap;
}

// 讀：任何模式（app → /data、USB → /ro）；寫：只准 APP。
// SD（/sd）v1 只讀。
static bool resolve_path(const char *req, bool for_write, char *out, size_t cap)
{
    if (req == NULL || req[0] == '\0' || strstr(req, "..") != NULL) {
        return false;
    }
    if (strncmp(req, NC_STORE_SD_MOUNT, 3) == 0 &&
        (req[3] == '\0' || req[3] == '/')) {
        if (for_write || strlen(req) >= cap) {
            return false;
        }
        snprintf(out, cap, "%s", req);
        return true;
    }
    if (for_write && !nc_store_app_ready()) {
        return false;
    }
    return map_path(req, out, cap);
}

typedef enum {
    SHA_OK = 0,
    SHA_MISSING,            // 開唔到（檔案唔存在／權限）
    SHA_FAIL,               // 開到但 fstat／讀取／hash 失敗，或讀到嘅長度同 size 唔一致
} sha_res_t;

// 算 SHA-256，同時由**同一個 open handle** fstat 攞 size（可選）。
// 唔好先 stat 再 fopen：中間個檔被 atomic rename 換走，就會寫入「舊 size＋新 sha」
// 嘅不一致 manifest entry。用同一 handle，size 同內容對應同一個檔案。
static sha_res_t sha256_of(const char *path, uint8_t out[32], uint32_t *size_out)
{
    memset(out, 0, 32);
    if (size_out != NULL) {
        *size_out = 0;
    }

    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return SHA_MISSING;
    }
    struct stat st;
    if (fstat(fileno(f), &st) != 0 || !S_ISREG(st.st_mode)) {
        fclose(f);
        return SHA_FAIL;
    }
    if (size_out != NULL) {
        *size_out = (uint32_t)st.st_size;
    }

    // 2 KB 讀取緩衝：**每次呼叫自己攞**。
    //   static  → 兩個 decoder 同時算 SHA-256 會互相蓋掉讀到的資料（算出錯雜湊）
    //   放棧   → decode 任務只剩 256 B 餘裕（實測 hwm），差一點就爆
    // 所以兩者都唔要，用 heap；用完即還，失敗就當讀不到。
    uint8_t *buf = malloc(2048);
    if (buf == NULL) {
        fclose(f);
        return SHA_FAIL;
    }
    psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
    bool started = (psa_hash_setup(&op, PSA_ALG_SHA_256) == PSA_SUCCESS);
    size_t total = 0;
    while (started) {
        const size_t n = fread(buf, 1, 2048, f);
        if (n > 0) {
            total += n;
            if (psa_hash_update(&op, buf, n) != PSA_SUCCESS) {
                started = false;
                break;
            }
        }
        if (n < 2048) {
            if (ferror(f)) {
                started = false;      // 讀取錯誤：唔可以當 EOF 交出半截 hash
            }
            break;
        }
    }
    if (started && total != (size_t)st.st_size) {
        started = false;              // 讀取期間檔案變咗：size／內容唔一致 → 當失敗
    }
    fclose(f);
    free(buf);

    if (!started) {
        psa_hash_abort(&op);
        return SHA_FAIL;
    }
    size_t olen = 0;
    if (psa_hash_finish(&op, out, 32, &olen) != PSA_SUCCESS || olen != 32) {
        psa_hash_abort(&op);
        memset(out, 0, 32);
        return SHA_FAIL;
    }
    return SHA_OK;
}

static uint32_t free_bytes(void)
{
    const char *drv = nc_store_fs_drive();
    if (drv == NULL) {
        return 0;
    }
    FATFS *fs = NULL;
    DWORD nclst = 0;
    if (f_getfree(drv, &nclst, &fs) != FR_OK || fs == NULL) {
        return 0;
    }
    // 注意：磁區大小是 fs->ssize，不是 512 —— WL 的 sector 是 4 KB，
    // 寫死 512 會把可用空間少報 8 倍（實測 211 KiB vs 真正的 1688 KiB）。
    const uint32_t cluster = (uint32_t)fs->csize * (uint32_t)fs->ssize;
    return (uint32_t)nclst * cluster;
}

// ── 0x2010 FILE_ERROR_RSP（順序與 schema 相同）──
static const char *const k_err_names[] = {
    "err_no_space", "err_write_fail", "err_offset_mismatch", "err_id_mismatch",
    "err_sha_mismatch", "err_not_active", "err_busy",
};

static void send_error_kind(nc4_ctx_t *ctx, const char *kind, const char *path,
                            uint32_t failed, uint32_t written)
{
    uint8_t b[7 + 8 + 2 + PATH_MAX_LOCAL];
    memset(b, 0, 7);
    for (size_t i = 0; i < sizeof(k_err_names) / sizeof(k_err_names[0]); i++) {
        if (kind != NULL && strcmp(kind, k_err_names[i]) == 0) {
            b[i] = 1;
            break;
        }
    }
    size_t n = 7;
    n += wr_u32(b + n, failed);
    n += wr_u32(b + n, written);
    n += wr_str(b + n, path ? path : "");
    send_payload(ctx, FILE_ERROR_RSP, b, n);
}

// 舊 query handler 用：busy=1 → err_busy
static void send_error(nc4_ctx_t *ctx, int busy, const char *path)
{
    send_error_kind(ctx, busy ? "err_busy" : NULL, path, 0, 0);
}

// ── 0x2006 FILE_QUERY_RSP（給 query / end / confirm / undo / delete 用）──
static void send_query(nc4_ctx_t *ctx, const char *req, const uint8_t *known_sha)
{
    char full[FILE_FULL_MAX];
    struct stat st;
    bool exists = false;
    bool pending = false;
    uint32_t size = 0;
    uint8_t sha[32] = {0};

    if (resolve_path(req, false, full, sizeof full)) {
        if (stat(full, &st) == 0 && S_ISREG(st.st_mode)) {
            exists = true;
            size = (uint32_t)st.st_size;
            if (known_sha != NULL) {
                memcpy(sha, known_sha, 32);
            } else {
                if (sha256_of(full, sha, NULL) != SHA_OK) {
                    ESP_LOGW(TAG, "sha256 失敗：%s", full);
                }
            }
            char bak[FILE_AUX_MAX];
            const int n = snprintf(bak, sizeof bak, "%s.bak", full);
            if (n > 0 && (size_t)n < sizeof bak && stat(bak, &st) == 0) {
                pending = true;
            }
        }
    }

    uint8_t b[1 + 32 + 4 + 2 + PATH_MAX_LOCAL + 4 + 1];
    size_t n = 0;
    b[n++] = exists ? 1 : 0;
    memcpy(b + n, sha, 32);
    n += 32;
    n += wr_u32(b + n, size);
    n += wr_str(b + n, req ? req : "");
    n += wr_u32(b + n, nc_store_app_ready() ? free_bytes() : 0);
    b[n++] = pending ? 1 : 0;
    send_payload(ctx, FILE_QUERY_RSP, b, n);
}

// ───────────────────────── 寫入 session ─────────────────────────
typedef struct {
    bool active;
    uint16_t id;
    char path[PATH_MAX_LOCAL];
    char full[FILE_FULL_MAX];
    char temp[FILE_FULL_MAX];
    uint32_t total;
    uint32_t written;
    uint16_t chunk;
    uint8_t sha_expect[32];
    FILE *f;
    psa_hash_operation_t sha;
    bool sha_active;
    int64_t last_us;          // 閒置 > 30 s 自動 abort，唔好永遠 busy
} file_sess_t;

static file_sess_t s_sess;
static SemaphoreHandle_t s_lock;

static bool lock_acquire(void)
{
    if (s_lock == NULL) {
        return true;                 // init 未跑：唔好令所有檔案操作死鎖
    }
    return xSemaphoreTake(s_lock, pdMS_TO_TICKS(4000)) == pdTRUE;
}

// 非阻塞版：增量掃描嘅 tick 唔可以等（等 = block decode）
static bool lock_try(void)
{
    if (s_lock == NULL) {
        return true;
    }
    return xSemaphoreTake(s_lock, 0) == pdTRUE;
}

static void lock_release(void)
{
    if (s_lock != NULL) {
        xSemaphoreGive(s_lock);
    }
}

static void sess_reset(void)
{
    if (s_sess.f != NULL) {
        fclose(s_sess.f);
        s_sess.f = NULL;
    }
    if (s_sess.sha_active) {
        psa_hash_abort(&s_sess.sha);
    }
    memset(&s_sess, 0, sizeof s_sess);
}

static void sess_abort(void)
{
    if (s_sess.temp[0] != '\0') {
        remove(s_sess.temp);
    }
    sess_reset();
}

// ───────── manifest（0x200B FILE_SCAN；格式跟 mp：{path:{"s","h","p"}}）─────────
// 為什麼要有：schema 冇 directory listing；mp 版靠 /manifest.json 一次過交清單。
// C 版照抄呢個模型（索引格式已升級做 NCMANIF）：scan 一次寫
// /data/cache/manifest.ncst，UI 讀一次就砌到樹。

// manifest 路徑放 static：decode 任務棧只有 4 KB，nested 208+224 B 會爆。
// 所有 file handler 都由同一把 s_lock 序列化，所以 static 安全。
static char s_m_path[FILE_FULL_MAX];
static char s_m_tmp[FILE_AUX_MAX + 8];
static char s_end_bak[FILE_AUX_MAX];   // END 用；同一把 s_lock 保護
static uint8_t s_manrec[NC_MANIF_PATH_MAX + 80];   // 一個 NCMANIF record（s_lock 保護）
static bool s_manif_boot_done;         // 開機檢查通過／scan 真正成功後才 true

static bool manifest_paths(void)
{
    const char *base = nc_store_fs_base();
    if (base == NULL) {
        return false;
    }
    // 機器累積一律放 cache：/data/cache/manifest.ncst（唔再放 FS 根）。
    const int n = snprintf(s_m_path, sizeof s_m_path, "%s/cache/manifest.ncst", base);
    if (n <= 0 || (size_t)n >= sizeof s_m_path) {
        return false;
    }
    const int t = snprintf(s_m_tmp, sizeof s_m_tmp, "%s.tmp", s_m_path);
    return t > 0 && (size_t)t < sizeof s_m_tmp;
}

// manifest 檔 I/O 鎖：append（寫）同 probe／validate／find（讀）唔好撞。
// 兩個 decode 任務同時 tick；如果一邊 append、另一邊 res_sync 撞正半筆 record，
// 會誤判「記錄壞」→ 多餘 reconcile。寫手本身已由 s_lock 序列化，呢把鎖主要
// 隔開讀手；所有拎唔到鎖嘅路徑都要明示（回 busy／retry），唔好當檔壞。
static SemaphoreHandle_t s_manif_io_mtx;
#define MANIF_IO_WAIT_MS 300

static bool manif_io_take(void)
{
    if (s_manif_io_mtx == NULL) {
        return true;
    }
    return xSemaphoreTake(s_manif_io_mtx, pdMS_TO_TICKS(MANIF_IO_WAIT_MS)) == pdTRUE;
}

static void manif_io_give(void)
{
    if (s_manif_io_mtx != NULL) {
        (void)xSemaphoreGive(s_manif_io_mtx);
    }
}

// ───────── 索引路徑規範：scan／note／manq 用同一套 filter ─────────
// 以前 scan 用 dirent 名 filter、上傳／刪除用原封路徑（仲要 leading slash），
// 兩邊規則唔一致 → 有啲檔 scan 會跳過但 manq 會入索引（反之亦然）。
// 而家全部經呢度：正規化成 manifest key（"/a/b"），再套同一個 filter。
static const char *path_basename(const char *path)
{
    const char *s = strrchr(path, '/');
    return (s != NULL) ? s + 1 : path;
}

static bool manif_name_filtered(const char *name)
{
    // 索引檔自己（manifest.ncst）同字典索引（keys.ncst）都唔入索引：佢哋係「索引」
    // 唔係「被索引嘅內容」（NCMANIF 列自己冇意義；keys.ncst 係 dictionary index）；
    // 其他 `.ncst` cache 檔照入。`manifest.json` 係舊版索引名，亦要 skip。
    if (name == NULL || strcmp(name, ".") == 0 || strcmp(name, "..") == 0 ||
        strcmp(name, "manifest.json") == 0 || strcmp(name, "manifest.ncst") == 0 ||
        strcmp(name, "keys.ncst") == 0) {
        return true;
    }
    const size_t n = strlen(name);
    return (n >= 4 && (strcmp(name + n - 4, ".bak") == 0 ||
                       strcmp(name + n - 4, ".tmp") == 0)) ||
           (n >= 5 && strcmp(name + n - 5, ".part") == 0) ||
           (n >= 7 && strcmp(name + n - 7, ".esptmp") == 0);
}

// 邏輯路徑正規化（唔做 filter）：一定以 '/' 開頭、冇 "."／".."、
// 連續 '/' 收成一個。回 false＝唔合法。
static bool path_canon(const char *in, char *out, size_t cap)
{
    if (in == NULL || out == NULL || cap < 2 || strstr(in, "..") != NULL) {
        return false;
    }
    const char *p = in;
    while (*p == '/') {
        p++;
    }
    if (*p == '\0') {
        return false;
    }
    size_t o = 0;
    out[o++] = '/';
    while (*p != '\0') {
        while (*p == '/') {
            p++;
        }
        if (*p == '\0') {
            break;
        }
        const char *seg = p;
        while (*p != '\0' && *p != '/') {
            p++;
        }
        const size_t sl = (size_t)(p - seg);
        if (sl == 1 && seg[0] == '.') {
            return false;
        }
        if (o > 1) {
            if (o + 1 >= cap) {
                return false;
            }
            out[o++] = '/';
        }
        if (o + sl >= cap) {
            return false;
        }
        memcpy(out + o, seg, sl);
        o += sl;
    }
    out[o] = '\0';
    return true;
}

// 正規化＋索引 filter：暫存／備份／索引檔自己同唔合法路徑都唔入索引。
static bool manif_logical(const char *in, char *out, size_t cap)
{
    if (!path_canon(in, out, cap)) {
        return false;
    }
    return !manif_name_filtered(path_basename(out));
}

// ───────── reconcile：索引同 FS 可能唔同步 → 全量 scan 重建 ─────────
// pending 由任何失敗／overflow／刪 manifest 設定；scan 成功先清（而且 scan 期間
// 有新 request 就保留 pending，下一輪再 reconcile）。backoff 防止壞檔／I/O 失敗
// 令 decode tick 每個 loop 都重試 scan。
#define RECONCILE_BACKOFF_MIN_MS 1000u
#define RECONCILE_BACKOFF_MAX_MS 30000u

typedef enum {
    MANIF_OK = 0,
    MANIF_ABSENT,        // 檔唔存在／開唔到
    MANIF_BAD_HDR,       // 太短、magic／ver 唔對
    MANIF_BAD_REC,       // header 啱，但逐筆驗證（CRC／截斷）失敗
    MANIF_BUSY,          // 拎唔到 manifest I/O 鎖（唔係壞檔；遲啲再試）
} manif_state_t;

static portMUX_TYPE s_recon_mux = portMUX_INITIALIZER_UNLOCKED;
static bool s_reconcile_pending;
static uint32_t s_reconcile_req;      // 每次 request 遞增（包括 scan 期間）
static uint32_t s_reconcile_backoff_ms;
static int64_t s_reconcile_retry_us;

static void reconcile_request_ex(const char *why, bool immediate)
{
    bool was;
    taskENTER_CRITICAL(&s_recon_mux);
    was = s_reconcile_pending;
    s_reconcile_pending = true;
    s_reconcile_req++;
    if (immediate) {
        s_reconcile_backoff_ms = 0;
        s_reconcile_retry_us = 0;
    }
    taskEXIT_CRITICAL(&s_recon_mux);
    if (!was) {
        ESP_LOGW(TAG, "索引要 reconcile：%s", (why != NULL) ? why : "?");
    }
}

static void reconcile_request(const char *why)
{
    reconcile_request_ex(why, false);
}

static void reconcile_request_now(const char *why)
{
    reconcile_request_ex(why, true);
}

static bool reconcile_pending(void)
{
    bool p;
    taskENTER_CRITICAL(&s_recon_mux);
    p = s_reconcile_pending;
    taskEXIT_CRITICAL(&s_recon_mux);
    return p;
}

static uint32_t reconcile_req_snapshot(void)
{
    uint32_t v;
    taskENTER_CRITICAL(&s_recon_mux);
    v = s_reconcile_req;
    taskEXIT_CRITICAL(&s_recon_mux);
    return v;
}

// scan 成功：只有 scan 期間冇新 request 才清 pending（有新 request 就再 reconcile）。
static void reconcile_ack(uint32_t scan_req)
{
    taskENTER_CRITICAL(&s_recon_mux);
    if (s_reconcile_req == scan_req) {
        s_reconcile_pending = false;
    }
    taskEXIT_CRITICAL(&s_recon_mux);
}

static int64_t reconcile_retry_at(void)
{
    int64_t v;
    taskENTER_CRITICAL(&s_recon_mux);
    v = s_reconcile_retry_us;
    taskEXIT_CRITICAL(&s_recon_mux);
    return v;
}

static void reconcile_backoff(int64_t now_us)
{
    uint32_t next;
    taskENTER_CRITICAL(&s_recon_mux);
    next = (s_reconcile_backoff_ms == 0) ? RECONCILE_BACKOFF_MIN_MS
                                         : s_reconcile_backoff_ms * 2u;
    if (next > RECONCILE_BACKOFF_MAX_MS) {
        next = RECONCILE_BACKOFF_MAX_MS;
    }
    s_reconcile_backoff_ms = next;
    s_reconcile_retry_us = now_us + (int64_t)next * 1000;
    taskEXIT_CRITICAL(&s_recon_mux);
    ESP_LOGW(TAG, "索引 reconcile 未成功：%u ms 後再試", (unsigned)next);
}

static void reconcile_reset_backoff(void)
{
    taskENTER_CRITICAL(&s_recon_mux);
    s_reconcile_backoff_ms = 0;
    s_reconcile_retry_us = 0;
    taskEXIT_CRITICAL(&s_recon_mux);
}

// 探測 manifest（要已有 manifest I/O 鎖）：header（必須）＋（full 時）逐筆 validate。
// 回 status；可分返「缺失／header 壞／記錄壞」畀 caller log／決定。
static manif_state_t manif_probe_locked(bool full, uint32_t *key_out, size_t *size_out)
{
    if (key_out != NULL) {
        *key_out = 0;
    }
    if (size_out != NULL) {
        *size_out = 0;
    }
    if (!manifest_paths()) {
        return MANIF_ABSENT;
    }
    struct stat st;
    if (stat(s_m_path, &st) != 0 || !S_ISREG(st.st_mode)) {
        return MANIF_ABSENT;
    }
    if (st.st_size < NC_MANIF_HDR) {
        return MANIF_BAD_HDR;
    }
    uint8_t hdr[NC_MANIF_HDR];
    FILE *f = fopen(s_m_path, "rb");
    if (f == NULL) {
        return MANIF_ABSENT;
    }
    const size_t got = fread(hdr, 1, sizeof hdr, f);
    (void)fclose(f);
    if (got != sizeof hdr || nc_manif_hdr_ver(hdr, sizeof hdr) != NC_MANIF_VER) {
        return MANIF_BAD_HDR;
    }
    if (full && !nc_manif_validate(s_m_path)) {
        return MANIF_BAD_REC;
    }
    if (key_out != NULL) {
        *key_out = (uint32_t)st.st_mtime ^ (uint32_t)st.st_size;
    }
    if (size_out != NULL) {
        *size_out = (size_t)st.st_size;
    }
    return MANIF_OK;
}

static manif_state_t manif_probe(bool full, uint32_t *key_out, size_t *size_out)
{
    if (!manif_io_take()) {
        return MANIF_BUSY;
    }
    const manif_state_t st = manif_probe_locked(full, key_out, size_out);
    manif_io_give();
    return st;
}

static const char *manif_state_name(manif_state_t s)
{
    switch (s) {
    case MANIF_OK: return "OK";
    case MANIF_ABSENT: return "缺失";
    case MANIF_BAD_HDR: return "header 壞";
    case MANIF_BAD_REC: return "記錄壞／截斷";
    case MANIF_BUSY: return "I/O 忙";
    default: return "?";
    }
}

static bool scan_running(void);     // 定義喺 FILE_SCAN 段

// ───────── res_index：manifest 查詢入口經統一狀態管理器（owner=file_action）─────────
// owner 只係寫 manifest；所有人搵檔（path→size/flags）經 nc_file_index_find → manager ops。
static nc_file_index_ent_t s_res_ent;
static bool s_res_ops_ok;
static bool s_res_ops_tried;
static bool s_res_pub_done;
static uint32_t s_res_pub_key;
static bool s_res_dirty = true;      // 下次 res_sync 要即時 probe／publish
static int64_t s_res_last_probe_us;
static SemaphoreHandle_t s_res_mtx;  // 保護 s_res_ent（manager ops 回 pointer 要即刻 copy）

#define RES_SYNC_PROBE_US 500000LL  // 0.5 s：唔好每 loop stat；res_index 最多遲 ~0.5 s

static bool manifest_find_internal(const char *path, nc_file_index_ent_t *out)
{
    if (path == NULL || out == NULL || !manifest_paths()) {
        return false;
    }
    if (!manif_io_take()) {
        return false;           // 寫手 append／rename 緊：當搵唔到，唔好讀半筆
    }
    nc_manif_entry_t e;
    const bool found = nc_manif_find(s_m_path, path, &e);
    manif_io_give();
    if (!found) {
        return false;
    }
    const size_t pl = strlen(e.path);
    if (pl >= sizeof(out->path)) {
        return false;
    }
    memcpy(out->path, e.path, pl + 1u);
    out->size = e.size;
    out->flags = e.flags;
    return true;
}

static const void *res_ops_find(uint32_t kind, const char *q, void *ctx)
{
    (void)ctx;
    if (kind == 0 && q != NULL && manifest_find_internal(q, &s_res_ent)) {
        return &s_res_ent;
    }
    return NULL;
}
static const void *res_ops_at(uint32_t kind, uint32_t i, void *ctx) { (void)kind; (void)i; (void)ctx; return NULL; }
static uint32_t res_ops_count(uint32_t kind, void *ctx) { (void)kind; (void)ctx; return 0u; }

static nc_cache_tbl_lookup_t s_res_ops;
static void res_ops_ensure(void)
{
    if (s_res_ops_tried) {
        return;
    }
    s_res_ops_tried = true;
    s_res_ops.find = res_ops_find;
    s_res_ops.at = res_ops_at;
    s_res_ops.count = res_ops_count;
    s_res_ops.ctx = NULL;
    s_res_ops_ok = nc_cache_tbl_set_lookup(NC_CACHE_TBL_RES_INDEX,
                                           NC_CACHE_TBL_OWNER_FILE_ACTION, &s_res_ops);
}

static void res_mark_dirty(void)
{
    s_res_dirty = true;
}

// manifest 有變（append／scan／刪檔）或 STALE 時即時重新 publish；平時最多每
// 0.5 s 驗一次（唔好每個 decode loop 都 stat＋讀 header）。驗證用真 header＋
// 逐筆 CRC（nc_manif_validate）：壞檔 → publish DEFAULT 並要求 reconcile rebuild。
static void res_sync(void)
{
    res_ops_ensure();
    const int64_t now = esp_timer_get_time();
    const bool stale = (nc_cache_tbl_state(NC_CACHE_TBL_RES_INDEX) == NC_CACHE_TBL_STALE);
    if (!s_res_dirty && s_res_pub_done && !stale &&
        (now - s_res_last_probe_us) < RES_SYNC_PROBE_US) {
        return;
    }
    s_res_last_probe_us = now;
    s_res_dirty = false;

    uint32_t key = 0;
    size_t fsize = 0;
    const manif_state_t ms = manif_probe(true, &key, &fsize);
    if (ms == MANIF_BUSY) {
        s_res_dirty = true;     // 遲啲再試；唔好當 manifest 壞
        return;
    }
    const bool ok = (ms == MANIF_OK);
    // 開機未完成（boot_done=false）由 tick 嘅開機檢查負責 scan＋backoff；
    // 呢度唔好爭住 request（否則 boot scan 期間會多餘再 reconcile）。
    if (!ok && s_manif_boot_done && !scan_running()) {
        reconcile_request(manif_state_name(ms));
    }
    const nc_cache_tbl_state_t cur = nc_cache_tbl_state(NC_CACHE_TBL_RES_INDEX);
    if (s_res_pub_done && key == s_res_pub_key && !stale &&
        ((ok && cur == NC_CACHE_TBL_VALID) ||
         (!ok && cur == NC_CACHE_TBL_DEFAULT))) {
        return;      // 只喺 key 變或者被 on_path_changed 標咗 STALE 時重新 publish
    }
    s_res_pub_done = true;
    s_res_pub_key = key;
    (void)nc_cache_tbl_publish(NC_CACHE_TBL_RES_INDEX, NC_CACHE_TBL_OWNER_FILE_ACTION,
                               ok ? NC_CACHE_TBL_VALID : NC_CACHE_TBL_DEFAULT,
                               key, 0, 0, ok ? fsize : 0u);
}

// 統一字典 fixed FILE_INDEX（payload = manifest.ncst；payload_ver = 1）：
// manifest 由 scan 重建／append 成功／開機驗證 OK 之後 touch。source_fp 用同
// res_index publish 一樣嘅 mtime ^ size 指紋；NCMANIF 自己逐筆 CRC，payload_crc 留 0。
static void file_index_touch(void)
{
    struct stat st;
    if (stat(s_m_path, &st) != 0 || !S_ISREG(st.st_mode)) {
        return;
    }
    const uint32_t key = (uint32_t)st.st_mtime ^ (uint32_t)st.st_size;
    (void)nc_cache_dict_touch(NC_CACHE_KIND_FILE_INDEX, 0, key, 1u,
                              NC_CACHE_TBL_VALID, 0);
}

bool nc_file_index_find(const char *path, nc_file_index_ent_t *out)
{
    if (path == NULL || out == NULL) {
        return false;
    }
    res_ops_ensure();
    // res_ops_find 回傳 &s_res_ent（static）；兩個任務同時查會互相蓋。喺呢度序列化，
    // 拎到 pointer 即刻 copy 落 caller 嘅 out。
    const bool locked = (s_res_mtx != NULL) &&
                        (xSemaphoreTake(s_res_mtx, pdMS_TO_TICKS(200)) == pdTRUE);
    if (s_res_mtx != NULL && !locked) {
        ESP_LOGW(TAG, "file_index：查詢 mutex 取唔到（%s）", path);
        return false;
    }
    bool found = false;
    if (s_res_ops_ok) {
        const nc_file_index_ent_t *p = (const nc_file_index_ent_t *)nc_cache_tbl_find(
            NC_CACHE_TBL_RES_INDEX, 0, path);
        if (p != NULL) {
            *out = *p;
            found = true;
        }
    } else {
        found = manifest_find_internal(path, out);
    }
    if (locked) {
        (void)xSemaphoreGive(s_res_mtx);
    }
    return found;
}

// ───────── manifest 自動記錄（2026-12-07；final：大 ring＋reconcile）─────────
// FILE_END／DELETE／CONFIRM 只**排隊**（decode 4 KB 棧唔可以做 FAT／cJSON），
// 由 decode loop tick 每輪套用一筆。所以「工具／指令上傳」都會自動入索引，
// 唔需要主機再叫一次 FILE_SCAN。
//
// Ring 用 heap（PSRAM 優先）而唔係 static .bss：MANQ 64 × ~240 B + FNOTE 32 × 65 B
// ≈ 17 KB；呢塊板內部 RAM 緊張（歷史 h_int 只有 ~20 KB），所以唔好再壓 .bss。
// 冇 PSRAM 都仲有 internal fallback；兩樣都失敗就明示失敗（log＋reconcile）。
// 容量係真正 MANQ_MAX／FNOTE_MAX（以前 head/tail 用 N-1 浪費一格）。
#define MANQ_MAX 64
#define FNOTE_MAX 32
#define FNOTE_LEN 64
#define QUEUE_LOCK_WAIT_MS 20
#define QUEUE_PUSH_WAIT_MS 10

typedef struct {
    uint8_t  op;                         // NC_MANIF_REC_SET／DEL／FLAG
    uint8_t  flags;
    uint32_t size;
    uint8_t  sha[32];
    char     path[PATH_MAX_LOCAL + 1];   // 正規化 logical path（帶開頭 /；NUL 結尾）
} manq_t;

typedef struct {
    char path[FNOTE_LEN];
    bool present;
} fnote_t;

static manq_t  *s_manq;
static uint16_t s_manq_head, s_manq_tail, s_manq_n;
static SemaphoreHandle_t s_manq_mtx;
static fnote_t *s_fnote;
static uint16_t s_fnote_head, s_fnote_tail, s_fnote_n;
static SemaphoreHandle_t s_fnote_mtx;

static void *ring_calloc(size_t n, size_t sz)
{
    void *p = heap_caps_calloc(n, sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p == NULL) {
        p = heap_caps_calloc(n, sz, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    return p;
}

// 入 queue（回 true＝已入；false＝filter／唔合法／滿／mutex／未就緒）。
// 失敗一律明示：log＋reconcile pending（DEL 都唔例外——overflow 之後由全量 scan
// 令 manifest 同 FS 一致，唔會靜默漏咗一筆 DEL）。
// 注意：唔可以喺度開大 stack buffer（decode 棧只有 4 KB）→ 正規化直接寫入 slot。
static bool manq_push(uint8_t op, const char *path_raw, uint32_t size,
                      const uint8_t sha[32], uint8_t flags)
{
    const char *shown = (path_raw != NULL) ? path_raw : "(null)";
    if (s_manq == NULL || s_manq_mtx == NULL) {
        ESP_LOGW(TAG, "索引 queue：未就緒（op=%u %s）→ reconcile", (unsigned)op, shown);
        reconcile_request("manq queue 未就緒");
        return false;
    }
    if (xSemaphoreTake(s_manq_mtx, pdMS_TO_TICKS(QUEUE_PUSH_WAIT_MS)) != pdTRUE) {
        ESP_LOGW(TAG, "索引 queue：mutex 取唔到（op=%u %s）→ reconcile", (unsigned)op, shown);
        reconcile_request("manq mutex 取唔到");
        return false;
    }
    if (s_manq_n >= MANQ_MAX) {
        (void)xSemaphoreGive(s_manq_mtx);
        ESP_LOGW(TAG, "索引 queue：滿（%u）→ 丟 op=%u %s → reconcile",
                 (unsigned)MANQ_MAX, (unsigned)op, shown);
        reconcile_request("manq ring 滿");
        return false;
    }
    manq_t *e = &s_manq[s_manq_head];
    memset(e, 0, sizeof(*e));
    if (!path_canon(path_raw, e->path, sizeof(e->path))) {
        (void)xSemaphoreGive(s_manq_mtx);
        ESP_LOGW(TAG, "索引 queue：路徑唔合法（op=%u %s）→ reconcile", (unsigned)op, shown);
        reconcile_request("manq 路徑唔合法");
        return false;
    }
    if (manif_name_filtered(path_basename(e->path))) {
        (void)xSemaphoreGive(s_manq_mtx);
        return false;                    // 對齊 scan：暫存／備份／manifest 自己唔入索引
    }
    e->op = op;
    e->size = size;
    e->flags = flags;
    if (sha != NULL) {
        memcpy(e->sha, sha, 32);
    }
    s_manq_head = (uint16_t)((s_manq_head + 1u) % MANQ_MAX);
    s_manq_n++;
    (void)xSemaphoreGive(s_manq_mtx);
    return true;
}

// ── firmware-created cache 檔自動入索引（經 cache_tbl file hook）──
// 以前 cfg.ncst／modes.ncst／names.ncst／layout_<mode_id:04x>.ncst 由 firmware 開機後才寫，
// 開機那次 FILE_SCAN 未見到 → WebMaster Files 要手動重建／重生才見到路徑。
// （舊版 names.ncc／layout `.ncc` 已淘汰；legacy 檔由 owner 清走＋forget，唔再由索引處理。）
// 而家 cache owner 寫完檔叫 nc_cache_tbl_note_file()，hook 只排隊；decode tick
// 讀檔算 SHA-256 → manq_push(SET) → 下一 tick append manifest → res_sync publish。
static void file_note_hook(const char *path, bool present)
{
    // 64 B stack（唔好開 192 B buffer：cache owner 可能喺 paint／UI 任務棧度叫）。
    char norm[FNOTE_LEN];
    if (!manif_logical(path, norm, sizeof norm)) {
        if (path != NULL && path[0] != '\0' &&
            !manif_name_filtered(path_basename(path))) {
            ESP_LOGW(TAG, "索引 note：路徑唔合法／太長（%s）→ reconcile", path);
            reconcile_request("note 路徑唔合法／太長");
        }
        return;                          // filter：暫存／備份／manifest 自己唔入索引
    }
    if (s_fnote == NULL || s_fnote_mtx == NULL) {
        ESP_LOGW(TAG, "索引 note：queue 未就緒（%s）→ reconcile", norm);
        reconcile_request("note queue 未就緒");
        return;
    }
    if (xSemaphoreTake(s_fnote_mtx, pdMS_TO_TICKS(QUEUE_PUSH_WAIT_MS)) != pdTRUE) {
        ESP_LOGW(TAG, "索引 note：mutex 取唔到（%s）→ reconcile", norm);
        reconcile_request("note mutex 取唔到");
        return;
    }
    bool overflow = false;
    if (s_fnote_n >= FNOTE_MAX) {        // 滿：丟最舊、保留最新；pending 令 scan 補齊
        s_fnote_tail = (uint16_t)((s_fnote_tail + 1u) % FNOTE_MAX);
        s_fnote_n--;
        overflow = true;
    }
    (void)snprintf(s_fnote[s_fnote_head].path, FNOTE_LEN, "%s", norm);
    s_fnote[s_fnote_head].present = present;
    s_fnote_head = (uint16_t)((s_fnote_head + 1u) % FNOTE_MAX);
    s_fnote_n++;
    (void)xSemaphoreGive(s_fnote_mtx);
    if (overflow) {
        ESP_LOGW(TAG, "索引 note：ring 滿（%u）→ 丟最舊、保留 %s → reconcile",
                 (unsigned)FNOTE_MAX, norm);
        reconcile_request("note ring 滿");
    }
}

static void file_note_process_one(void)
{
    if (s_fnote == NULL || s_fnote_mtx == NULL) {
        return;
    }
    if (xSemaphoreTake(s_fnote_mtx, pdMS_TO_TICKS(QUEUE_PUSH_WAIT_MS)) != pdTRUE) {
        ESP_LOGW(TAG, "索引 note：mutex 取唔到（處理）→ reconcile");
        reconcile_request("note mutex 取唔到");
        return;
    }
    if (s_fnote_n == 0) {
        (void)xSemaphoreGive(s_fnote_mtx);
        return;
    }
    fnote_t e = s_fnote[s_fnote_tail];
    s_fnote_tail = (uint16_t)((s_fnote_tail + 1u) % FNOTE_MAX);
    s_fnote_n--;
    (void)xSemaphoreGive(s_fnote_mtx);

    if (!e.present) {
        (void)manq_push(NC_MANIF_REC_DEL, e.path, 0, NULL, 0);  // cache 檔被刪 → manifest DEL
        return;
    }
    char full[FILE_FULL_MAX];
    if (!resolve_path(e.path, false, full, sizeof full)) {
        ESP_LOGW(TAG, "索引 note：resolve 失敗（%s）→ 排 DEL／reconcile", e.path);
        (void)manq_push(NC_MANIF_REC_DEL, e.path, 0, NULL, 0);
        reconcile_request("note resolve 失敗");
        return;
    }
    uint8_t sha[32];
    uint32_t size = 0;
    const sha_res_t sr = sha256_of(full, sha, &size);
    if (sr == SHA_MISSING) {
        // SET 但檔案唔存在（stat／open 失敗）：唔可以留 ghost → 推 DEL，再 reconcile。
        ESP_LOGW(TAG, "索引 note：檔案唔存在（stat 失敗）%s → 排 DEL＋reconcile", e.path);
        (void)manq_push(NC_MANIF_REC_DEL, e.path, 0, NULL, 0);
        reconcile_request("note stat 失敗");
        return;
    }
    if (sr != SHA_OK) {
        ESP_LOGW(TAG, "索引 note：SHA-256 失敗 %s → reconcile（唔寫錯 entry）", e.path);
        reconcile_request("note SHA 失敗");
        return;
    }
    (void)manq_push(NC_MANIF_REC_SET, e.path, size, sha, 0);
}

// 套用一筆（在 tick 內、已經攞到 s_lock）。append-only：只寫檔尾，唔重算全檔 CRC。
// 任何失敗（編碼／開檔／寫入／fsync／現有 manifest 壞）都明示：log＋pending，
// 但仍然 on_path_changed＋res_sync（等 owner 見到 STALE、index 狀態唔會卡死）。
static void manq_apply_one(void)
{
    if (s_manq == NULL || s_manq_mtx == NULL) {
        return;
    }
    if (xSemaphoreTake(s_manq_mtx, pdMS_TO_TICKS(QUEUE_PUSH_WAIT_MS)) != pdTRUE) {
        ESP_LOGW(TAG, "索引 queue：mutex 取唔到（套用）→ reconcile");
        reconcile_request("manq 套用 mutex 取唔到");
        return;
    }
    if (s_manq_n == 0) {
        (void)xSemaphoreGive(s_manq_mtx);
        return;
    }
    manq_t e = s_manq[s_manq_tail];
    s_manq_tail = (uint16_t)((s_manq_tail + 1u) % MANQ_MAX);
    s_manq_n--;
    (void)xSemaphoreGive(s_manq_mtx);

    bool ok = false;
    const char *why = NULL;
    bool io_locked = false;
    size_t n = 0;
    switch (e.op) {
    case NC_MANIF_REC_SET:
        n = nc_manif_rec_set(s_manrec, sizeof s_manrec, e.path, e.size, e.sha, e.flags);
        break;
    case NC_MANIF_REC_DEL:
        n = nc_manif_rec_del(s_manrec, sizeof s_manrec, e.path);
        break;
    case NC_MANIF_REC_FLAG:
        n = nc_manif_rec_flag(s_manrec, sizeof s_manrec, e.path, e.flags);
        break;
    default:
        why = "未知 op";
        break;
    }
    if (n == 0) {
        if (why == NULL) {
            why = "record 編碼失敗";
        }
        goto done;
    }
    if (!manifest_paths()) {
        why = "manifest 路徑未就緒";
        goto done;
    }
    {
        const char *base = nc_store_fs_base();
        char dir[FILE_FULL_MAX];
        if (base != NULL) {
            (void)snprintf(dir, sizeof dir, "%s/cache", base);
            (void)mkdir(dir, 0777);
        }
    }
    if (!manif_io_take()) {
        why = "manifest I/O 忙";
        goto done;
    }
    io_locked = true;
    struct stat st;
    bool exists = false;
    errno = 0;
    if (stat(s_m_path, &st) == 0) {
        if (st.st_size < NC_MANIF_HDR ||
            manif_probe_locked(false, NULL, NULL) != MANIF_OK) {
            why = "現有 manifest 損壞（header／長度）";
            goto done;
        }
        exists = true;
    } else if (errno != ENOENT) {
        why = "stat manifest 失敗";
        goto done;
    }
    FILE *f = fopen(s_m_path, exists ? "ab" : "wb");
    if (f == NULL) {
        why = "開檔失敗";
        goto done;
    }
    bool wok = true;
    if (!exists) {
        uint8_t hdr[NC_MANIF_HDR];
        const size_t hn = nc_manif_hdr(hdr, sizeof hdr);
        wok = (hn > 0) && (fwrite(hdr, 1, hn, f) == hn);
    }
    if (wok && fwrite(s_manrec, 1, n, f) != n) {
        wok = false;
    }
    if (wok && fflush(f) != 0) {
        wok = false;
    }
    if (wok && fsync(fileno(f)) != 0) {
        wok = false;
    }
    if (fclose(f) != 0) {
        wok = false;
    }
    if (wok) {
        ok = true;
    } else {
        why = "寫入／fsync 失敗";
    }

done:
    if (io_locked) {
        manif_io_give();
    }
    if (ok) {
        file_index_touch();     // manifest append 成功 → 字典 fixed FILE_INDEX touch
    }
    if (!ok) {
        ESP_LOGW(TAG, "manifest：append／套用失敗（%s；op=%u path=%s）→ 排 reconcile",
                 (why != NULL) ? why : "?", (unsigned)e.op, e.path);
        reconcile_request("append 失敗");
    }
    nc_cache_tbl_on_path_changed(e.path);
    res_mark_dirty();
    res_sync();
}

// scan 開始前清走 pending note／manq：全量 scan 會由 FS 重建，舊 queue 入面嘅
// entry 一定係 scan 之前發生（push 之前檔案已經寫完），所以 scan snapshot 一定
// 包到；反而留住佢哋喺 scan 後 replay 會用舊狀態蓋走新狀態（例如 overflow 掉咗
// 更新嗰筆）。scan 期間新到嘅 note 照排隊；overflow 會 set pending → 再 reconcile。
static void queues_reset_for_scan(void)
{
    uint16_t dropped_notes = 0;
    uint16_t dropped_manq = 0;
    if (s_fnote != NULL && s_fnote_mtx != NULL) {
        if (xSemaphoreTake(s_fnote_mtx, pdMS_TO_TICKS(QUEUE_LOCK_WAIT_MS)) == pdTRUE) {
            dropped_notes = s_fnote_n;
            s_fnote_head = 0;
            s_fnote_tail = 0;
            s_fnote_n = 0;
            (void)xSemaphoreGive(s_fnote_mtx);
        } else {
            ESP_LOGW(TAG, "索引 reconcile：note queue mutex 取唔到 → 保留 pending");
            reconcile_request("scan 清 note queue 失敗");
        }
    }
    if (s_manq != NULL && s_manq_mtx != NULL) {
        if (xSemaphoreTake(s_manq_mtx, pdMS_TO_TICKS(QUEUE_LOCK_WAIT_MS)) == pdTRUE) {
            dropped_manq = s_manq_n;
            s_manq_head = 0;
            s_manq_tail = 0;
            s_manq_n = 0;
            (void)xSemaphoreGive(s_manq_mtx);
        } else {
            ESP_LOGW(TAG, "索引 reconcile：manq queue mutex 取唔到 → 保留 pending");
            reconcile_request("scan 清 manq queue 失敗");
        }
    }
    if (dropped_notes != 0 || dropped_manq != 0) {
        ESP_LOGI(TAG, "索引 reconcile：清走 %u note／%u manq（全量 scan 覆蓋）",
                 (unsigned)dropped_notes, (unsigned)dropped_manq);
    }
}

// ═══════════════ 0x200B FILE_SCAN：增量掃描（decode loop 每輪一個檔）═══════════
//
// 為什麼唔再一次掃完：
//   · 棧：遞歸 + 逐檔 PSA SHA-256，實測峰值 ~3.1 KB（decode 棧 3 KB 時爆過一次）
//   · 時間：27 個檔實測 2.1 s，全程 block 住 decode（檔案多／大就再爆）
//   · heap：成棵 cJSON 樹
// 做法：FILE_SCAN 只「開始」；狀態（open DIR×7、路徑、輸出 FILE*）放 **PSRAM**，
// 由 decode loop 每輪 tick 做「最多一個檔」，邊行邊寫 manifest.ncst.tmp；
// 完成先 rename → 舊 manifest 一直有效（atomic），decode 期間照收指令。
#define SCAN_DEPTH_MAX (MANIFEST_MAX_DEPTH + 1)

typedef struct {
    FILE    *out;
    DIR     *dir[SCAN_DEPTH_MAX];
    char     full[SCAN_DEPTH_MAX][FILE_FULL_MAX];
    char     rel[SCAN_DEPTH_MAX][PATH_MAX_LOCAL];
    char     ch_full[FILE_FULL_MAX];
    char     ch_rel[PATH_MAX_LOCAL];
    uint32_t count;
    uint32_t ticks;              // tick 次數（診斷）
    uint64_t busy_us;            // tick 內實際工作時間（診斷）
    uint32_t max_tick_us;        // 最長一個 tick（診斷）
    uint32_t scan_req;           // scan 開始時嘅 reconcile request seq
    uint8_t  depth;              // 開着的 DIR 數（0 = 完成）
    bool     write_err;
    bool     scan_err;           // 讀取／stat／SHA 失敗：唔可以寫殘缺 manifest
} file_scan_t;

static file_scan_t *s_scan;           // PSRAM；NULL = 冇掃描
static SemaphoreHandle_t s_scan_mtx;  // 兩個 decode 都可能 tick
static SemaphoreHandle_t s_scan_ctl_mtx;  // 保護 scan 開始／狀態轉換（兩個 decode 同時想 scan）

typedef enum {
    SCAN_STARTED = 0,
    SCAN_RUNNING,       // 已經有 scan 進行中（唔算失敗）
    SCAN_FAILED,        // 今次開唔到（配置／開檔／opendir 失敗）
} scan_start_t;

static bool scan_running(void)
{
    return s_scan != NULL;
}

static bool scan_skip_name(const char *name)
{
    // 同 note／manq 用同一個 filter：暫存／備份／索引檔自己唔入索引。
    return manif_name_filtered(name);
}

static void scan_finish(bool ok)
{
    file_scan_t *s = s_scan;
    if (s == NULL) {
        return;
    }
    if (s->out != NULL) {
        if (fflush(s->out) != 0) {
            ok = false;
        }
        if (ok && fsync(fileno(s->out)) != 0) {
            ok = false;
        }
        if (fclose(s->out) != 0) {
            ok = false;
        }
        s->out = NULL;
    }
    for (uint8_t i = 0; i < SCAN_DEPTH_MAX; i++) {
        if (s->dir[i] != NULL) {
            closedir(s->dir[i]);
            s->dir[i] = NULL;
        }
    }
    if (ok) {
        if (!manif_io_take()) {
            ESP_LOGW(TAG, "FILE_SCAN：manifest I/O 忙，未能 commit（舊 manifest 保留）");
            ok = false;
        } else {
            (void)remove(s_m_path);       // FATFS rename 唔會覆蓋
            if (rename(s_m_tmp, s_m_path) != 0) {
                ok = false;
                ESP_LOGW(TAG, "FILE_SCAN：rename %s → %s 失敗", s_m_tmp, s_m_path);
            }
            manif_io_give();
        }
    }
    if (ok) {
        // 舊版 manifest 放 FS 根（JSON）；已經有 NCMANIF 就唔再需要佢。
        const char *base = nc_store_fs_base();
        if (base != NULL) {
            char legacy[FILE_FULL_MAX];
            const int ln = snprintf(legacy, sizeof legacy, "%s/manifest.json", base);
            if (ln > 0 && (size_t)ln < sizeof(legacy)) {
                (void)remove(legacy);
            }
        }
    } else {
        (void)remove(s_m_tmp);            // 失敗：舊 manifest 完整保留（唔寫殘缺檔）
    }
    const uint32_t count = s->count;
    const uint32_t ticks = s->ticks;
    const uint32_t busy_ms = (uint32_t)(s->busy_us / 1000);
    const uint32_t max_ms = s->max_tick_us / 1000;
    const uint32_t scan_req = s->scan_req;
    const bool was_read_err = s->scan_err;
    // 先處理 reconcile／boot 狀態，再清 s_scan：避免另一個 decode tick 喺空檔
    // 見到 pending 再開一個重複 scan。狀態處理完先 free（冇 tick 會拎到 freed ptr）。
    if (ok) {
        // 只有新 manifest 真正 rename 成功先算 boot done／ack reconcile。
        s_manif_boot_done = true;
        reconcile_ack(scan_req);
        reconcile_reset_backoff();
        file_index_touch();     // scan 重建成功 → 字典 fixed FILE_INDEX touch
    } else {
        reconcile_request("FILE_SCAN 失敗（舊 manifest 保留）");
        reconcile_backoff(esp_timer_get_time());
    }
    s_scan = NULL;
    heap_caps_free(s);

    if (ok) {
        ESP_LOGI(TAG, "FILE_SCAN 完成：%u 個檔，manifest 已寫入（tick=%u、busy=%lu ms、max=%lu ms）",
                 (unsigned)count, (unsigned)ticks, (unsigned long)busy_ms,
                 (unsigned long)max_ms);
    } else {
        ESP_LOGW(TAG, "FILE_SCAN 失敗（%s）：保留舊 manifest（tick=%u、busy=%lu ms、max=%lu ms）",
                 was_read_err ? "讀取／stat／SHA 失敗" : "寫入失敗",
                 (unsigned)ticks, (unsigned long)busy_ms, (unsigned long)max_ms);
    }
    s_res_pub_done = false;     // 強制 publish 一次（compaction 後 size／key 可能撞返）
    res_mark_dirty();
    res_sync();
}

static scan_start_t scan_begin(void)
{
    if (s_scan_ctl_mtx != NULL &&
        xSemaphoreTake(s_scan_ctl_mtx, pdMS_TO_TICKS(100)) != pdTRUE) {
        ESP_LOGW(TAG, "FILE_SCAN：取得 control mutex 失敗");
        return SCAN_FAILED;
    }
    scan_start_t res = SCAN_FAILED;
    if (s_scan != NULL) {
        ESP_LOGW(TAG, "FILE_SCAN：上一次未完成");
        res = SCAN_RUNNING;
        goto out;
    }
    if (!nc_store_app_ready()) {
        ESP_LOGW(TAG, "FILE_SCAN：FAT 唔係 app mode");
        goto out;
    }
    const char *base = nc_store_fs_base();
    if (base == NULL || !manifest_paths()) {
        ESP_LOGW(TAG, "FILE_SCAN：路徑未就緒");
        goto out;
    }
    file_scan_t *s = heap_caps_calloc(1, sizeof(*s), MALLOC_CAP_SPIRAM);
    if (s == NULL) {
        s = heap_caps_calloc(1, sizeof(*s), MALLOC_CAP_INTERNAL);
    }
    if (s == NULL) {
        ESP_LOGW(TAG, "FILE_SCAN：狀態配置失敗");
        goto out;
    }
    {
        char cache_dir[FILE_FULL_MAX];
        (void)snprintf(cache_dir, sizeof cache_dir, "%s/cache", base);
        (void)mkdir(cache_dir, 0777);     // 空目錄唔會入 FAT 映像
    }
    s->out = fopen(s_m_tmp, "w+b");       // w+b：寫完 header 仍可 append records
    if (s->out == NULL) {
        ESP_LOGW(TAG, "FILE_SCAN：開唔到 %s（errno=%d）", s_m_tmp, errno);
        heap_caps_free(s);
        goto out;
    }
    {
        uint8_t hdr[NC_MANIF_HDR];
        const size_t hn = nc_manif_hdr(hdr, sizeof hdr);
        if (hn == 0 || fwrite(hdr, 1, hn, s->out) != hn) {
            ESP_LOGW(TAG, "FILE_SCAN：寫 header 失敗");
            (void)fclose(s->out);
            s->out = NULL;
            (void)remove(s_m_tmp);
            heap_caps_free(s);
            goto out;
        }
    }
    DIR *d = opendir(base);
    if (d == NULL) {
        ESP_LOGW(TAG, "FILE_SCAN：opendir(%s) 失敗（errno=%d）", base, errno);
        if (s->out != NULL) {
            (void)fclose(s->out);
        }
        (void)remove(s_m_tmp);
        heap_caps_free(s);
        goto out;
    }
    (void)snprintf(s->full[0], sizeof(s->full[0]), "%s", base);
    s->rel[0][0] = '\0';
    s->dir[0] = d;
    s->depth = 1;
    s->scan_req = reconcile_req_snapshot();
    queues_reset_for_scan();              // scan snapshot 一定新過所有已排隊 entry
    s_scan = s;
    ESP_LOGI(TAG, "FILE_SCAN 開始（增量，一個 tick 一個檔）");
    res = SCAN_STARTED;

out:
    if (s_scan_ctl_mtx != NULL) {
        (void)xSemaphoreGive(s_scan_ctl_mtx);
    }
    return res;
}

// decode loop 每輪叫一次：最多處理一個檔（或幾個目錄項）；唔會長時間 block。
void nc_file_scan_tick(void)
{
    nc_mode_catalog_tick();               // 模式目錄：dirty 就最多每 2 s 落盤一次
    res_sync();                           // res_index：manifest 有變就 publish（throttled）
    if (s_scan == NULL) {
        const int64_t now = esp_timer_get_time();
        if (!s_manif_boot_done) {
            // 開機第一次：先驗現有 manifest（header＋逐筆 CRC）。壞／缺失／半截／
            // 只有 header（舊版失敗 scan 嘅產物）→ 自動 scan 重建。
            // boot_done 只喺「現有 manifest 通過 header＋逐筆 CRC 驗證」或者
            // 「scan 真正成功（新 manifest rename 完成）」之後 set；舊 bug 係
            // 叫 scan_begin 之前就 set true，scan 失敗之後永遠唔再重建。
            if (!nc_store_app_ready() || !manifest_paths()) {
                return;
            }
            if (now < reconcile_retry_at()) {
                return;
            }
            uint32_t key = 0;
            size_t fsize = 0;
            const manif_state_t ms = manif_probe(true, &key, &fsize);
            if (ms == MANIF_BUSY) {
                return;                   // 另一個任務正喺寫 manifest：下一 tick 再驗
            }
            if (ms == MANIF_OK && fsize > NC_MANIF_HDR) {
                s_manif_boot_done = true;
                file_index_touch();     // 開機驗證 OK（load 到現成 manifest）→ 字典 touch
                res_mark_dirty();
                res_sync();
                ESP_LOGI(TAG, "NCMANIF 開機驗證 OK：%s（%u B）", s_m_path, (unsigned)fsize);
                return;
            }
            if (ms == MANIF_OK) {
                ESP_LOGW(TAG, "NCMANIF 只有 header（0 筆）→ 自動 scan 重建");
            } else {
                ESP_LOGW(TAG, "NCMANIF %s（%s）→ 自動 scan 重建", manif_state_name(ms), s_m_path);
            }
            if (scan_begin() == SCAN_FAILED) {
                reconcile_request("開機 scan 啟動失敗");
                reconcile_backoff(now);
            }
            return;
        }
        if (reconcile_pending()) {
            // 有 pending：先全量 scan 重建（scan_begin 會清走舊 queue）。
            if (!nc_store_app_ready()) {
                return;
            }
            if (now < reconcile_retry_at()) {
                return;
            }
            if (scan_begin() == SCAN_FAILED) {
                reconcile_backoff(now);
            }
            return;
        }
        if (!nc_store_app_ready()) {
            return;                           // USB／唯讀：寫唔到 manifest，notes 排隊先
        }
        // firmware-created cache 檔：note → 讀檔算 SHA → manq；再由下面 append。
        file_note_process_one();
        // manifest 自動記錄：冇 scan 進行時，每輪套用一筆（有 s_lock 保護）。
        // 有 scan 就等它寫完再套用，避免 append 被 rename 蓋走。
        if (s_manq_n != 0 && lock_try()) {
            manq_apply_one();
            lock_release();
        }
        return;
    }
    if (s_scan_mtx != NULL && xSemaphoreTake(s_scan_mtx, 0) != pdTRUE) {
        return;                           // 另一個 decode 正在 tick
    }
    file_scan_t *s = s_scan;
    if (s != NULL && s->depth > 0 && lock_try()) {
        const int64_t t_tick0 = esp_timer_get_time();
        bool wrote = false;
        for (int guard = 0; guard < 16 && !wrote && s->depth > 0; guard++) {
            const uint8_t d = (uint8_t)(s->depth - 1);
            DIR *dir = s->dir[d];
            if (dir == NULL) {
                ESP_LOGW(TAG, "FILE_SCAN：dir[%u] 無故係 NULL → scan error", (unsigned)d);
                s->scan_err = true;
                break;
            }
            errno = 0;
            struct dirent *ent = readdir(dir);
            if (ent == NULL) {                 // 這個目錄行完（或者 readdir 出錯）
                if (errno != 0) {
                    ESP_LOGW(TAG, "FILE_SCAN：readdir(%s) 失敗（errno=%d）→ scan error",
                             s->full[d], errno);
                    s->scan_err = true;
                    break;
                }
                closedir(dir);
                s->dir[d] = NULL;
                s->depth--;
                continue;
            }
            const char *nm = ent->d_name;
            if (scan_skip_name(nm)) {
                continue;
            }
            const int cn = snprintf(s->ch_full, sizeof(s->ch_full), "%s/%s", s->full[d], nm);
            const int rn = snprintf(s->ch_rel, sizeof(s->ch_rel), "%s/%s", s->rel[d], nm);
            if (cn <= 0 || (size_t)cn >= sizeof(s->ch_full) ||
                rn <= 0 || (size_t)rn >= sizeof(s->ch_rel)) {
                // 超過 manifest 路徑上限：format 裝唔落；明示跳過（唔係靜默）但唔好
                // 令 scan 永遠失敗（否則一有個長名檔就成個索引卡死）。
                ESP_LOGW(TAG, "FILE_SCAN：路徑太長（>%u），跳過 %s/%s",
                         (unsigned)PATH_MAX_LOCAL, s->full[d], nm);
                continue;
            }
            struct stat st;
            if (stat(s->ch_full, &st) != 0) {
                ESP_LOGW(TAG, "FILE_SCAN：stat 失敗 %s（errno=%d）→ scan error",
                         s->ch_full, errno);
                s->scan_err = true;
                break;
            }
            if (S_ISDIR(st.st_mode)) {
                if (s->depth < SCAN_DEPTH_MAX) {
                    DIR *nd = opendir(s->ch_full);
                    if (nd == NULL) {
                        // 2026-12-22：stat 話係目錄但 opendir 失敗（FAT 壞 entry／怪名）→
                        // 以前會 scan error → 整個 scan 失敗 → NCMANIF 永遠缺失 → 每 30 s
                        // 重掃風暴（busy 300–400 ms，effect tick 超支）。跳過呢個 entry 繼續，
                        // 其餘檔案照建 manifest；唔好為一個壞目錄卡死全盤索引。
                        ESP_LOGW(TAG, "FILE_SCAN：opendir(%s) 失敗（errno=%d）→ 跳過此目錄（壞 entry）",
                                 s->ch_full, errno);
                        continue;
                    }
                    (void)snprintf(s->full[s->depth], sizeof(s->full[0]), "%s", s->ch_full);
                    (void)snprintf(s->rel[s->depth], sizeof(s->rel[0]), "%s", s->ch_rel);
                    s->dir[s->depth] = nd;
                    s->depth++;
                } else {
                    // 超過 depth 上限：跳過（明示）但唔令 scan 永久失敗。
                    ESP_LOGW(TAG, "FILE_SCAN：目錄太深（>%u），跳過 %s",
                             (unsigned)MANIFEST_MAX_DEPTH, s->ch_full);
                }
                continue;
            }
            if (!S_ISREG(st.st_mode)) {
                continue;
            }
            uint8_t sha[32] = {0};
            uint32_t fsize = 0;
            const sha_res_t sr = sha256_of(s->ch_full, sha, &fsize);
            if (sr != SHA_OK) {
                // SHA／讀取失敗唔可以靜默跳過再寫一份殘缺 manifest：當 scan error，
                // 保留舊 manifest，backoff 之後再試。
                ESP_LOGW(TAG, "FILE_SCAN：SHA-256 失敗 %s（%s）→ scan error，保留舊 manifest",
                         s->ch_full, (sr == SHA_MISSING) ? "檔案消失／開唔到" : "讀取／hash 失敗");
                s->scan_err = true;
                break;
            }
            char bak[FILE_AUX_MAX];
            bool pending = false;
            const int bn = snprintf(bak, sizeof(bak), "%s.bak", s->ch_full);
            struct stat bst;
            errno = 0;
            if (bn > 0 && (size_t)bn < sizeof(bak)) {
                if (stat(bak, &bst) == 0) {
                    pending = true;
                } else if (errno != ENOENT) {
                    ESP_LOGW(TAG, "FILE_SCAN：stat .bak 失敗 %s（errno=%d）→ scan error",
                             bak, errno);
                    s->scan_err = true;
                    break;
                }
            }
            const size_t rn2 = nc_manif_rec_set(s_manrec, sizeof s_manrec, s->ch_rel,
                                                fsize, sha,
                                                pending ? NC_MANIF_FLAG_PENDING : 0);
            if (rn2 == 0 || s->out == NULL || fwrite(s_manrec, 1, rn2, s->out) != rn2) {
                ESP_LOGW(TAG, "FILE_SCAN：寫 record 失敗（%s）→ scan error", s->ch_rel);
                s->write_err = true;
                break;
            }
            s->count++;
            wrote = true;
        }
        lock_release();
        const uint32_t dt = (uint32_t)(esp_timer_get_time() - t_tick0);
        s->ticks++;
        s->busy_us += dt;
        if (dt > s->max_tick_us) {
            s->max_tick_us = dt;
        }
        if (s->depth == 0 || s->write_err || s->scan_err) {
            scan_finish(!s->write_err && !s->scan_err);
        }
    }
    if (s_scan_mtx != NULL) {
        xSemaphoreGive(s_scan_mtx);
    }
}

static void on_file_scan(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)ctx;
    const uint8_t target = (f->len >= 1) ? f->data[0] : 0;
    if (target != 0) {
        ESP_LOGW(TAG, "FILE_SCAN target=%u：SD 掃描 v1 未支援", (unsigned)target);
        return;
    }
    if (s_scan != NULL) {
        ESP_LOGW(TAG, "FILE_SCAN：上一次未完成");
        return;
    }
    if (scan_begin() == SCAN_FAILED) {
        reconcile_request_now("FILE_SCAN 啟動失敗");
    }
}

// ── 0x2005 FILE_QUERY ──
static void on_file_query(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    char req[PATH_MAX_LOCAL] = {0};
    if (rd_str(f->data, f->len, req, sizeof(req)) == 0) {
        send_error(ctx, 0, "");
        return;
    }

    char full[PATH_MAX_LOCAL];
    // /sd/… 走 SD（裝置端掛載點就是 /sd，唔使再加前綴）。
    // 主機持有那張卡時裝置讀不到 —— 明確回 busy，唔好假裝有答案。
    const bool is_sd = (strncmp(req, NC_STORE_SD_MOUNT "/", sizeof(NC_STORE_SD_MOUNT)) == 0);
    if (is_sd) {
        if (nc_store_sd_on_usb()) {
            ESP_LOGW(TAG, "FILE_QUERY(%s)：SD 由主機持有", req);
            send_error(ctx, 1, req);
            return;
        }
        snprintf(full, sizeof(full), "%s", req);
    } else if (!map_path(req, full, sizeof(full))) {
        ESP_LOGW(TAG, "FILE_QUERY(%s) 讀不到（mode=%s）", req, nc_store_mode_name());
        send_error(ctx, 1, req);
        return;
    }

    struct stat st;
    const bool exists = (stat(full, &st) == 0) && S_ISREG(st.st_mode);
    uint8_t sha[32] = {0};
    uint32_t size = 0;

    if (exists) {
        size = (uint32_t)st.st_size;
        if (sha256_of(full, sha, NULL) != SHA_OK) {
            ESP_LOGW(TAG, "sha256 失敗：%s", full);
        }
    }

    uint8_t b[1 + 32 + 4 + 2 + PATH_MAX_LOCAL + 4 + 1];
    size_t n = 0;
    b[n++] = exists ? 1 : 0;
    memcpy(b + n, sha, 32);
    n += 32;
    n += wr_u32(b + n, size);
    n += wr_str(b + n, req);
    n += wr_u32(b + n, is_sd ? 0 : free_bytes());
    // pending：主機擁有 FAT 時，答案來自唯讀視圖 → 可能過期或半截
    b[n++] = is_sd ? 0 : (nc_store_app_ready() ? 0 : 1);   // SD 讀的是真值，不是唯讀視圖
    send_payload(ctx, FILE_QUERY_RSP, b, n);

    ESP_LOGI(TAG, "FILE_QUERY %s → exists=%d size=%u（%s）", req,
             (int)exists, (unsigned)size, nc_store_app_ready() ? "app" : "ro");
}

// ── 0x2001 FILE_BEGIN ──
static void on_file_begin(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    char req[PATH_MAX_LOCAL];
    char full[FILE_FULL_MAX];
    char temp[FILE_FULL_MAX];
    uint16_t id = 0;
    uint16_t chunk = 0;
    uint32_t total = 0;

    if (!lock_acquire()) {
        send_error_kind(ctx, "err_busy", "", 0, 0);
        return;
    }

    if (s_sess.active) {
        // 上一條連線斷咗、冇 END：30 秒後自動放棄，唔好永遠 busy。
        if ((esp_timer_get_time() - s_sess.last_us) > 30000000LL) {
            sess_abort();
        } else {
            send_error_kind(ctx, "err_busy", "", 0, 0);
            goto out;
        }
    }
    memset(req, 0, sizeof req);
    if (f->len < 40 || rd_str(f->data + 40, (size_t)f->len - 40, req, sizeof req) == 0) {
        send_error_kind(ctx, "err_write_fail", "", 0, 0);
        goto out;
    }
    id = rd_u16(f->data);
    total = rd_u32(f->data + 2);
    chunk = rd_u16(f->data + 6);

    if (!nc_store_app_ready()) {
        send_error_kind(ctx, "err_busy", req, 0, 0);
        goto out;
    }
    if (!resolve_path(req, true, full, sizeof full)) {
        send_error_kind(ctx, "err_write_fail", req, 0, 0);
        goto out;
    }
    if (chunk == 0 || chunk > FILE_CHUNK_MAX) {
        send_error_kind(ctx, "err_write_fail", req, 0, 0);
        goto out;
    }
    if (total > 0) {
        const uint32_t fb = free_bytes();
        if (fb > 0 && total > fb) {
            send_error_kind(ctx, "err_no_space", req, 0, 0);
            goto out;
        }
    }
    const int tn = snprintf(temp, sizeof temp, "%s.part", full);
    if (tn <= 0 || (size_t)tn >= sizeof temp) {
        send_error_kind(ctx, "err_write_fail", req, 0, 0);
        goto out;
    }

    FILE *fp = fopen(temp, "wb");
    if (fp == NULL) {
        send_error_kind(ctx, "err_write_fail", req, 0, 0);
        goto out;
    }

    memset(&s_sess, 0, sizeof s_sess);
    if (psa_hash_setup(&s_sess.sha, PSA_ALG_SHA_256) != PSA_SUCCESS) {
        fclose(fp);
        remove(temp);
        send_error_kind(ctx, "err_write_fail", req, 0, 0);
        goto out;
    }
    s_sess.active = true;
    s_sess.id = id;
    s_sess.total = total;
    s_sess.chunk = chunk;
    s_sess.f = fp;
    s_sess.sha_active = true;
    s_sess.last_us = esp_timer_get_time();
    memcpy(s_sess.sha_expect, f->data + 8, 32);
    snprintf(s_sess.path, sizeof s_sess.path, "%s", req);
    snprintf(s_sess.full, sizeof s_sess.full, "%s", full);
    snprintf(s_sess.temp, sizeof s_sess.temp, "%s", temp);

    ESP_LOGI(TAG, "FILE_BEGIN %s → %s（%u B，chunk %u）",
             req, temp, (unsigned)total, (unsigned)chunk);
    {
        uint8_t b[6];
        b[0] = (uint8_t)id;
        b[1] = (uint8_t)(id >> 8);
        wr_u32(b + 2, 0);
        send_payload(ctx, FILE_ACK, b, sizeof b);
    }

out:
    lock_release();
}

// ── 0x2002 FILE_CHUNK ──
static void on_file_chunk(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    uint16_t id = 0;
    uint32_t off = 0;
    const uint8_t *data = NULL;
    size_t n = 0;

    if (!lock_acquire()) {
        send_error_kind(ctx, "err_busy", "", 0, 0);
        return;
    }

    if (!s_sess.active) {
        send_error_kind(ctx, "err_not_active", "", 0, 0);
        goto out;
    }
    if (f->len < 6) {
        send_error_kind(ctx, "err_write_fail", s_sess.path, 0, s_sess.written);
        goto out;
    }
    id = rd_u16(f->data);
    off = rd_u32(f->data + 2);
    data = f->data + 6;
    n = (size_t)f->len - 6;

    if (id != s_sess.id) {
        send_error_kind(ctx, "err_id_mismatch", s_sess.path, 0, s_sess.written);
        goto out;
    }
    if (off != s_sess.written) {
        send_error_kind(ctx, "err_offset_mismatch", s_sess.path, off, s_sess.written);
        goto out;
    }
    if ((uint64_t)s_sess.written + n > s_sess.total) {
        send_error_kind(ctx, "err_write_fail", s_sess.path, off, s_sess.written);
        goto out;
    }
    if (n > 0) {
        if (fwrite(data, 1, n, s_sess.f) != n ||
            psa_hash_update(&s_sess.sha, data, n) != PSA_SUCCESS) {
            ESP_LOGE(TAG, "FILE_CHUNK 寫入失敗 @%u", (unsigned)off);
            sess_abort();
            send_error_kind(ctx, "err_write_fail", "", off, 0);
            goto out;
        }
        s_sess.written += (uint32_t)n;
    }
    s_sess.last_us = esp_timer_get_time();

    {
        uint8_t b[6];
        b[0] = (uint8_t)id;
        b[1] = (uint8_t)(id >> 8);
        wr_u32(b + 2, off);
        send_payload(ctx, FILE_ACK, b, sizeof b);
    }

out:
    lock_release();
}

// ── 0x2003 FILE_END ──
static void on_file_end(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    // 注意 stack：decode 任務棧只有 4 KB。req 直接借 s_sess.path，.bak 用 static，
    // stacked 只剩 digest 32 B —— 之前 192+216 B 會令 manifest 更新時爆棧（rst=4）。
    uint8_t digest[32] = {0};
    size_t olen = 0;
    bool ok = false;
    uint16_t id = 0;

    if (!lock_acquire()) {
        send_error_kind(ctx, "err_busy", "", 0, 0);
        return;
    }

    if (!s_sess.active) {
        send_error_kind(ctx, "err_not_active", "", 0, 0);
        goto out;
    }
    const char *req = s_sess.path;
    if (f->len >= 2) {
        id = rd_u16(f->data);
        if (id != s_sess.id) {
            send_error_kind(ctx, "err_id_mismatch", req, 0, s_sess.written);
            goto out;
        }
    }

    if (s_sess.f != NULL) {
        fclose(s_sess.f);
        s_sess.f = NULL;
    }
    if (s_sess.written != s_sess.total) {
        ESP_LOGW(TAG, "FILE_END %s：written=%u total=%u", req,
                 (unsigned)s_sess.written, (unsigned)s_sess.total);
        sess_abort();
        send_error_kind(ctx, "err_write_fail", req, 0, 0);
        goto out;
    }
    if (!s_sess.sha_active ||
        psa_hash_finish(&s_sess.sha, digest, sizeof digest, &olen) != PSA_SUCCESS ||
        olen != sizeof digest) {
        sess_abort();
        send_error_kind(ctx, "err_sha_mismatch", req, 0, 0);
        goto out;
    }
    s_sess.sha_active = false;

    if (memcmp(digest, s_sess.sha_expect, 32) != 0) {
        ESP_LOGW(TAG, "FILE_END %s：SHA 不符", req);
        sess_abort();
        send_error_kind(ctx, "err_sha_mismatch", req, 0, 0);
        goto out;
    }

    ok = true;
    const int bn = snprintf(s_end_bak, sizeof s_end_bak, "%s.bak", s_sess.full);
    if (bn <= 0 || (size_t)bn >= sizeof s_end_bak) {
        ok = false;
    }
    struct stat st;
    if (ok && stat(s_sess.full, &st) == 0) {
        remove(s_end_bak);
        if (rename(s_sess.full, s_end_bak) != 0) {
            ok = false;
        }
    }
    if (ok && rename(s_sess.temp, s_sess.full) != 0) {
        // 換唔到新檔：試把 .bak 還原
        if (stat(s_end_bak, &st) == 0) {
            rename(s_end_bak, s_sess.full);
        }
        ok = false;
    }
    if (!ok) {
        ESP_LOGE(TAG, "FILE_END %s：commit 失敗", req);
        sess_abort();
        send_error_kind(ctx, "err_write_fail", req, 0, 0);
        goto out;
    }

    ESP_LOGI(TAG, "FILE_END %s ok（%u B）", req, (unsigned)s_sess.total);
    // 自動記錄（2026-12-07）：handler 只排隊，tick 才寫 NCMANIF；
    // 上傳完唔使再叫 FILE_SCAN，索引即時反映（.bak 仍在 → pending=1）。
    {
        struct stat bst;
        const bool pending = (stat(s_end_bak, &bst) == 0);
        manq_push(NC_MANIF_REC_SET, req, (uint32_t)s_sess.total, digest,
                  pending ? NC_MANIF_FLAG_PENDING : 0);
    }
    send_query(ctx, req, digest);
    memset(&s_sess, 0, sizeof s_sess);   // send_query 之後才清，req 指向 s_sess.path

out:
    lock_release();
}

// ── 0x2007 FILE_READ ──
static void on_file_read(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    char req[PATH_MAX_LOCAL];
    char full[FILE_FULL_MAX];
    uint32_t off = 0;
    uint16_t want = 0;
    uint8_t *out = NULL;
    FILE *fp = NULL;
    size_t n = 0;

    memset(req, 0, sizeof req);
    const size_t used = rd_str(f->data, f->len, req, sizeof req);
    if (used == 0 || f->len < used + 6) {
        send_error_kind(ctx, "err_write_fail", "", 0, 0);
        return;
    }
    off = rd_u32(f->data + used);
    want = rd_u16(f->data + used + 4);
    if (want > FILE_CHUNK_MAX) {
        want = FILE_CHUNK_MAX;
    }

    if (!lock_acquire()) {
        send_error_kind(ctx, "err_busy", req, 0, 0);
        return;
    }
    out = malloc(6 + (size_t)want);
    if (out == NULL) {
        send_error_kind(ctx, "err_write_fail", req, 0, 0);
        goto out;
    }
    out[0] = 0;
    out[1] = 0;
    wr_u32(out + 2, off);

    if (resolve_path(req, false, full, sizeof full)) {
        fp = fopen(full, "rb");
    }
    if (fp != NULL) {
        if (fseek(fp, (long)off, SEEK_SET) == 0) {
            n = fread(out + 6, 1, want, fp);
        }
        fclose(fp);
    } else {
        ESP_LOGW(TAG, "FILE_READ %s：開唔到", req);
    }

    send_payload(ctx, FILE_CHUNK, out, 6 + n);

out:
    free(out);
    lock_release();
}

// ── 0x2009 FILE_DELETE ──
// 0x200C FILE_MKDIR：建目錄（連父目錄）。payload = path（str_u16）。
static bool mkdir_p(const char *path)
{
    char tmp[FILE_FULL_MAX];
    snprintf(tmp, sizeof tmp, "%s", path);
    for (char *p = tmp + 1; *p != '\0'; p++) {
        if (*p == '/') {
            *p = '\0';
            (void)mkdir(tmp, 0777);
            *p = '/';
        }
    }
    if (mkdir(tmp, 0777) == 0) {
        return true;
    }
    struct stat st;
    return stat(tmp, &st) == 0 && S_ISDIR(st.st_mode);
}

static void on_file_mkdir(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    static char req[PATH_MAX_LOCAL];
    static char full[FILE_FULL_MAX];
    memset(req, 0, sizeof req);
    if (rd_str(f->data, f->len, req, sizeof req) == 0) {
        send_error_kind(ctx, "err_write_fail", "", 0, 0);
        return;
    }
    if (!lock_acquire()) {
        send_error_kind(ctx, "err_busy", req, 0, 0);
        return;
    }
    if (!resolve_path(req, false, full, sizeof full)) {
        send_error_kind(ctx, "err_write_fail", req, 0, 0);
        lock_release();
        return;
    }
    const bool ok = mkdir_p(full);
    lock_release();
    if (!ok) {
        send_error_kind(ctx, "err_write_fail", req, 0, 0);
        return;
    }
    char msg[PATH_MAX_LOCAL + 16];
    snprintf(msg, sizeof msg, "mkdir %s", req);
    ack(ctx, true, msg);
}

static void on_file_delete(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    // decode 只有 4 KB 棧：這三條路徑改放 static（s_lock 已序列化）。
    static char req[PATH_MAX_LOCAL];
    static char full[FILE_FULL_MAX];
    static char aux[FILE_AUX_MAX];
    static char logical[PATH_MAX_LOCAL + 1];
    struct stat st;

    memset(req, 0, sizeof req);
    if (rd_str(f->data, f->len, req, sizeof req) == 0) {
        send_error_kind(ctx, "err_write_fail", "", 0, 0);
        return;
    }
    if (!lock_acquire()) {
        send_error_kind(ctx, "err_busy", req, 0, 0);
        return;
    }
    if (!resolve_path(req, true, full, sizeof full)) {
        send_error_kind(ctx, "err_busy", req, 0, 0);
        goto out;
    }
    if (stat(full, &st) == 0 && S_ISDIR(st.st_mode)) {
        send_error_kind(ctx, "err_write_fail", req, 0, 0);
        goto out;
    }
    remove(full);
    if (stat(full, &st) == 0) {
        send_error_kind(ctx, "err_write_fail", req, 0, 0);   // 刪唔到（FAT／權限）
        goto out;
    }
    snprintf(aux, sizeof aux, "%s.bak", full);
    remove(aux);
    snprintf(aux, sizeof aux, "%s.part", full);
    remove(aux);
    if (path_canon(req, logical, sizeof logical) &&
        strcmp(logical, "/cache/manifest.ncst") == 0) {
        // 刪索引檔唔係普通 cache DEL：如果 push DEL，manq 會喺冇 manifest 時
        // 寫返 header＋DEL stub（永遠都「重建」唔到真正清單）。改為令下次 tick
        // 嘅開機檢查見到 manifest 唔存在 → 自動全量 scan 重建 header＋records。
        s_manif_boot_done = false;
        reconcile_request_now("manifest 被刪");
        s_res_pub_done = false;
        res_mark_dirty();
        ESP_LOGW(TAG, "索引檔被刪：%s → 下次 tick 自動 scan 重建", logical);
    } else {
        (void)manq_push(NC_MANIF_REC_DEL, req, 0, NULL, 0);   // 自動記錄：刪除
    }
    send_query(ctx, req, NULL);

out:
    lock_release();
}

// ── 0x2008 FILE_CONFIRM ──
static void on_file_confirm(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    static char req[PATH_MAX_LOCAL];
    static char full[FILE_FULL_MAX];
    static char bak[FILE_AUX_MAX];

    memset(req, 0, sizeof req);
    if (rd_str(f->data, f->len, req, sizeof req) == 0) {
        send_error_kind(ctx, "err_write_fail", "", 0, 0);
        return;
    }
    if (!lock_acquire()) {
        send_error_kind(ctx, "err_busy", req, 0, 0);
        return;
    }
    if (!resolve_path(req, true, full, sizeof full)) {
        send_error_kind(ctx, "err_busy", req, 0, 0);
        goto out;
    }
    snprintf(bak, sizeof bak, "%s.bak", full);
    struct stat st;
    if (stat(bak, &st) == 0 && remove(bak) != 0) {
        send_error_kind(ctx, "err_write_fail", req, 0, 0);
        goto out;
    }
    manq_push(NC_MANIF_REC_FLAG, req, 0, NULL, 0);  // 自動記錄：確認（pending=0）
    send_query(ctx, req, NULL);

out:
    lock_release();
}

// ── 0x200A FILE_UNDO ──
static void on_file_undo(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    static char req[PATH_MAX_LOCAL];
    static char full[FILE_FULL_MAX];
    static char bak[FILE_AUX_MAX];
    struct stat st;

    memset(req, 0, sizeof req);
    if (rd_str(f->data, f->len, req, sizeof req) == 0) {
        send_error_kind(ctx, "err_write_fail", "", 0, 0);
        return;
    }
    if (!lock_acquire()) {
        send_error_kind(ctx, "err_busy", req, 0, 0);
        return;
    }
    if (!resolve_path(req, true, full, sizeof full)) {
        send_error_kind(ctx, "err_busy", req, 0, 0);
        goto out;
    }
    snprintf(bak, sizeof bak, "%s.bak", full);
    bool rescan = false;
    if (stat(bak, &st) == 0) {
        remove(full);
        if (rename(bak, full) != 0) {
            send_error_kind(ctx, "err_write_fail", req, 0, 0);
            goto out;
        }
        rescan = true;                 // 內容變返舊版：sha 唔知 → 全量重建索引
    }
    send_query(ctx, req, NULL);
    lock_release();
    if (rescan && scan_begin() != SCAN_STARTED) {
        reconcile_request_now("UNDO 後重掃啟動失敗");
    }
    return;

out:
    lock_release();
}

// ── 0x1104 STATUS_ACK（FILE_MKDIR 0x200C 的回覆；STATUS_SET 已搬 status_action）──
// 指令表：靜態宣告（加一條 = 多一行）
static const nc_action_t s_file_actions[] = {
    { FILE_BEGIN,   on_file_begin,   "file" },
    { FILE_CHUNK,   on_file_chunk,   "file" },
    { FILE_END,     on_file_end,     "file" },
    { FILE_QUERY,   on_file_query,   "file" },
    { FILE_READ,    on_file_read,    "file" },
    { FILE_CONFIRM, on_file_confirm, "file" },
    { FILE_DELETE,  on_file_delete,  "file" },
    { FILE_UNDO,    on_file_undo,    "file" },
    { FILE_SCAN,    on_file_scan,    "file" },
    { FILE_MKDIR,   on_file_mkdir,   "file" },
};

NC_ACTION_TABLE_DEF(nc_file_action_table, "file", s_file_actions);

void nc_file_action_init(void)
{
    (void)psa_crypto_init();
    if (s_scan_mtx == NULL) {
        s_scan_mtx = xSemaphoreCreateMutex();
    }
    if (s_scan_ctl_mtx == NULL) {
        s_scan_ctl_mtx = xSemaphoreCreateMutex();
    }
    if (s_manq_mtx == NULL) {
        s_manq_mtx = xSemaphoreCreateMutex();
    }
    if (s_fnote_mtx == NULL) {
        s_fnote_mtx = xSemaphoreCreateMutex();
    }
    if (s_manif_io_mtx == NULL) {
        s_manif_io_mtx = xSemaphoreCreateMutex();
    }
    if (s_res_mtx == NULL) {
        s_res_mtx = xSemaphoreCreateMutex();
    }
    // Ring 放 PSRAM（冇 PSRAM／分配失敗先 fallback internal）：final 容量
    // MANQ 64／FNOTE 32 加埋約 17 KB，唔好再食內部 RAM。失敗要明示（log＋
    // 之後每次 push 都會 reconcile），唔可以扮正常。
    if (s_manq == NULL) {
        s_manq = (manq_t *)ring_calloc(MANQ_MAX, sizeof(manq_t));
    }
    if (s_fnote == NULL) {
        s_fnote = (fnote_t *)ring_calloc(FNOTE_MAX, sizeof(fnote_t));
    }
    if (s_manq == NULL || s_fnote == NULL) {
        ESP_LOGE(TAG, "索引 queue 配置失敗（manq=%s、fnote=%s）→ 寫入會走 reconcile",
                 (s_manq != NULL) ? "ok" : "FAIL", (s_fnote != NULL) ? "ok" : "FAIL");
    } else {
        ESP_LOGI(TAG, "索引 queue：manq=%u×%u B、fnote=%u×%u B",
                 (unsigned)MANQ_MAX, (unsigned)sizeof(manq_t),
                 (unsigned)FNOTE_MAX, (unsigned)sizeof(fnote_t));
    }
    nc_cache_tbl_set_file_hook(file_note_hook); // cache 檔寫完／刪除自動更新索引
    // 早期 boot（dict legacy migration 等）嘅 note 如果多過 cache_tbl ring 容量會被丟；
    // 有 drop 就要求一次 reconcile scan，避免 manifest 留低已刪舊檔嘅 ghost。
    if (nc_cache_tbl_note_drops() > 0) {
        reconcile_request("boot cache note dropped");
    }
    nc4_bus_set_tick_hook(nc_file_scan_tick);   // decode loop 每輪推進一步
}
