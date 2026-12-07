// NCMANIF：檔案索引（manifest）的二進位格式 —— NCSTATE 家族的一員。
//
// 為什麼唔再用 JSON（2026-12-07 用家定案）：
//   · manifest 係**機器寫入**的累積物，唔應該住 /data/config，亦唔應該用 cJSON；
//   · 每次上傳都要全樹重掃（27 檔 2.1 s）才可以更新清單 → 要可以**單筆 append**；
//   · JSON 每筆 ~110 B（sha 用 64 hex），binary 只需 ~60 B。
//
// 佈局（全 LE）：
//   Header 16 B： magic[8]="NCMANIF\0" | ver u16 | reserved u16 | reserved u32
//   Record     ： type u8 | path_len u16 | path[path_len] | payload | crc32 u32
//                type 1 = SET ：payload = size u32 | sha256[32] | flags u8
//                type 2 = DEL ：payload = 無
//                type 3 = FLAG：payload = flags u8（confirm／undo 只改狀態）
//
//   crc32 覆蓋「type..payload」全部 bytes（唔包自己）。逐筆 CRC 係關鍵：
//   append 一筆只需寫尾部，唔使重算全檔 CRC；斷電寫壞一筆，reader 停在那裡、
//   之前的 entry 全部仍然有效（append-only＋逐筆校驗）。
//
// Reader（主機）由頭讀到尾逐筆套用：SET 覆蓋、DEL 刪除、FLAG 改 flags。
// 檔案變大就靠 FILE_SCAN 重寫一次（compaction），唔需要 firmware 自己讀返。
#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NC_MANIF_VER   1
#define NC_MANIF_HDR   16
#define NC_MANIF_PATH_MAX 192      // 同 PATH_MAX_LOCAL

enum {
    NC_MANIF_REC_SET  = 1,
    NC_MANIF_REC_DEL  = 2,
    NC_MANIF_REC_FLAG = 3,
};

// flags（SET／FLAG 都用同一組）
#define NC_MANIF_FLAG_PENDING  0x01u   // 有 .bak 等確認

// 所有 encoder 回「寫了幾多 bytes」；0 = cap 不夠／參數錯。
size_t nc_manif_hdr(uint8_t *out, size_t cap);
size_t nc_manif_rec_set(uint8_t *out, size_t cap, const char *path,
                        uint32_t size, const uint8_t sha[32], uint8_t flags);
size_t nc_manif_rec_del(uint8_t *out, size_t cap, const char *path);
size_t nc_manif_rec_flag(uint8_t *out, size_t cap, const char *path, uint8_t flags);

// 由 header 取得版本（唔驗 CRC）；回 0 = magic／長度唔對。
uint16_t nc_manif_hdr_ver(const uint8_t *buf, size_t len);

// 一個 record 佔幾多 bytes（唔驗 CRC）。回 0 = 截斷／型別唔識。
size_t nc_manif_rec_len(const uint8_t *rec, size_t cap);

#ifdef __cplusplus
}
#endif
