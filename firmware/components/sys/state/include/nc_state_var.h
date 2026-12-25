// nc_state_var.h — 將 NCSTATE store 的數值當「輸入變量」讀（UI JSON 參數用）。
//
// 一個變量名可以係：
//   · state schema 名稱：NC_KEY_SYS_FRAME_MS
//   · key id：0x00000002（亦接受十進位）
//   · 人讀 alias：sys.frame_interval_ms（unit.name，name = schema path 最後一段）
// 只讀 NCSTATE 嘅 store（nc_state_get_*）；store 冇（sparse）→ false，唔會假 0。
//
// 2026-12-25 用家方向：JSON 的所有輸入參數（cmd.data／named action arg／timer arg／
// bind args）可以填變量；所有變量只經 status manager（NCSTATE store）讀。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// 名 → state key；未知 → false。
bool nc_state_var_key(const char *name, uint32_t *out_key);

// 讀現時 store 值（UINT／SINT／BOOL；BYTES 未支援 → false）。
bool nc_state_var_get_i64(const char *name, int64_t *out);

// 格式化做文字（int64 → 十進位；bool → "0/1"）；讀唔到 → false。
bool nc_state_var_get_str(const char *name, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
