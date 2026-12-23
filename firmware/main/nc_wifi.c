// Wi-Fi 通道的實作：兩道閘（編譯期 / 執行期），未用時一個 byte 都唔配。
#include "sdkconfig.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_log.h"

#include "nc_cfg.h"
#include "nc_core.h"
#include "nc_cred.h"
#include "nc_wifi.h"

static const char *TAG = "wifi";

const char *nc_wifi_state_name(nc_wifi_state_t s)
{
    switch (s) {
    case NC_WIFI_OFF_COMPILE:     return "off_compile";
    case NC_WIFI_OFF_CONFIG:      return "off_config";
    case NC_WIFI_OFF_NO_CRED:     return "off_no_cred";
    case NC_WIFI_OFF_UNSUPPORTED: return "off_unsupported";
    case NC_WIFI_ON:              return "on";
    case NC_WIFI_ERROR:           return "error";
    default:                      return "?";
    }
}

// ───────────────────────── 未編入：同一個介面，零成本 ─────────────────────────
#if !CONFIG_NETCORE_WIFI


nc_wifi_state_t nc_wifi_boot(void)
{
    ESP_LOGI(TAG, "Wi-Fi：未編入（CONFIG_NETCORE_WIFI=n）→ 唔初始化、唔佔記憶體");
    return NC_WIFI_OFF_COMPILE;
}

bool nc_wifi_used(void)
{
    return false;
}

size_t nc_wifi_json(char *buf, size_t cap)
{
    if (buf == NULL || cap == 0) {
        return 0;
    }
    // 未編 WiFi 都報得出「有幾多組憑證」（憑證住喺 NCSTORE，同 WiFi 編譯開關無關）。
    char cre[256];
    const size_t cn = nc_cred_json(cre, sizeof(cre));
    return (size_t)snprintf(buf, cap,
                            "{\"compiled\":0,\"state\":\"off_compile\","
                            "\"enabled\":0,\"ssid\":\"\",\"ip\":0,\"ip_str\":\"0.0.0.0\","
                            "\"rssi\":0,\"cred\":%d,\"scanning\":0,\"creds\":%s}",
                            nc_cred_count(), (cn > 0) ? cre : "{}");
}

// ───────────────────────── 已編入：兩道閘都在才配置 ─────────────────────────
#else

#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"

// 憑證的持久化已經搬去 NCSTORE（見 nc_cred.h／nc_state_db.h）：
//   一個檔案（/data/cache/store.ncst）、多組 SSID、可以喺網頁工具睇，
//   而且**唔受 CONFIG_NETCORE_WIFI 開關影響**（冇編 WiFi 都寫得入、讀得到）。
// 這裡只保留 NVS 的 include 給其他用途？
#define WIFI_CRED_MAX_SCAN  32

#define WIFI_BIT_GOT_IP     (1u << 0)
#define WIFI_BIT_FAIL       (1u << 1)

static nc_wifi_state_t s_state = NC_WIFI_OFF_COMPILE;
static esp_netif_t *s_netif;
static bool s_inited;
static char s_ssid[33];
static bool s_got_ip;
static int s_rssi;
static volatile bool s_connected;
static volatile bool s_scanning;
static EventGroupHandle_t s_evt;
static TaskHandle_t s_task;
static volatile bool s_wake;

// ── 連線 / 掃描 ─────────────────────────────────────────────────────────

static void wifi_event_cb(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *d = (const wifi_event_sta_disconnected_t *)data;
        s_got_ip = false;
        s_connected = false;
        if (s_evt != NULL) {
            xEventGroupSetBits(s_evt, WIFI_BIT_FAIL);
        }
        ESP_LOGW(TAG, "Wi-Fi 斷線 reason=%d（唔會自動重連；要重連請用 0xF02C）",
                 d != NULL ? (int)d->reason : -1);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        const ip_event_got_ip_t *e = (const ip_event_got_ip_t *)data;
        s_got_ip = true;
        s_connected = true;
        if (s_evt != NULL) {
            xEventGroupSetBits(s_evt, WIFI_BIT_GOT_IP);
        }
        ESP_LOGW(TAG, "Wi-Fi IP: " IPSTR, IP2STR(&e->ip_info.ip));
    }
}

