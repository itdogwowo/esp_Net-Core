// nc_px_catalog.h — 效果目錄（effects.json 的 "catalog"）：開機掃描後生成。
//
// 為什麼要目錄：`/data/pixel/effects/` 有三種載體（effects.json、*.json、*.nce），
// 每個效果可收什麼參數只有載入之後才知道（`.nce` 自述 schema）。開機掃描完、
// ncm 載入完 → 把「有咩效果、各自食咩 key」寫返入 effects.json，讓主機（WebMaster／
// 人／agent）讀一份檔就知，唔使另開 API。
//
// 寫入紀律：
//   · **只替換／插入 `"catalog"` 這一個 top-level member**，effects.json 其餘內容
//     （包括使用者手寫的 effects／_comment／排版）原封不動 —— 用文字拼接，唔用 cJSON。
//   · 內容同上次一樣 → **唔寫檔**（開機零 flash 磨損）。
//   · 寫入先落 `.tmp` 再 rename（斷電最多留舊版，唔會半截）。
//   · effects.json 不存在／壞 JSON → 唔建立、唔覆蓋，只回錯誤（呼叫端 log）。
//
// 參數自述由 caller 注入（`nc_px_cat_lookup_t`），所以這一層唔依賴 ncm：
// boot 接線（modules/lab/components/test_ncm_action）用 ncm 的 getter 填。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NC_PX_CAT_KEY_MAX 16

// type 值同 nc_mod_abi.h 的 NC_MOD_PARAM_TYPE_*（呢層唔 include ncm header）
#define NC_PX_CAT_TYPE_U16   0
#define NC_PX_CAT_TYPE_I16   1
#define NC_PX_CAT_TYPE_BOOL  2
#define NC_PX_CAT_TYPE_COLOR 4      // 顏色表 ID（u16；唔係 packed RGB）

typedef struct {
    uint8_t  slot;      // 0..254
    uint8_t  type;      // NC_PX_CAT_TYPE_*
    uint16_t min;
    uint16_t max;
    uint16_t def;
    char     key[NC_PX_CAT_KEY_MAX];
} nc_px_cat_param_t;

// 效果自述的「頭」：總 slot 數 = 6 標準 + extras（可變長度，最多 255）。
typedef struct {
    bool     ok;         // 已載入且可執行
    uint16_t px;         // 輸出值數（0 = 未知）
    uint8_t  nparam;     // 總 slot 數（含標準 6 個）
} nc_px_cat_head_t;

// 按效果名查 `.nce` 自述：
//   · *head 一定填（name 存在）；
//   · param != NULL 時填第 0..cap-1 個 slot（cap 通常 = head->nparam）。
// 回 false = 唔係外置效果／未載入。
typedef bool (*nc_px_cat_lookup_t)(const char *name, nc_px_cat_head_t *head,
                                   nc_px_cat_param_t *param, uint8_t cap);

// 生成目錄並更新 <dir>/effects.json。
//   dir = 用 nc_store_fs_base() 砌的效果目錄（例如 "/data/pixel/effects"）
// 回 ESP_OK（包括「內容冇變、冇寫檔」）；ESP_ERR_NOT_FOUND = 冇 effects.json；
// 其他 = 讀／寫／併入失敗（呼叫端只 log，唔好令開機失敗）。
esp_err_t nc_px_catalog_write(const char *dir, nc_px_cat_lookup_t get);

// 純函式（host 測試直接叫）：把目錄文字 cat（JSON 值，例如 {"version":1,...}）
// 併入 effects.json 文字。*changed = false 代表已有完全相同內容（*out = NULL）。
// 成功時 *out = malloc 的新文字（caller free）。
esp_err_t nc_px_catalog_merge(const char *json, size_t len, const char *cat,
                              char **out, bool *changed);

#ifdef __cplusplus
}
#endif
