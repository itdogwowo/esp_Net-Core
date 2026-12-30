// status 域（0x11xx）— 對齊 mp_Net-Core slave/schema/status.json（＋esp 擴充）。
//
// 已實作 handler：
//   0x1101 STATUS_GET  → 0x1102 STATUS_RSP（keys：空 = 盡量全部、"? "= 目錄、
//                        其餘逗號分隔；一頁一個 block，尾段 more(u8)+timeout_ms(u16)）
//   0x1103 STATUS_SET  → 0x1104 STATUS_ACK（System.file_mode／fs_format／log_debug_mode、
//                        {"state":{key,value,persist}}、{"wifi":{"cred":…}}）
//   0x1105 ROUTE_GET   → 0x1106 ROUTE_RSP（esp 擴充；唔喺 mp schema）
//
// STATUS_GET 本體（status_put_*／k_status_blocks／分頁）同 STATUS_SET 全部住
// 呢個 component。探測結果（config probe／SD／開機計時／cid／decoder 數）由 main
// 持有；main.c 定義強嘅 nc_status_info_get()（見下面 struct），status_action.c
// 用弱引用叫佢。冇 main（host test）時用預設值，STATUS 仍然回合法 JSON。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nc4.h"
#include "nc_action.h"

#ifdef __cplusplus
extern "C" {
#endif

// main → status_action 的資料契約（main 嘅 static probe globals 快照）。
// 每次 STATUS_GET 都叫一次；SD 掛載／USB 交接之後嘅狀態即時反映。
typedef struct {
    // config 探測（main: s_cfg_*）
    int cfg_app_ready;          // -1 = 未探測；1 = FAT 有掛上
    int cfg_errno;
    int cfg_open_ok;
    uint32_t cfg_hdr;
    int fmt_err;
    // SD 探測（main: s_sd_*）
    int sd_err;
    uint64_t sd_mb;
    uint64_t sd_vfs_mb;
    int sd_probe_errno;
    int sd_statvfs_errno;
    int sd_fr;
    int sd_vfs_mounted;
    char sd_drive[8];
    // 開機 hash／計時（main: s_cfg_fat_*／s_*_us／s_state_apply_n）
    uint32_t cfg_fat_hash;
    int cfg_fat_match;
    uint32_t cfg_parse_us;
    uint32_t state_sync_us;
    uint32_t cred_boot_us;
    uint32_t state_apply_n;
    // 身份／decoder（main: s_cid／s_ndec／s_decoder[0]）
    uint16_t cid;
    int ndec;
    int rep_ps;                 // decoder0 的回覆幀係唔係在 PSRAM
    // build-time 腳位對照活化（main 從 nc_port_* 計好；status_action 唔 include nc_port.h）
    unsigned act_src;
    unsigned act_n;
    unsigned act_build_en;
    unsigned act_run_en;
    char act_run[80];
} nc_status_info_t;

// 指令表（靜態）：由 NC_ACTION_TABLE_DEF 的 constructor 自己登記。
extern const nc_action_table_t nc_status_action_table;

#ifdef __cplusplus
}
#endif
