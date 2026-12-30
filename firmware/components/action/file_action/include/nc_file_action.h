// NC4 file 域的唯讀子集 + FAT 狀態切換。
//
// 實作範圍（對齊 mp_Net-Core 的 slave/schema/*.json）：
//   0x2005 FILE_QUERY   → 0x2006 FILE_QUERY_RSP   （任何模式都答得到）
//   0x1103 STATUS_SET → 0x1104 STATUS_ACK 已搬 action/status_action（2026-12-30）；
//   本 component 只保留 FILE_MKDIR（0x200C）沿用 0x1104 回覆。
//   讀不到時回 0x2010 FILE_ERROR_RSP（err_busy=1）
//
// 讀寫分離：
//   讀 → 主機擁有 FAT 時走唯讀視圖（回覆 pending=1，可能過期/半截）
//   寫 → 才需要 STATUS_SET {"System":{"file_mode":1}} 接管
#pragma once

#include "nc4.h"
#include "nc_action.h"

#ifdef __cplusplus
extern "C" {
#endif

// 指令表（靜態）：由 main 交給 nc_action_init()。
extern const nc_action_table_t nc_file_action_table;
// 只做非註冊的初始化（psa_crypto_init）。
void nc_file_action_init(void);
// 增量掃描：由 nc4_bus 的 tick hook 每輪叫一次（最多處理一個檔）。
void nc_file_scan_tick(void);

// 檔案索引（res_index）查詢：經統一狀態管理器搜尋；path 係邏輯路徑（例 "/pixel/modes/demo.json"）。
typedef struct {
    char     path[192];
    uint32_t size;
    uint8_t  flags;
} nc_file_index_ent_t;
bool nc_file_index_find(const char *path, nc_file_index_ent_t *out);

#ifdef __cplusplus
}
#endif
