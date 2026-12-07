// WiFi 憑證實作（見 nc_cred.h）。
#include "nc_cred.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "sdkconfig.h"

#include "nc_state_db.h"

static const char *TAG = "nc_cred";

#define CRED_LAST_NONE 0xFFFFFFFFu

typedef struct {
    char ssid[NC_CRED_SSID_MAX + 1];
    char pw[NC_CRED_PW_MAX + 1];
} cred_t;

static bool   s_boot;
static char   s_last[NC_CRED_SSID_MAX + 1];   // last_good 的快取（每次查都重讀 DB）

// RAM 暫存：只有真的用到憑證 API 才配（10×97 B ≈ 970 B；PSRAM 優先）。
static cred_t *s_tmp;

static cred_t *scratch(void)
{
    if (s_tmp == NULL) {
        s_tmp = (cred_t *)heap_caps_malloc(sizeof(cred_t) * NC_CRED_MAX,
#if CONFIG_SPIRAM
                                           MALLOC_CAP_SPIRAM
#else
                                           MALLOC_CAP_8BIT
#endif
        );
        if (s_tmp == NULL) {
            ESP_LOGW(TAG, "憑證暫存 %u B 配唔到", (unsigned)sizeof(cred_t) * NC_CRED_MAX);
        }
    }
    return s_tmp;
}

// 由 DB 讀全部（回數量）。scratch 必須有效。
static int load_all(cred_t *out)
{
    int n = 0;
    for (int slot = 0; slot < NC_CRED_MAX; slot++) {
        char ssid[NC_CRED_SSID_MAX + 1] = {0};
        uint16_t len = 0;
        if (!nc_db_get(NC_CRED_KEY(slot, NC_CRED_FIELD_SSID), ssid,
                       NC_CRED_SSID_MAX, &len) ||
            len == 0) {
            continue;                      // 空槽跳過（維持 DB 的次序＝嘗試次序）
        }
        ssid[(len <= NC_CRED_SSID_MAX) ? len : NC_CRED_SSID_MAX] = '\0';
        cred_t *c = &out[n];
        memset(c, 0, sizeof(*c));
        memcpy(c->ssid, ssid, strlen(ssid));
        (void)nc_db_get(NC_CRED_KEY(slot, NC_CRED_FIELD_PW), c->pw, NC_CRED_PW_MAX, &len);
        n++;
    }
    return n;
}

// DB 現況同 list 一樣？一樣就唔寫（避免每次開機 mark_good 都重寫 FAT）。
static bool db_matches(const cred_t *list, int n)
{
    char b[NC_CRED_PW_MAX + 1];
    uint16_t len = 0;
    for (int slot = 0; slot < NC_CRED_MAX; slot++) {
        const bool have = nc_db_get(NC_CRED_KEY(slot, NC_CRED_FIELD_SSID), b,
                                    NC_CRED_SSID_MAX, &len);
        if (slot >= n) {
            if (have) {
                return false;          // 多咗個舊槽
            }
            continue;
        }
        if (!have) {
            return false;
        }
        b[(len <= NC_CRED_SSID_MAX) ? len : NC_CRED_SSID_MAX] = '\0';
        if (strcmp(b, list[slot].ssid) != 0) {
            return false;
        }
        const bool havep = nc_db_get(NC_CRED_KEY(slot, NC_CRED_FIELD_PW), b,
                                     NC_CRED_PW_MAX, &len);
        if (list[slot].pw[0] == '\0') {
            if (havep) {
                return false;
            }
            continue;
        }
        if (!havep) {
            return false;
        }
        b[(len <= NC_CRED_PW_MAX) ? len : NC_CRED_PW_MAX] = '\0';
        if (strcmp(b, list[slot].pw) != 0) {
            return false;
        }
    }
    return true;
}

// 把 out[0..n) 寫回 DB：先刪走所有舊槽，再逐個寫（slot 由 0 開始連續）。
static esp_err_t save_all(cred_t *list, int n)
{
    // 冇變就唔改 DB（唔寫盤）；但下面一樣要 flush —— retarget_last() 可能已經
    // 改過 LAST（dirty 但清單一樣），唔 flush 會留在 RAM 等下一個操作。
    if (db_matches(list, n)) {
        return nc_db_flush();          // 冇 dirty = no-op
    }
    for (int slot = 0; slot < NC_CRED_MAX; slot++) {
        (void)nc_db_del(NC_CRED_KEY(slot, NC_CRED_FIELD_SSID));
        (void)nc_db_del(NC_CRED_KEY(slot, NC_CRED_FIELD_PW));
    }
    for (int i = 0; i < n; i++) {
        esp_err_t e = nc_db_put(NC_CRED_KEY(i, NC_CRED_FIELD_SSID),
                                list[i].ssid, (uint16_t)strlen(list[i].ssid));
        if (e != ESP_OK) {
            return e;
        }
        if (list[i].pw[0] != '\0') {
            e = nc_db_put(NC_CRED_KEY(i, NC_CRED_FIELD_PW),
                          list[i].pw, (uint16_t)strlen(list[i].pw));
            if (e != ESP_OK) {
                return e;
            }
        }
    }
    return nc_db_flush();
}

