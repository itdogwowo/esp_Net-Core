// pixel 域（0x31xx）— 對齊 mp_Net-Core slave/schema/pixel.json 的 8 條。
//
// 已實作 handler：
//   0x3101 MODE_LIST_QUERY    → 0x3102 MODE_LIST_RSP（mode_type, count, id u16 LE ×N）
//   0x3102 MODE_LIST_RSP       remote feed（接收端；本地有 local 目錄就唔食）
//   0x3103 MODE_GET           → 0x3104 MODE_GET_RSP（type, id, elapsed_ms, total_ms, running）
//   0x3105 MODE_SET           （mode_type, mode_id, start_delay_ms u16, brightness u8；冇 ACK）
//   0x3106 MODE_STOP          （action u8；0=暫停／1=熄燈；冇 ACK）
//   0x3107 MODE_DETAIL_QUERY  → 0x3108 MODE_DETAIL_RSP（type, id, total_ms, name str16）
//   0x3108 MODE_DETAIL_RSP     remote feed（接收端；本地有 local 目錄就唔食）
//
// 0x3104 係回覆（由 0x3103 handler 發），唔另登記 handler。
// 0x3101/0x3102/0x3107/0x3108 永遠編入（模式目錄住 sys/mode）；0x3103/0x3105/0x3106
// 要 render_task 有 build + CONFIG_NETCORE_CONTENT=y 才編入。
#pragma once

#include "nc4.h"
#include "nc_action.h"

#ifdef __cplusplus
extern "C" {
#endif

// 指令表（靜態）：由 NC_ACTION_TABLE_DEF 的 constructor 自己登記。
extern const nc_action_table_t nc_pixel_action_table;

#ifdef __cplusplus
}
#endif
