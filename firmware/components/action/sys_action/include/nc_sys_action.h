// sys 域（0x10xx）— 對齊 mp_Net-Core slave/schema/sys.json 的已實作子集。
//
// 已實作 handler：
//   0x1002 SLAVE_ANNOUNCE   節點開機公告（單向、不回；discovery 靜態喺呢個 component）
//   0x1005 SYS_TASK_QUERY   → 0x1006 SYS_TASK_RSP（nc_task_list_json）
//   0x100D IDENTIFY_REQ     → 0x100E IDENTIFY_RSP（抖動後單播去 reply_cid）
//   0x100E IDENTIFY_RSP     主控側記 cid＋MAC（nc4_espnow_note_identify_rsp）
//   0x100F REBOOT           （可帶 delay_ms u32；reboot 前 commit state）
//   0x1016 SET_MASTER       （master_cid u16 → NVS＋所有 decoder）
//
// 0x1002／0x100D／0x100E 的廣播政策例外一齊住喺呢個 component。
// 未實作（屬 sys.json，等需求）：0x1001／0x1004／0x1007–0x100C／0x1010–0x1015／0x1017／0x1018。
#pragma once

#include "nc4.h"
#include "nc_action.h"

#ifdef __cplusplus
extern "C" {
#endif

// 指令表（靜態）：由 NC_ACTION_TABLE_DEF 的 constructor 自己登記。
extern const nc_action_table_t nc_sys_action_table;

// main 喺 node_identity_init() 讀完 cid 之後交過來；discovery 公告／IDENTIFY_RSP
// 要用。只會喺開機設一次（SET_MASTER 改嘅係 master_cid，唔係 cid）。
void nc_sys_action_set_cid(uint16_t cid);

// 開機公告（0x1002）：links／TX task 起好之後由 main 叫一次；USB 出口唔發。
void nc_sys_action_announce(void);

#ifdef __cplusplus
}
#endif
