// nc_player_read.h — player_read_task（讀入 stage；2026-12-26 拆分＋read-ahead）。
//
// service 介面（queue＋task notify）：open(entry) → next/start/wait → close()
// 2026-12-26 read-ahead：start() 即刻排 NEXT 落 task、wait() 等結果；player_task
// 雙 buffer：wait 第 i 格後即 start 讀 i+1，再 decode/mix 第 i 格（read 同 decode/mix 重疊）。
// 支援 raw RGB565／JPEG sequence／MJPEG AVI（同 nc_media 一致）。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "nc_media.h"

#ifdef __cplusplus
extern "C" {
#endif

bool nc_player_read_open(const nc_media_entry_t *e);
// 2026-12-31 mode video track：由 media 第 start_frame 格開始，最多讀 frame_count 格。
// start_frame 要 < e->frames；frame_count 要 >=1 且 start_frame+frame_count <= e->frames。
// RAW：fseek 到 frame；AVI：跳過 start_frame 個 video chunk；JPEG seq：由第 start_frame 張開始。
// 範圍唔啱／檔案同 probe 唔一致 → open 失敗（false），唔會靜默讀錯格。
bool nc_player_read_open_range(const nc_media_entry_t *e, uint32_t start_frame,
                               uint32_t frame_count);
bool nc_player_read_next(uint8_t *dst, size_t cap, size_t *len_out,
                         bool *is_raw_out, uint32_t timeout_ms);

// 2026-12-26 read-ahead：start 即刻排一個 NEXT request 落 read task（唔等讀完），
// wait 等佢完成；player_task 用雙 buffer 喺 decode/mix 當前格時讀下一格。
// 一次最多一個 async request 未 wait；start 唔會覆蓋 pending。
bool nc_player_read_start(uint8_t *dst, size_t cap, uint32_t timeout_ms);
bool nc_player_read_wait(size_t *len_out, bool *is_raw_out, uint32_t timeout_ms);
void nc_player_read_close(void);

#ifdef __cplusplus
}
#endif
