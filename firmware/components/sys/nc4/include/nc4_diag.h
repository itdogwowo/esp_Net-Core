// 診斷 hook 註冊（production，唔屬測試）：通道裝配層（main）提供 RX 診斷，
// 測試／lab 組件（test_action）讀取。方向：lab → nc4_diag ← main。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "nc4.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t (*rx_counter)(int idx);   // 0=resync 1=frames 2=hub_full 3=sel 4=sel_to
    uint64_t (*rx_fill_us)(void);
    bool (*frame_align)(void);
    void (*reset_rx)(void);
} nc4_diag_hooks_t;

void nc4_diag_set_hooks(const nc4_diag_hooks_t *hooks);
const nc4_diag_hooks_t *nc4_diag_hooks(void);

// 作用中的 decoder（main 建立後登記）＋開機後的 lab boot hook。
void nc4_diag_set_active_decoder(nc4_decoder_t *decoder);
nc4_decoder_t *nc4_diag_active_decoder(void);
typedef void (*nc4_diag_boot_fn_t)(void);
void nc4_diag_set_boot_hook(nc4_diag_boot_fn_t fn);
void nc4_diag_run_boot_hook(void);

#ifdef __cplusplus
}
#endif