static bool try_connect(const char *ssid, const char *pw, uint32_t timeout_ms)
{
    if (ssid == NULL || ssid[0] == '\0' || s_evt == NULL) {
        return false;
    }
    wifi_config_t wc;
    memset(&wc, 0, sizeof(wc));
    snprintf((char *)wc.sta.ssid, sizeof(wc.sta.ssid), "%s", ssid);
    snprintf((char *)wc.sta.password, sizeof(wc.sta.password), "%s", (pw != NULL) ? pw : "");
    wc.sta.threshold.authmode = (wc.sta.password[0] != '\0') ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;

    xEventGroupClearBits(s_evt, WIFI_BIT_GOT_IP | WIFI_BIT_FAIL);
    esp_err_t e = esp_wifi_set_config(WIFI_IF_STA, &wc);
    if (e == ESP_OK) {
        e = esp_wifi_connect();
    }
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "connect %s → %s", ssid, esp_err_to_name(e));
        return false;
    }
    const EventBits_t bits = xEventGroupWaitBits(
        s_evt, WIFI_BIT_GOT_IP | WIFI_BIT_FAIL, pdTRUE, pdFALSE,
        pdMS_TO_TICKS(timeout_ms));
    if ((bits & WIFI_BIT_GOT_IP) != 0) {
        snprintf(s_ssid, sizeof(s_ssid), "%s", ssid);
        s_connected = true;
        esp_wifi_sta_get_rssi(&s_rssi);
        return true;
    }
    esp_wifi_disconnect();
    s_connected = false;
    return false;
}

static int scan_aps(wifi_ap_record_t *out, int max)
{
    if (out == NULL || max <= 0) {
        return 0;
    }
    wifi_scan_config_t sc;
    memset(&sc, 0, sizeof(sc));
    if (esp_wifi_scan_start(&sc, true) != ESP_OK) {
        return 0;
    }
    uint16_t num = 0;
    esp_wifi_scan_get_ap_num(&num);
    if (num > (uint16_t)max) {
        num = (uint16_t)max;
    }
    if (num == 0 || esp_wifi_scan_get_ap_records(&num, out) != ESP_OK) {
        return 0;
    }
    // RSSI 由強到弱
    for (int i = 0; i < (int)num; i++) {
        for (int k = i + 1; k < (int)num; k++) {
            if (out[k].rssi > out[i].rssi) {
                wifi_ap_record_t t = out[i];
                out[i] = out[k];
                out[k] = t;
            }
        }
    }
    return num;
}