esp_err_t nc_cred_boot(void)
{
    if (s_boot) {
        return ESP_OK;
    }
    // 已經有人 load 過（測試／呼叫端指定了別的 path）就沿用，唔好蓋走。
    if (!nc_db_ready()) {
        (void)nc_db_load(NC_DB_PATH);
    }
    s_boot = true;
    return ESP_OK;
}

int nc_cred_count(void)
{
    (void)nc_cred_boot();          // 懶載入：任何 API 第一次用就讀 DB
    cred_t *t = scratch();
    if (t == NULL) {
        return 0;
    }
    return load_all(t);
}

esp_err_t nc_cred_get(int i, char *ssid, size_t scap, char *pw, size_t pcap)
{
    (void)nc_cred_boot();
    cred_t *t = scratch();
    if (t == NULL) {
        return ESP_ERR_NO_MEM;
    }
    const int n = load_all(t);
    if (i < 0 || i >= n) {
        return ESP_ERR_NOT_FOUND;
    }
    if (ssid != NULL && scap > 0) {
        (void)snprintf(ssid, scap, "%s", t[i].ssid);
    }
    if (pw != NULL && pcap > 0) {
        (void)snprintf(pw, pcap, "%s", t[i].pw);
    }
    return ESP_OK;
}

// 重排之後 last_good 要重新定位：DB 用 slot 存「最後成功連線」，但 add／remove
// 會令 slot 移位（例：刪走 slot 0 之後，本來的 slot 1 變 slot 0，舊值就指錯／指空）。
// 一律按 ssid 重新搵；搵唔到（= 刪走的就是它）就清成 NONE。
static void retarget_last(const cred_t *t, int n, const char *last_ssid)
{
    if (last_ssid == NULL || last_ssid[0] == '\0') {
        return;
    }
    for (int i = 0; i < n; i++) {
        if (strcmp(t[i].ssid, last_ssid) == 0) {
            (void)nc_db_put_u32(NC_CRED_KEY_LAST, (uint32_t)i);
            return;
        }
    }
    (void)nc_db_put_u32(NC_CRED_KEY_LAST, CRED_LAST_NONE);
}

