// nc_ui_data.h — UI runtime 的「具名 action」＋「具名 data key」（內部標頭）。
//
// JSON spec 只引用名，唔可以內嵌程式碼（安全、可驗證、唔會跑爛部機）。
// 缺 action／缺 key 要**大聲報錯**（鐵律 9：唔准靜默）。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NC_UI_MAX_ACTIONS  12
#define NC_UI_ITEM_STR_MAX 24
#define NC_UI_MAX_BIND_KEYS 16

// ── items provider（list widget 用）──
// 回傳「設計資料清單」：JSON spec 只寫 provider 名，唔可以內嵌資料。
typedef struct {
    char id[NC_UI_ITEM_STR_MAX];     // 穩定 key（例 page id）
    char title[NC_UI_ITEM_STR_MAX];
    char desc[NC_UI_ITEM_STR_MAX];
    char icon[NC_UI_ITEM_STR_MAX];
    char accent[16];
} nc_ui_item_t;

bool nc_ui_items_known(const char *key);
int  nc_ui_items_count(const char *key);                       // -1 = 未知
bool nc_ui_items_get(const char *key, int idx, nc_ui_item_t *out);

// 開機一次：讀 /data/config/network.json（缺檔用預設）＋登記 action。
void nc_ui_data_init(void);

// 具名 binding：找唔到 → false（呼叫端要報錯）。
bool nc_ui_key_str(const char *key, char *out, size_t cap);
bool nc_ui_key_u32(const char *key, uint32_t *out);
bool nc_ui_key_bool(const char *key, bool *out);
bool nc_ui_key_known(const char *key);

// 具名 action：-1 = 未知（spec load 時要拒絕）。arg 可以 NULL（page.enter 要 arg）。
int  nc_ui_action_find(const char *name);
void nc_ui_action_call(int idx, const char *arg);
const char *nc_ui_action_name(int idx);
int  nc_ui_action_count(void);

// 示範 action 的內部狀態（status 用）
uint32_t nc_ui_data_events(void);

#ifdef __cplusplus
}
#endif