static void wifi_mgr_task(void *arg)
{
    (void)arg;
    // Scan results 只在真正啟用 WiFi 的 manager task 用；放 heap，唔用 static
    // BSS（32 筆 ≈ 2.9 KB）。wifi.enable=0 時 task 根本唔開，一粒 RAM 都唔用。
    wifi_ap_record_t *aps = malloc(sizeof(*aps) * WIFI_CRED_MAX_SCAN);
    if (aps == NULL) {
        ESP_LOGE(TAG, "WiFi scan buffer 配置失敗（%u bytes）→ WiFi manager 停用",
                 (unsigned)(sizeof(*aps) * WIFI_CRED_MAX_SCAN));
        vTaskDelete(NULL);
        return;
    }
    for (;;) {
        if (s_connected) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }
        const int ncred = nc_cred_count();
        if (ncred == 0) {
            vTaskDelay(pdMS_TO_TICKS(5000));
            continue;
        }

        s_scanning = true;
        const int n = scan_aps(aps, WIFI_CRED_MAX_SCAN);
        s_scanning = false;
        for (int a = 0; a < n; a++) {
            ESP_LOGW(TAG, "scan[%d] \"%s\" rssi=%d ch=%u auth=%d",
                     a, (const char *)aps[a].ssid, aps[a].rssi,
                     (unsigned)aps[a].primary, (int)aps[a].authmode);
        }
        bool tried[NC_CRED_MAX] = {false};

        // ① 掃描得到、又有憑證的，按 RSSI 強弱試。
        for (int a = 0; a < n; a++) {
            const char *ssid = (const char *)aps[a].ssid;
            if (ssid[0] == '\0') {
                continue;
            }
            for (int c = 0; c < ncred; c++) {
                char c_ssid[NC_CRED_SSID_MAX + 1];
                char c_pw[NC_CRED_PW_MAX + 1];
                if (nc_cred_get(c, c_ssid, sizeof(c_ssid), c_pw, sizeof(c_pw)) != ESP_OK) {
                    continue;
                }
                if (tried[c] || strcmp(c_ssid, ssid) != 0) {
                    continue;
                }
                tried[c] = true;
                ESP_LOGI(TAG, "掃描配對：%s（RSSI %d）", ssid, aps[a].rssi);
                if (try_connect(ssid, c_pw, 15000)) {
                    (void)nc_cred_mark_good(ssid);      // 最近成功 → 排最後
                    goto connected;
                }
            }
        }

        // ② 掃描不到的（hidden）／其餘憑證：盲連一次。
        for (int c = 0; c < ncred; c++) {
            if (tried[c]) {
                continue;
            }
            tried[c] = true;
            char c_ssid[NC_CRED_SSID_MAX + 1];
            char c_pw[NC_CRED_PW_MAX + 1];
            if (nc_cred_get(c, c_ssid, sizeof(c_ssid), c_pw, sizeof(c_pw)) != ESP_OK) {
                continue;
            }
            ESP_LOGI(TAG, "盲連：%s", c_ssid);
            if (try_connect(c_ssid, c_pw, 15000)) {
                (void)nc_cred_mark_good(c_ssid);
                goto connected;
            }
        }

        // 開機只試一輪（掃描配對 → 盲連各一次）。
        // 全部失敗就**停手**，唔會每 30 秒再掃一次、再盲連一次 ——
        // 那樣會週期性鎖住 channel，把已經連上的 AP 也拖慢（實測：36 秒一次）。
        // 對齊舊專案：連不上就停，重連由外部事件觸發（0xF02C WIFI_STA）。
        ESP_LOGW(TAG, "Wi-Fi：所有憑證都連不上 → 停止自動重試（要重試請用 0xF02C）");
        s_wake = false;
        for (;;) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            if (s_wake) {
                s_wake = false;
                break;
            }
        }
        continue;

connected:
        s_connected = true;
        ESP_LOGW(TAG, "Wi-Fi 已連上：%s（憑證數 %d）", s_ssid, nc_cred_count());
        s_wake = false;
    }
}

