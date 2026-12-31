// nc_wav.h — 純 C WAV header reader（2026-12-31）。
//
// 只讀 header／chunk 表，唔讀 PCM 本體；畀 audio runtime 同 host test 用。
// 支援：RIFF/WAVE、PCM（format tag 1）、16-bit、mono／stereo、任意 sample rate
// （44.1k 契約由 nc_audio_engine 驗，reader 本身只忠實報告 header）。
// 容忍 LIST/INFO 等未知 chunk（依 RIFF word-align 跳過）；`data` chunk 聲明長度
// 大過實際檔案時，natural frame count 以實際可讀 bytes 為準（truncated=true）。
// `data` size = 0xFFFFFFFF（串流 WAV 常見）→ 當「讀到 EOF」。
//
// 唔支援：WAVE_FORMAT_EXTENSIBLE、float、8/24/32-bit、>2 channels、RF64。
// 呢啲會回明示錯誤（唔會靜默當 PCM）。
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NC_WAV_OK = 0,
    NC_WAV_ERR_ARG,                 // NULL 參數
    NC_WAV_ERR_OPEN,                // fopen 失敗
    NC_WAV_ERR_IO,                  // seek／read 失敗
    NC_WAV_ERR_RIFF,                // 唔係 RIFF/WAVE
    NC_WAV_ERR_FMT,                 // 冇 fmt chunk／fmt 欄位自相矛盾
    NC_WAV_ERR_DATA,                // 冇 data chunk
    NC_WAV_ERR_UNSUPPORTED_FORMAT,  // format tag != 1（非 PCM／extensible）
    NC_WAV_ERR_UNSUPPORTED_BITS,    // bits != 16
    NC_WAV_ERR_UNSUPPORTED_CHANNELS,// channels 唔係 1／2
} nc_wav_err_t;

typedef struct {
    uint16_t format_tag;        // 1 = PCM（其他已拒絕）
    uint16_t channels;          // 1 = mono、2 = stereo
    uint16_t bits_per_sample;   // 16
    uint16_t block_align;       // channels * 2
    uint32_t sample_rate;
    uint32_t byte_rate;         // sample_rate * block_align
    uint32_t data_offset;       // 檔案內 PCM data 起點
    uint32_t declared_data_bytes; // data chunk header 寫嘅長度（可能 0xFFFFFFFF）
    uint32_t data_bytes;        // 實際可讀（clamp 去檔案大小，對齊 block_align）
    uint32_t total_frames;      // natural frame count = data_bytes / block_align
    bool     truncated;         // header 聲明長度 > 實際檔案 bytes
} nc_wav_info_t;

const char *nc_wav_err_name(nc_wav_err_t err);

// 由 FILE* 解析；會 seek 去 0，完成後位置不定。唔會關 fp。
esp_err_t nc_wav_parse_fp(FILE *fp, nc_wav_info_t *out, nc_wav_err_t *why);

// 開檔 → parse → 關檔。檔案唔存在回 ESP_ERR_NOT_FOUND（why=OPEN）。
esp_err_t nc_wav_parse_file(const char *path, nc_wav_info_t *out, nc_wav_err_t *why);

#ifdef __cplusplus
}
#endif
