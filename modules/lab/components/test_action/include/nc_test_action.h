// 測試指令（0xF00x / 0x181x）：test_action 部分集中在這裡，受 NC_ENABLE_TESTS gate。
//
// 約定（execution-rules §6／鐵律 11）：測試指令放 modules/lab/components/test_action/，
// 正式映像唔編譯。表由 NC_ACTION_TABLE_DEF 的 constructor 自己登記，main 唔使 call；
// RX 診斷經 nc4_diag hooks（main 安裝）讀，開機 hook 亦經 nc4_diag。
// ⚠️ 0xF0xx 唔全部受呢個 gate：production component 的 15 條歷史 0xF0xx 見
// docs/01_protocol/commands.md §3。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "nc4.h"
#include "nc4_diag.h"
#include "nc_action.h"

#ifdef __cplusplus
extern "C" {
#endif

// 測試指令要讀的 RX 診斷（住喺通道裝配層；經 nc4_diag 註冊）。
typedef nc4_diag_hooks_t nc_test_action_hooks_t;

// 指令表（靜態）：由 constructor 交給 nc_action_init_all()。
extern const nc_action_table_t nc_test_action_table;
// 設定 hooks（測試指令要讀的 RX 診斷）；現時 repo 冇 caller，保留畀 host／lab。
void nc_test_action_init(const nc_test_action_hooks_t *hooks);
// 測試版開機自動起 ESP-NOW（B 冇 CDC 時也可以做兩板互轉）。
void nc_test_action_espnow_boot(nc4_decoder_t *decoder);
// P4 測試版：開機後自動對 peer 跑吞吐掃描（走 0xF050 同一條路徑）
void nc_test_action_netauto_boot(void);

#ifdef __cplusplus
}
#endif