// 讀 network.json 的 wifi 段。字串一律**複製**出嚟先 close。
static bool cfg_read(char *ssid, size_t cap, char *pw, size_t pwcap,
                     char *mode, size_t modecap, bool *enabled)
{
    cfg_file_t *cfg = nc_cfg_open("network");
    if (cfg == NULL) {
        return false;
    }
    const cJSON *root = nc_cfg_root(cfg);
    const cJSON *w = cJSON_GetObjectItemCaseSensitive(root, "wifi");
    const cJSON *en = cJSON_GetObjectItemCaseSensitive(w, "enable");
    *enabled = cJSON_IsNumber(en) ? (en->valueint != 0) : cJSON_IsTrue(en);
    snprintf(ssid, cap, "%s", nc_cfg_str(w, "ssid", ""));
    // 舊專案風格：ssid_pw 為主，password_pw / password 作兼容。
    const char *p = nc_cfg_str(w, "ssid_pw", "");
    if (p[0] == '\0') p = nc_cfg_str(w, "password_pw", "");
    if (p[0] == '\0') p = nc_cfg_str(w, "password", "");
    snprintf(pw, pwcap, "%s", p);
    snprintf(mode, modecap, "%s", nc_cfg_str(w, "mode", "sta"));

    // 舊專案風格：config 內可以放 credentials[] 作**初始清單**。
    // 由 2026-12-07 起，憑證的權威位置係 NCSTORE（/data/cache/store.ncst）；
    // config 只喺 DB 完全空白時做一次 seed —— 之後以 DB 為準（最多 10 組），
    // 唔會每次開機都用 JSON 覆寫（否則用家新加嘅 SSID 會被舊 JSON 蓋走）。
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(w, "credentials");
    const cJSON *it = NULL;
    if (nc_cred_count() == 0) {
        cJSON_ArrayForEach(it, arr) {
            const cJSON *s = cJSON_GetObjectItemCaseSensitive(it, "ssid");
            const cJSON *p = cJSON_GetObjectItemCaseSensitive(it, "pw");
            if (cJSON_IsString(s) && cJSON_IsString(p)) {
                (void)nc_cred_add(s->valuestring, p->valuestring);
            }
        }
        if (nc_cred_count() > 0) {
            ESP_LOGI(TAG, "憑證：由 network.json credentials[] seed %d 組入 NCSTORE",
                     nc_cred_count());
        }
    }
    nc_cfg_close(cfg);
    return true;
}

static void wifi_release(void)
{
    if (s_task != NULL) {
        vTaskDelete(s_task);
        s_task = NULL;
    }
    if (s_inited) {
        esp_wifi_stop();
        esp_wifi_deinit();
        s_inited = false;
    }
    if (s_netif != NULL) {
        esp_netif_destroy_default_wifi(s_netif);
        s_netif = NULL;
    }
    s_got_ip = false;
    s_connected = false;
}

// 最小 AP 模式：用嚟隔離測試 interface／line／web；同 STA 共用 nc_wifi_json。
static nc_wifi_state_t wifi_boot_ap(const char *ssid, const char *pw)
{
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        goto fail;
    }
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        goto fail;
    }
    if (!s_inited) {
        wifi_init_config_t ic = WIFI_INIT_CONFIG_DEFAULT();
        err = esp_wifi_init(&ic);
        if (err != ESP_OK) {
            goto fail;
        }
        s_inited = true;
    }
    s_netif = esp_netif_create_default_wifi_ap();
    if (s_netif == NULL) {
        err = ESP_ERR_NO_MEM;
        goto fail;
    }
    if ((err = esp_wifi_set_mode(WIFI_MODE_AP)) != ESP_OK) {
        goto fail;
    }
    wifi_config_t wc;
    memset(&wc, 0, sizeof(wc));
    snprintf((char *)wc.ap.ssid, sizeof(wc.ap.ssid), "%s",
             (ssid != NULL && ssid[0] != '\0') ? ssid : "esp-netcore");
    snprintf((char *)wc.ap.password, sizeof(wc.ap.password), "%s",
             (pw != NULL) ? pw : "");
    wc.ap.ssid_len = (uint8_t)strlen((char *)wc.ap.ssid);
    wc.ap.channel = 6;
    wc.ap.max_connection = 4;
    wc.ap.authmode = (wc.ap.password[0] != '\0') ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    if (wc.ap.authmode == WIFI_AUTH_WPA2_PSK && strlen((char *)wc.ap.password) < 8) {
        wc.ap.authmode = WIFI_AUTH_OPEN;
        wc.ap.password[0] = '\0';
    }
    if ((err = esp_wifi_set_config(WIFI_IF_AP, &wc)) != ESP_OK) {
        goto fail;
    }
    if ((err = esp_wifi_start()) != ESP_OK) {
        goto fail;
    }
    (void)esp_wifi_set_ps(WIFI_PS_NONE);
    snprintf(s_ssid, sizeof(s_ssid), "%s", (char *)wc.ap.ssid);
    s_state = NC_WIFI_ON;
    s_connected = true;
    s_got_ip = true;
    s_rssi = 0;
    ESP_LOGW(TAG, "Wi-Fi AP 啟動：%s（IP 192.168.4.1）", s_ssid);
    return s_state;
