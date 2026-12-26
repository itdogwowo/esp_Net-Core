// nc_player_decode.h — player_decode_task（JPEG decode stage；2026-12-26 拆分第一版）。
// 同步 service 介面：caller 提供 JPEG bytes＋RGB565_BE output buffer；task 內 decode。
// raw RGB565 唔使經呢度（player_task 直接交 player_mix_task）。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

bool nc_player_decode_jpeg(const uint8_t *in, size_t in_len,
                           uint8_t *out, size_t out_cap,
                           uint16_t expect_w, uint16_t expect_h,
                           uint32_t timeout_ms);

#ifdef __cplusplus
}
#endif