static esp_err_t add_common(const char *ssid, const char *pw, bool keep_pw_if_null)
{
    (void)nc_cred_boot();
    if (ssid == NULL || ssid[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    if (strlen(ssid) > NC_CRED_SSID_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    if (pw == NULL) {
        pw = "";
    }
    if (strlen(pw) > NC_CRED_PW_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    cred_t *t = scratch();
    if (t == NULL) {
        return ESP_ERR_NO_MEM;
    }
    int n = load_all(t);

    // 先記住「最後成功連線」係邊個 ssid —— 下面重排會令 slot 移位。
    char last_ssid[NC_CRED_SSID_MAX + 1] = {0};
    (void)snprintf(last_ssid, sizeof(last_ssid), "%s", nc_cred_last_good());

    // 已存在 → 記住舊密碼（pw 傳 NULL 時保留），然後移去最後。
    char old_pw[NC_CRED_PW_MAX + 1] = {0};
    int found = -1;
    for (int i = 0; i < n; i++) {
        if (strcmp(t[i].ssid, ssid) == 0) {
            found = i;
            (void)snprintf(old_pw, sizeof(old_pw), "%s", t[i].pw);
            break;
        }
    }
    const char *use_pw = pw;
    if (keep_pw_if_null && pw[0] == '\0' && old_pw[0] != '\0') {
        use_pw = old_pw;
    }
    if (found >= 0) {
        for (int i = found; i + 1 < n; i++) {
            t[i] = t[i + 1];
        }
        n--;
    } else if (n >= NC_CRED_MAX) {
        for (int i = 1; i < n; i++) {       // 丟最舊
            t[i - 1] = t[i];
        }
        n--;
    }
    memset(&t[n], 0, sizeof(t[n]));
    (void)snprintf(t[n].ssid, sizeof(t[n].ssid), "%s", ssid);
    (void)snprintf(t[n].pw, sizeof(t[n].pw), "%s", use_pw);
    n++;
    retarget_last(t, n, last_ssid);
    return save_all(t, n);
}

esp_err_t nc_cred_add(const char *ssid, const char *pw)
{
    return add_common(ssid, pw, false);
}

esp_err_t nc_cred_remove(const char *ssid)
{
    (void)nc_cred_boot();
    if (ssid == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    cred_t *t = scratch();
    if (t == NULL) {
        return ESP_ERR_NO_MEM;
    }
    const int n = load_all(t);
    int found = -1;
    for (int i = 0; i < n; i++) {
        if (strcmp(t[i].ssid, ssid) == 0) {
            found = i;
            break;
        }
    }
    if (found < 0) {
        return ESP_ERR_NOT_FOUND;
    }
    // 刪走之前先記住「最後成功連線」係邊個 ssid（刪前面一個會令 slot 移位）。
    char last_ssid[NC_CRED_SSID_MAX + 1] = {0};
    (void)snprintf(last_ssid, sizeof(last_ssid), "%s", nc_cred_last_good());
    for (int i = found; i + 1 < n; i++) {
        t[i] = t[i + 1];
    }
    retarget_last(t, n - 1, last_ssid);
    return save_all(t, n - 1);
}

// 清空之後 .bak 仍然是「清空前」那份（含舊密碼）→ 一併刪走，
// 免得「clear 完仲可以由 .bak 救返舊憑證」。
static void drop_bak(void)
{
    char bak[96];
    (void)snprintf(bak, sizeof(bak), "%s.bak", nc_db_path());
    (void)remove(bak);
}

esp_err_t nc_cred_clear(void)
{
    (void)nc_cred_boot();
    (void)nc_db_put_u32(NC_CRED_KEY_LAST, CRED_LAST_NONE);
    cred_t *t = scratch();
    if (t == NULL) {
        return ESP_ERR_NO_MEM;
    }
    const esp_err_t e = save_all(t, 0);
    if (e == ESP_OK) {
        drop_bak();
    }
    return e;
}

esp_err_t nc_cred_mark_good(const char *ssid)
{
    if (ssid == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    // add_common 會把同一 ssid 移去最後；pw 傳空＝保留舊值。
    esp_err_t e = add_common(ssid, "", true);
    if (e != ESP_OK) {
        return e;
    }
    const int n = nc_cred_count();
    if (n <= 0) {
        return ESP_ERR_INVALID_STATE;
    }
    e = nc_db_put_u32(NC_CRED_KEY_LAST, (uint32_t)(n - 1));
    if (e != ESP_OK) {
        return e;
    }
    return nc_db_flush();
}

const char *nc_cred_last_good(void)
{
    (void)nc_cred_boot();
    s_last[0] = '\0';
    bool ok = false;
    const uint32_t slot = nc_db_get_u32(NC_CRED_KEY_LAST, &ok);
    if (ok && slot != CRED_LAST_NONE && slot < NC_CRED_MAX) {
        uint16_t len = 0;
        (void)nc_db_get(NC_CRED_KEY((int)slot, NC_CRED_FIELD_SSID), s_last,
                        NC_CRED_SSID_MAX, &len);
        s_last[(len <= NC_CRED_SSID_MAX) ? len : NC_CRED_SSID_MAX] = '\0';
    }
    return s_last;
}

// JSON 字串轉義（只處理必要字元；其餘 UTF-8 原樣輸出）。
static size_t put_escaped(char *buf, size_t cap, size_t off, const char *s)
{
    for (const char *p = s; *p != '\0' && off + 7 < cap; p++) {
        const unsigned char c = (unsigned char)*p;
        if (c == '"' || c == '\\') {
            buf[off++] = '\\';
            buf[off++] = (char)c;
        } else if (c < 0x20) {
            off += (size_t)snprintf(buf + off, cap - off, "\\u%04x", c);
        } else {
            buf[off++] = (char)c;
        }
    }
    return off;
}

size_t nc_cred_json(char *buf, size_t cap)
{
    if (buf == NULL || cap < 8) {
        return 0;
    }
    (void)nc_cred_boot();
    cred_t *t = scratch();
    if (t == NULL) {
        return 0;
    }
    const int n = load_all(t);
    size_t off = 0;
    off += (size_t)snprintf(buf + off, cap - off, "{\"count\":%d,\"last\":\"", n);
    off = put_escaped(buf, cap, off, s_last);
    off += (size_t)snprintf(buf + off, cap - off, "\",\"ssids\":[");
    for (int i = 0; i < n && off + 4 < cap; i++) {
        if (i > 0) {
            buf[off++] = ',';
        }
        buf[off++] = '"';
        off = put_escaped(buf, cap, off, t[i].ssid);
        if (off + 2 < cap) {
            buf[off++] = '"';
        }
    }
    off += (size_t)snprintf(buf + off, cap - off, "]}");
    return off;
}