fail:
    ESP_LOGE(TAG, "Wi-Fi AP 初始化失敗 %s", esp_err_to_name(err));
    wifi_release();
    s_state = NC_WIFI_ERROR;
    return s_state;
}

nc_wifi_state_t nc_wifi_boot(void)
{
    if (s_state == NC_WIFI_ON) {
        return s_state;
    }

    char ssid[33] = {0};
    char pw[65] = {0};
    char mode[8] = {0};
    bool enabled = false;

    (void)nc_cred_boot();       // 讀 NCSTORE（憑證的權威位置；冇檔＝空）
    if (!cfg_read(ssid, sizeof(ssid), pw, sizeof(pw), mode, sizeof(mode), &enabled)) {
        s_state = NC_WIFI_OFF_CONFIG;
        ESP_LOGI(TAG, "Wi-Fi：讀不到 network.json → 唔初始化（0 B）");
        return s_state;
    }
    if (!enabled) {
        s_state = NC_WIFI_OFF_CONFIG;
        ESP_LOGI(TAG, "Wi-Fi：wifi.enable=0 → 唔初始化（0 B 靜態以外、0 B heap）");
        return s_state;
    }
    if (strcmp(mode, "ap") == 0) {
        return wifi_boot_ap(ssid, pw);
    }
    if (strcmp(mode, "sta") != 0) {
        s_state = NC_WIFI_OFF_UNSUPPORTED;
        ESP_LOGW(TAG, "Wi-Fi：mode=\"%s\" 未實作（目前支援 sta／ap）→ 唔初始化", mode);
        return s_state;
    }

    if (ssid[0] != '\0' && nc_cred_count() == 0) {
        // network.json 的 ssid／pw 只做一次性 seed；之後以 NCSTORE 為準。
        (void)nc_cred_add(ssid, pw);
    }
    if (nc_cred_count() == 0) {
        s_state = NC_WIFI_OFF_NO_CRED;
        ESP_LOGW(TAG, "Wi-Fi：enable=1 但冇任何 SSID／憑證 → 唔初始化（0 B heap）");
        return s_state;
    }

    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        goto fail;
    }
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        goto fail;
    }

    if (!s_inited) {
        wifi_init_config_t ic = WIFI_INIT_CONFIG_DEFAULT();
        err = esp_wifi_init(&ic);
        if (err != ESP_OK) {
            goto fail;
        }
        s_inited = true;
    }
    s_netif = esp_netif_create_default_wifi_sta();
    if (s_netif == NULL) {
        err = ESP_ERR_NO_MEM;
        goto fail;
    }

    s_evt = xEventGroupCreate();
    if (s_evt == NULL) {
        err = ESP_ERR_NO_MEM;
        goto fail;
    }
    esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_cb, NULL);
    esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_cb, NULL);

    if ((err = esp_wifi_set_mode(WIFI_MODE_STA)) != ESP_OK) {
        goto fail;
    }
    if ((err = esp_wifi_start()) != ESP_OK) {
        goto fail;
    }
    // 測速／低延遲：關 modem sleep。代價係 idle 功耗上升；正式產品可再 config 化。
    (void)esp_wifi_set_ps(WIFI_PS_NONE);
    // 放第二核（Wi-Fi 驅動自己有 task／ISR，唔好同 decode0 爭 core0）。
    // 單核板（C3／C6／H2）由 nc_core_clamp() 收斂到 core0 —— 以前寫死 1 會 assert。
    if (xTaskCreatePinnedToCore(wifi_mgr_task, "wifi_mgr", 6144, NULL, 3, &s_task,
                                (BaseType_t)nc_core_clamp(1)) != pdPASS) {
        err = ESP_ERR_NO_MEM;
        goto fail;
    }

    snprintf(s_ssid, sizeof(s_ssid), "%s", ssid);
    s_state = NC_WIFI_ON;
    ESP_LOGW(TAG, "Wi-Fi 啟動：manager 掃描／配對（憑證 %d 組；驅動約 90–120 KB heap）",
             nc_cred_count());
    return s_state;

