// 模式目錄（mode catalog）—— 全板**唯一一本**模式清單。
//
// 為什麼要抽出來（2026-12-07 用家定案，對齊 mp_Net-Core 的 ConfigManager）：
//   · 以前 0x3101 由 pixel 任務答（讀本地掃描表）；冇 pixel 的板（例如控制面板）
//     連 handler 都冇 → timeout，UI 又自己硬編碼一份，變成三個真相。
//   · 控制面板要面對**兩種來源**：本地掃描（/pixel/modes/*.json）同遠端查詢
//     （0x3101 清單 → 0x3107 逐一細節）。所以要有一本目錄，兩邊都寫得入，
//     其他所有人（UI／NC4）只讀這一本。
//
// 定案語義：
//   1. **單一目錄**：控制多個節點是用「廣播同一個 mode id」，唔會每個節點一份。
//   2. **最後寫入者勝**：local 掃描同 remote 查詢都會整份覆蓋；因為 pixel
//      冇回寫機制（改模式只會改 JSON 檔），last-writer-wins 係安全嘅。
//   3. **先取 id 佔位，再取詳情**：remote 先 0x3101 拿 id 清單（名留空），
//      再 0x3107 逐一補名（節流落盤）——同舊專案一樣。
//
// 儲存：`/data/cache/modes.ncst`（NCMODES）。為什麼放 cache：
//   目錄係「可重建（本地掃描）或可再取（遠端查詢）」的累積物；
//   真正嘅 user data（最後選咗邊個 mode）另存 `/data/cache/store.ncst`。
//
// 檔案佈局（全 LE）：
//   header 20 B： "NCMODES\0" | ver u16 | source u8 | reserved u8 |
//                 count u32 | records_crc u32
//   record     ： id u16 | maxF u16 | steps u32 | name_len u8 | name[name_len]
//   —— **ver 3（2026-12-08）**：record 多咗 `maxF`（模式每次播放上限；0=跟效果
//      自然長度）＋`steps`（一輪幾多步；時間 = steps × frame_interval_ms）。
//      ver 2 讀得（有 steps、冇 maxF）、ver 1 都讀得（只有 id＋名）；舊檔開機後由
//      local 掃描補返並重寫 ver 3。整份原子覆寫（.tmp → fsync → rename）；清單細
//      （≤64 筆），唔需要 append。
//   —— remote 來源（0x3101／0x3107）協議冇 maxF → 記 0（如實）；steps 由 0x3108
//      的 total_ms ÷ frame_interval_ms 還原。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NC_MODE_CAT_MAX    64
#define NC_MODE_NAME_MAX   32

// NCSTORE（/data/cache/store.ncst）的 key：用者最後選中的 mode id（目錄命名空間
// `(type<<8)|mode_id`）。同 `modes.ncst` 目錄分開：目錄係可重建清單，這是 user data。
// UI（cp_confirm）寫，paint 開機讀——**兩個 component 用同一條 key**，唔好各自寫死。
#define NC_MODE_DB_KEY_LAST 0x4D4F4445u   // 'MODE'

// 目錄來源：誰最後寫入
typedef enum {
    NC_MODE_SRC_NONE   = 0,   // 未有來源（開機後、雙方都未動作）
    NC_MODE_SRC_LOCAL  = 1,   // 本機 pixel 掃 /pixel/modes/*.json 覆蓋
    NC_MODE_SRC_REMOTE = 2,   // 0x3101／0x3107 查返嚟
} nc_mode_src_t;

typedef struct {
    uint16_t id;                      // (mode_type << 8) | mode_id
    uint16_t maxF;                    // 每次播放上限（幀）；0=唔限；remote 冇 → 0
    uint32_t steps;                   // 一輪幾多步（視覺帧）；0 = 未知（remote／.nce）
    char     name[NC_MODE_NAME_MAX + 1];
} nc_mode_ent_t;

// 開機：讀 /data/cache/modes.ncst（缺檔／壞檔 = 空目錄，唔會死）。
esp_err_t nc_mode_catalog_boot(void);
// 重新由磁碟載入（測試／直接注入 modes.ncst 之後用）；會清走 RAM 再讀。
esp_err_t nc_mode_catalog_reload(void);

uint8_t  nc_mode_catalog_source(void);          // nc_mode_src_t
uint32_t nc_mode_catalog_count(void);
// 內容版本：每次成功寫入／reload +1。UI／快取用來判斷「有冇變」。
uint32_t nc_mode_catalog_gen(void);
const nc_mode_ent_t *nc_mode_catalog_at(uint32_t i);
const nc_mode_ent_t *nc_mode_catalog_find(uint16_t id);

// 寫入來源①：本機 pixel 掃完之後，整份覆蓋（source=local，立即落盤）。
esp_err_t nc_mode_catalog_set_local(const nc_mode_ent_t *list, uint32_t n);

// 寫入來源②：remote 清單（整份替換、名先留空、立即落盤）。
esp_err_t nc_mode_catalog_set_remote_ids(const uint16_t *ids, uint32_t n);
// 整份覆寫之前，用目錄「已經知道」的 steps／maxF／名 補返清單裡的 0／空字串。
// 為什麼需要（2026-12-08）：remote 協議冇 maxF、steps 要對方報 0x3108 才有；
// 如果一次 self-fetch 有查詢失敗／對方唔知長度，整份覆寫就會把本機已知的步數
// 清成 0，之後 0x3107 只答 total_ms=0。0 一律當「未知」，唔好當「知 0」。
void nc_mode_catalog_fill_known(nc_mode_ent_t *list, uint32_t n);
// 寫入來源②：整份已帶名／步數的 remote 目錄（self-fetch 一次過換：唔會中途清空
// 目錄／步數，亦只落盤一次）。entries 會按 id 升序排。
// 注意：這是**整份覆寫**（last-writer-wins）；要保住已知值先叫 nc_mode_catalog_fill_known()。
esp_err_t nc_mode_catalog_set_remote(const nc_mode_ent_t *list, uint32_t n);
// 寫入來源②：remote 逐一細節（只改 RAM；tick 節流落盤）。
// `steps` = 0 表示「對方冇報長度」；>0 才覆蓋（0x3108 的 total_ms / interval 換算）。
esp_err_t nc_mode_catalog_set_remote_name(uint16_t id, const char *name, uint32_t steps);

// 清空（連 source 一齊清）。
esp_err_t nc_mode_catalog_clear(void);

// 落盤（force=TRUE 繞過節流）。有 dirty 才寫。
esp_err_t nc_mode_catalog_flush(bool force);

// decode loop tick：把 dirty 的目錄節流落盤（最多每 2 s 一次）。
void nc_mode_catalog_tick(void);

#ifdef __cplusplus
}
#endif
