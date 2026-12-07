// WiFi 憑證（多組 SSID／密碼）：存在權威 DB（NCSTORE），唔係 NVS、唔係 NCSTATE。
//
// 為什麼唔用 NVS：
//   - 用家要求「一個位置一次過存多個 SSID」，而且要**睇得到**（網頁工具可以檢視）；
//   - NVS 對齊舊專案 `secrets.db` 的定位唔同：舊專案係一個 btree 迷你 DB。
// 為什麼唔用 NCSTATE（/data/cache/state.ncst）：
//   密碼係**權威資料**，cache 可以刪、可以重生；密碼唔可以跟 cache 一齊消失。
//
// 為什麼唔編進 CONFIG_NETCORE_WIFI 才存在：
//   板子就算今次冇編 WiFi，都要可以**預先寫入**憑證（換 firmware 之後即刻用）；
//   而且冇 WiFi 都仍然要讀得到（網頁／NC4 查詢）。
//
// 記錄（同全局同一個 TLV 格式）：
//   key = 0x0E | slot | field
//     field 1 = ssid（BYTES，≤32）
//     field 2 = pw  （BYTES，≤64；空 = 冇密碼，唔寫 record）
//   次序 = 嘗試次序（0 最先）；最近成功連線嘅會移去最後。
//
// 唔長駐 RAM：需要時才由 nc_state_db 掃（≤10 組×2 筆，成本可忽略）。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NC_CRED_MAX       10
#define NC_CRED_SSID_MAX  32        // 不含 NUL
#define NC_CRED_PW_MAX    64        // 不含 NUL

// key 空間：domain 0x0E = 用家 DB（同 schema 生成的 key 永遠唔會撞，因為那些 domain=0）
#define NC_CRED_KEY(slot, field) \
    (0x0E000000u | (((uint32_t)(slot) & 0xFFu) << 8) | ((uint32_t)(field) & 0xFFu))
#define NC_CRED_FIELD_SSID 1u
#define NC_CRED_FIELD_PW   2u
#define NC_CRED_KEY_LAST   0x0E0000FFu   // u32：最後成功連線的 slot（0xFFFFFFFF = 冇）

// 開機（一次）：讀 DB。可以重複呼叫（已讀就 no-op）。
esp_err_t nc_cred_boot(void);

int nc_cred_count(void);
// 讀第 i 組（次序 = 嘗試次序）。ssid／pw 可以 NULL（唔要就唔複製）。
esp_err_t nc_cred_get(int i, char *ssid, size_t scap, char *pw, size_t pcap);

// 加／更新：已存在同一個 ssid → 更新密碼並移去最後（= 最近用）。
// 滿 10 組 → 丟最舊那一組（同舊專案一致）。
esp_err_t nc_cred_add(const char *ssid, const char *pw);
esp_err_t nc_cred_remove(const char *ssid);
// 清空：連 `.bak` 一齊刪（唔可以「clear 完仲可以由備份救返舊密碼」）。
esp_err_t nc_cred_clear(void);

// 連線成功：記 last_good 並移去最後。
esp_err_t nc_cred_mark_good(const char *ssid);
const char *nc_cred_last_good(void);   // "" = 冇

// {"count":N,"last":"ssid","ssids":["a","b"]}（**唔露密碼**）
size_t nc_cred_json(char *buf, size_t cap);

#ifdef __cplusplus
}
#endif
