// nc_mode_media_state.h — mode JSON media tracks 的「播放意圖」共享狀態（2027-01-02）。
//
// 分層（用家 2027-01-02 定案）：
//   · mode manager（render_task/nc_px_content）係唯一 writer：佢只發佈「而家
//     應該播邊個 token 的 video／audio track、由第幾步開始、係咪 playing」。
//   · player_task 係唯一 player controller：自己訂閱呢份 snapshot，決定幾時
//     start／stop video（nc_player_play_track／stop）同 audio（nc_audio_mode_*）。
//   · render_task／pixel 唔再直接叫 player 或 audio API；player_task 唔需要
//     讀 pixel mode table（避免 paint reload 時 pointer 被 free 的 race）。
//
// 同 nc_mode_state.h 一樣用 seqlock：writer 得一個（content tick），reader
// 可以跨 task 讀；違反嘅話會靜靜播錯 mode，所以只有 reader 讀 coherent snapshot。
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NC_MODE_MEDIA_PATH_MAX 128
#define NC_MODE_MEDIA_VIDEO_MAX 1
#define NC_MODE_MEDIA_AUDIO_MAX 4

// phase（2027-01-02 prepare barrier）：PREPARE = owner 做檔案預備、時間軸未起步；
// RUN = 全部 prepared，content 已 release 時間軸；IDLE = 停／未 ready。
#define NC_MODE_MEDIA_PHASE_IDLE     0u
#define NC_MODE_MEDIA_PHASE_PREPARE  1u
#define NC_MODE_MEDIA_PHASE_RUN      2u

typedef struct {
    char     file[NC_MODE_MEDIA_PATH_MAX];
    uint32_t start_frame;
    uint32_t delay_frames;
    uint32_t frames;
} nc_mode_media_track_t;

typedef struct {
    nc_mode_media_track_t base;
    uint8_t               volume;   // 0..100
} nc_mode_media_audio_track_t;

typedef struct {
    uint32_t seq;          // publisher 每次 publish 遞增；reader 對比版本
    uint32_t token;        // mode playback instance token（同 nc_mode_state）
    uint16_t mode;         // 協議 mode id（0x01xx）；0 = 未播
    uint16_t frame_ms;     // 一個 mode 格幾多 ms
    uint32_t step;         // manager observed step
    uint32_t steps_total;  // 0 = 未知／不限
    uint8_t  play_state;   // NC_MODE_PLAY_*（nc_mode_state.h）
    uint8_t  valid;        // 1 = RUN 且可以播；PREPARE 期間 = 0
    uint8_t  phase;        // NC_MODE_MEDIA_PHASE_*
    uint32_t prep_id;      // 每次 prepare 遞增；owner ack 用（見 nc_mode_media_prep.h）
    uint8_t  n_video;      // 0..1
    uint8_t  n_audio;      // 0..4
    uint8_t  audio_limit;  // 0..100
    nc_mode_media_track_t video_tracks[NC_MODE_MEDIA_VIDEO_MAX];
    nc_mode_media_audio_track_t audio_tracks[NC_MODE_MEDIA_AUDIO_MAX];
} nc_mode_media_state_t;

// ── publisher（只有 content tick 叫）────────────────────────────
void nc_mode_media_state_publish(const nc_mode_media_state_t *st);

// ── reader（player_task mode loop 叫）───────────────────────────
bool nc_mode_media_state_get(nc_mode_media_state_t *out);

#ifdef __cplusplus
}
#endif