fail:
    ESP_LOGE(TAG, "Wi-Fi 初始化失敗 %s → 已回收，不留記憶體", esp_err_to_name(err));
    wifi_release();
    s_state = NC_WIFI_ERROR;
    return s_state;
}

bool nc_wifi_used(void)
{
    return s_state == NC_WIFI_ON;
}

size_t nc_wifi_json(char *buf, size_t cap)
{
    if (buf == NULL || cap == 0) {
        return 0;
    }
    char ip[16] = "0.0.0.0";
    if (s_state == NC_WIFI_ON && s_connected) {
        esp_wifi_sta_get_rssi(&s_rssi);
        esp_netif_ip_info_t info;
        if (s_netif != NULL && esp_netif_get_ip_info(s_netif, &info) == ESP_OK &&
            info.ip.addr != 0) {
            snprintf(ip, sizeof(ip), IPSTR, IP2STR(&info.ip));
        }
    }
    return (size_t)snprintf(buf, cap,
                            "{\"compiled\":1,\"state\":\"%s\",\"enabled\":%d,"
                            "\"ssid\":\"%s\",\"ip\":%d,\"ip_str\":\"%s\",\"rssi\":%d,"
                            "\"cred\":%d,\"scanning\":%d,\"connected\":%d}",
                            nc_wifi_state_name(s_state), s_state == NC_WIFI_ON ? 1 : 0,
                            (s_state == NC_WIFI_ON && s_connected) ? s_ssid : "",
                            s_got_ip ? 1 : 0, ip, (s_connected ? (int)s_rssi : 0),
                            nc_cred_count(), s_scanning ? 1 : 0, s_connected ? 1 : 0);
}

#endif  // CONFIG_NETCORE_WIFI

// ── 憑證 API：對外介面唔變，但實作喺 nc_cred（NCSTORE），同 WiFi 編譯開關無關 ──
// 為什麼要搬出 #if：板子今次冇編 WiFi，仍然要可以預先寫入／讀取多組 SSID
// （換 firmware 之後即刻用），而且網頁工具要睇得到。

int nc_wifi_cred_count(void)
{
    return nc_cred_count();
}

int nc_wifi_cred_ssids(char out[][33], int max)
{
    if (out == NULL || max <= 0) {
        return 0;
    }
    const int n = nc_cred_count();
    const int lim = (n < max) ? n : max;
    int k = 0;
    for (int i = 0; i < lim; i++) {
        char ssid[NC_CRED_SSID_MAX + 1] = {0};
        if (nc_cred_get(i, ssid, sizeof(ssid), NULL, 0) != ESP_OK) {
            continue;
        }
        (void)snprintf(out[k], 33, "%s", ssid);
        k++;
    }
    return k;
}

esp_err_t nc_wifi_cred_add(const char *ssid, const char *pw)
{
    return nc_cred_add(ssid, pw);
}

esp_err_t nc_wifi_cred_remove(const char *ssid)
{
    return nc_cred_remove(ssid);
}

esp_err_t nc_wifi_cred_clear(void)
{
    return nc_cred_clear();
}

size_t nc_wifi_cred_json(char *buf, size_t cap)
{
    return nc_cred_json(buf, cap);
}
