// nc_audio_engine.h — 4 軌 s16 定點混音 engine（2026-12-31）。
//
// 由 nc_audio_mode.c（firmware mode session）同 host test 直接用。
// 唔知 FreeRTOS／I2S；只做「timeline 上嘅 sample → stereo s16 PCM」。
// 混音語義／格式契約見 nc_audio.h 頂部（單一真相）。
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "nc_audio.h"
#include "nc_wav.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    FILE *fp;                  // NULL = 未開／已關／錯誤
    nc_wav_info_t wav;
    bool     mono;
    bool     truncated;        // 播放中短讀（檔案被截短）→ 已補靜音
    bool     io_error;         // 播放中 seek／read error
    uint32_t start_frame;
    uint32_t delay_frames;
    uint32_t frames;           // 要求格數（0 = natural）
    uint32_t natural_frames;
    uint32_t play_samples;
    uint32_t play_mode_frames;
    uint32_t end_mode_frame;
    uint32_t read_pos;         // 下一個要讀嘅 local sample
    uint8_t  volume;
    uint8_t  err;              // start error（NC_AUDIO_OK = 冇）
    uint8_t  state;            // nc_audio_track_state_t
} nc_audio_track_t;

typedef struct {
    nc_audio_track_t tr[NC_AUDIO_MAX_TRACKS];
    uint8_t  n;
    uint8_t  limit;
    uint16_t frame_ms;
    uint32_t samples_per_mode_frame;
    uint32_t total_mode_frames;
    uint64_t total_samples;
    uint64_t sample_pos;       // global mode-timeline sample index 已 render
    uint32_t mode_frame;       // 而家喺邊個 mode 格
    uint32_t frame_offset;     // 該格入面已 render 幾多 sample
    uint8_t  err;              // start error（first）
    uint8_t  nfailed;
    bool     failed;
    bool     done;
    bool     valid;
} nc_audio_engine_t;

// 驗證＋開檔＋計時間軸。任何一軌失敗 → 全部關檔、回 error；engine 只可 close。
// （caller 個 track 陣列只喺呢個 call 內讀；engine 自己 copy 欄位同持有 FILE*。）
esp_err_t nc_audio_engine_start(nc_audio_engine_t *e,
                                const nc_px_audio_track_t *tracks, uint8_t n,
                                uint8_t limit, uint16_t frame_ms);
void nc_audio_engine_close(nc_audio_engine_t *e);

// 由現時 timeline cursor 連續 render 最多 max_frames 個 stereo frames 去 dst
// （interleaved L,R）。*out_frames = 實際 render 數（timeline 到尾會少過
// max_frames／0）。可以跨 mode 格邊界；每一 sample 都做 gain＋sum＋limiter＋clamp。
esp_err_t nc_audio_engine_render(nc_audio_engine_t *e, int16_t *dst,
                                 uint32_t max_frames, uint32_t *out_frames);

bool     nc_audio_engine_finished(const nc_audio_engine_t *e);
void     nc_audio_engine_get_status(const nc_audio_engine_t *e,
                                    nc_audio_status_t *out);

#ifdef __cplusplus
}
#endif
