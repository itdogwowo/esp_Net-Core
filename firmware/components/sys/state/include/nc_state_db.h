// NCSTORE：權威資料 DB（用家資料，**唔可以重建**）。
//
// 同 NCSTATE 用**同一個信封／record 格式**，只係 magic 唔同（`NCSTORE\0`）：
//   身份由檔頭 magic 決定，reader 唔會靠檔名或路徑靜靜讀錯格式。
//
// 分工（2026-12-07 定案）：
//   NCSTATE（/data/cache/state.ncst）  派生快取，刪咗自動重生
//   NCSTORE（/data/config/store.ncst） 權威 DB，只可以由 API 改，永不自動重建
// 清理安全靠**目錄分離**（/data/cache 可以全刪、/data/config 唔可以），
// 唔靠 parse magic 猜。
//
// 內容：任意 (key u32, value) 記錄；字串／bytes 直接入 DB（NCSTATE 的 store
// 只准數字，因為它要長駐 RAM；DB 例外：唔長駐、用到才讀）。
//
// 寫入：整份檔案 atomic 覆寫（.tmp → fsync → .bak → rename），而且有 dirty 才寫
//       （同值寫入唔算 dirty：每次開機 mark_good 唔會白白重寫 FAT）。
// 讀入：主檔壞／唔見會試 `.bak`（last-known-good）；由 .bak 救返之後，
//       下次寫入只會丟掉壞主檔，唔會拿它去覆蓋好備份。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NC_DB_PATH          "/data/config/store.ncst"   // 權威：唔可以刪
#define NC_DB_PATH_BAK      NC_DB_PATH ".bak"
#define NC_DB_MAX_RECS      32                          // 記錄上限（夠 10 組憑證＋meta）
#define NC_DB_VAL_MAX       96                          // 單一值上限（bytes）
#define NC_DB_FILE_MAX      (4u * 1024u)                // 檔案上限

// meta 記錄（同普通記錄一樣，唔加 header 欄位）
#define NC_DB_KEY_META_GEN  0x0E00FF00u   // u32：每次成功 flush +1（單調遞增）
#define NC_DB_KEY_META_LAST 0x0E00FF01u   // u32：最後更新原因（診斷用，見 nc_db_reason_t）

typedef enum {
    NC_DB_REASON_NONE = 0,
    NC_DB_REASON_CRED = 1,
    NC_DB_REASON_MODE = 2,
    NC_DB_REASON_OTHER = 9,
} nc_db_reason_t;

// 讀入 DB（缺檔 → 空 DB，仍然 ESP_OK）。可以重複呼叫（換 path／reload）。
esp_err_t nc_db_load(const char *path);
// 已經 load 過？有啲模組（nc_cred）會懶載入，但唔想蓋走測試／呼叫端指定的 path。
bool      nc_db_ready(void);
// 目前用的路徑（NULL 唔會發生；未 load 過就係 NC_DB_PATH）。
const char *nc_db_path(void);
// 有改動才寫；atomic＋fsync。成功之後 dirty 清零、generation +1。
esp_err_t nc_db_flush(void);
bool      nc_db_dirty(void);
uint32_t  nc_db_count(void);
uint32_t  nc_db_generation(void);

// 讀：out=NULL 只問長度。回 true = 有這個 key。
bool nc_db_get(uint32_t key, void *out, size_t cap, uint16_t *out_len);
uint32_t nc_db_get_u32(uint32_t key, bool *ok);   // ok 可以 NULL；冇就回 0

// 寫：value 為 NULL 或 len=0 → 刪除。長度超過 NC_DB_VAL_MAX 或記錄滿 → INVALID_SIZE。
esp_err_t nc_db_put(uint32_t key, const void *data, uint16_t len);
esp_err_t nc_db_put_u32(uint32_t key, uint32_t v);
esp_err_t nc_db_del(uint32_t key);

// 迭代（key 升序？唔保證；順序 = 寫入順序）。cb 回非 OK 就停。
typedef esp_err_t (*nc_db_iter_cb_t)(void *ud, uint32_t key, uint8_t type,
                                     const void *data, uint16_t len);
esp_err_t nc_db_iter(nc_db_iter_cb_t cb, void *ud);

// 測試／診斷用：釋放 RAM（下次用重新 load）。
void nc_db_reset(void);

#ifdef __cplusplus
}
#endif
