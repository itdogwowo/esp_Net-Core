// nc_player_read.h — player_read_task（讀入 stage；2026-12-26 流水線拆分第一版）。
//
// 同步 service 介面（由 player_task 逐 frame 叫；queue＋task notify 實作）：
//   open(entry) → next(dst, cap, &len, &is_raw) → close()
// 支援 raw RGB565／JPEG sequence／MJPEG AVI（同 nc_media 一致）。
// 第一版係 player_task 順序 call，未做 read/decode 重疊 ring；之後可加 queue。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nc_media.h"

#ifdef __cplusplus
extern "C" {
#endif

bool nc_player_read_open(const nc_media_entry_t *e);
bool nc_player_read_next(uint8_t *dst, size_t cap, size_t *len_out,
                         bool *is_raw_out, uint32_t timeout_ms);
void nc_player_read_close(void);

#ifdef __cplusplus
}
#endif
