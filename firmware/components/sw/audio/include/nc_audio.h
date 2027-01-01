// nc_audio.h — mode JSON `audio.tracks[]` 播放 runtime 的公開 API（2026-12-31）。
//
// 分層：
//   · sw/audio（本 component，純 C，唔識 FreeRTOS／I2S）：
//       nc_wav.h          WAV header reader
//       nc_audio_engine.h 4 軌 s16 定點混音＋soft limiter＋時間軸
//       本檔              mode session：start／stop／pump／status／模式長度估算
//   · tasks/audio_task（firmware）：註冊 I2S 或 null sink 的 backend，loop 叫
//     nc_audio_mode_pump() 寫 PCM；host test 註冊 mock sink 行同一條 start/pump 路徑。
//
// mode 播放控制（player_task/nc_player_mode.c；2027-01-02 起）只需要：
//   （render_task／pixel 只發佈 nc_mode_media_state，唔再直接 call 呢個 API。）
//   nc_audio_mode_start(tracks, n, limit, frame_ms)
//       一次過交所有 audio tracks；本 module 自己按每軌 delay_frames／frames／
//       volume 計時間軸。start 返回前已複製所有 track 欄位、驗證＋打開檔案；
//       caller 個 tracks 陣列之後可以即刻改／覆蓋。
//   nc_audio_mode_prepare()／nc_audio_mode_go()
//       prepare barrier：prepare 只開檔／驗證／armed（唔出聲）；go 才開始。
//   nc_audio_mode_stop()
//       停／收；可隨時叫（idle 時 no-op）。唔阻塞；audio task 喺下一個 chunk
//       邊界收尾（≤ 一個 pump chunk ≈ 5.8 ms + 一次 I2S write）。
//   nc_audio_mode_status(&st)
//       診斷：active／狀態／總長／進度／每軌錯誤；audio_task 喺另一個 task 讀都安全。
//   nc_audio_mode_steps(tracks, n, frame_ms)
//       估算 audio 部分要幾多 mode 格（for pixel／content 計 mode steps）。
//
// ── 格式契約（2026-12-31）────────────────────────────────────────
//   · PCM 16-bit WAV；sample rate 必須 44100；channels 1 或 2。
//     mono → upmix 做 stereo（L=R=mono，明確轉換）；stereo 原樣。
//     非 PCM／非 16-bit／非 44.1k／>2ch → 明示拒絕（NC_AUDIO_ERR_*），
//     唔 resample、唔靜默跳過。
//   · start_frame = WAV sample frame（stereo 一對 L/R、mono 一個 sample）。
//   · 格數 f>0：samples = floor(f * frame_ms * 44100 / 1000)。
//     格數 f=0：natural 到 EOF（由 start_frame 起到檔案實際尾）。
//   · mode 格 k 的 sample 邊界 B(k) = floor(k * frame_ms * 44100 / 1000)。
//     global sample timeline 長度 = B(total_mode_frames)，其中
//       total_mode_frames = max(delay_frames + frames)            (f>0)
//                         = max(delay_frames + ceil(avail / X))   (f=0，X=frame_ms*44100/1000)
//     每軌 local sample p 喺 global sample B(delay_frames)+p 播放；
//     delay 期間輸出靜音，track 完咗之後靜音，直到 mode timeline 完。
//   · volume 0..100：gain = volume*32768/100；term = (sample*gain)>>15（算術右移）。
//   · audio.limit 0..100：lim = limit*32768/100；4 軌 term 加埋（int32）之後：
//       s >  lim → s =  lim + ((s - lim) >> 2)
//       s < -lim → s = -lim + ((s + lim) >> 2)
//     最後 clamp 去 s16 [-32768, 32767]。soft-knee 同舊 mp_Net-Core dj_task 一樣；
//     唯獨舊 code 用 ptr8 寫 s16 會 wrap，呢度明示飽和（防爆音）。
//     ⚠ limit=0 = 門檻 0（唔係靜音）：正 sample 變 s>>2、負 sample 算術右移，
//       同舊 dj_task 行為一致；要靜音請用 volume=0。
//   · 任一軌檔案缺失／格式錯／start_frame 越界／frames 超出檔案長度 →
//     start 失敗（fail closed，唔會只播其餘 track），每軌錯誤留在 status；
//     所有已開 FILE* 即刻關，冇半開 session。
//   · 播到一半檔案被截短 → 該軌補靜音＋truncated=true，唔炸；其他軌照播。
//   · 冇 memory allocation（engine 由 caller／mode runtime 持有；FILE* 由 stdio）。
//   · 唔支援 resample／8-bit／24-bit／32-bit／float／WAVE_FORMAT_EXTENSIBLE。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "nc_px_layer.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NC_AUDIO_RATE          44100u
#define NC_AUDIO_CHANNELS      2u
#define NC_AUDIO_MAX_TRACKS    NC_PX_AUDIO_TRACK_MAX   // 4
#define NC_AUDIO_PUMP_FRAMES   256u                    // audio_task「一個 chunk」≈ 5.8 ms

typedef enum {
    NC_AUDIO_OK = 0,
    NC_AUDIO_ERR_ARG,          // 參數／volume／path 唔合法
    NC_AUDIO_ERR_NO_BACKEND,   // 未註冊 sink（audio_task 未 build／未跑）
    NC_AUDIO_ERR_OPEN,         // 檔案開唔到
    NC_AUDIO_ERR_IO,           // seek／read 失敗
    NC_AUDIO_ERR_RIFF,         // 唔係 RIFF/WAVE
    NC_AUDIO_ERR_FMT,          // fmt chunk 壞／欄位唔自洽
    NC_AUDIO_ERR_DATA,         // 冇 data chunk
    NC_AUDIO_ERR_NON_PCM,      // format tag != 1（float／extensible…）
    NC_AUDIO_ERR_BITS,         // 唔係 16-bit
    NC_AUDIO_ERR_CHANNELS,     // 唔係 mono／stereo
    NC_AUDIO_ERR_RATE,         // sample rate != 44100
    NC_AUDIO_ERR_RANGE,        // start_frame 越界／frames 超出 EOF／時間軸 overflow
    NC_AUDIO_ERR_TIMEOUT,      // 等舊 session 收尾 timeout
    NC_AUDIO_ERR_SINK,         // sink open／write 失敗
    NC_AUDIO_ERR_STATE,        // 狀態唔啱（例如冇 wait_idle 但想 restart 播放中 session）
} nc_audio_err_t;

typedef enum {
    NC_AUDIO_TRACK_EMPTY = 0,
    NC_AUDIO_TRACK_DELAY,      // 未到 delay
    NC_AUDIO_TRACK_PLAYING,
    NC_AUDIO_TRACK_DONE,       // 自然播完（或 runtime 截短）
    NC_AUDIO_TRACK_ERROR,
} nc_audio_track_state_t;

typedef enum {
    NC_AUDIO_STATE_IDLE = 0,
    NC_AUDIO_STATE_PENDING,    // 已驗證／開檔，等 driver pump 接手
    NC_AUDIO_STATE_PLAYING,
} nc_audio_session_state_t;

typedef enum {
    NC_AUDIO_END_NONE = 0,
    NC_AUDIO_END_COMPLETE,     // 播完成條 timeline（自然 EOF／指定長度）
    NC_AUDIO_END_STOPPED,      // nc_audio_mode_stop() 提早收
    NC_AUDIO_END_ERROR,        // start 失敗／sink／IO error
} nc_audio_end_reason_t;

typedef enum {
    NC_AUDIO_SINK_NONE = 0,
    NC_AUDIO_SINK_I2S,
    NC_AUDIO_SINK_NULL,        // 明示 silent sink（CONFIG_NETCORE_AUDIO_I2S 未開）
    NC_AUDIO_SINK_MOCK,        // host test
} nc_audio_sink_kind_t;

typedef struct {
    uint8_t  state;            // nc_audio_track_state_t
    uint8_t  err;              // nc_audio_err_t（state=ERROR 時有意義）
    uint8_t  volume;           // 0..100
    bool     mono;             // 來源 WAV 係 mono（已 upmix）
    bool     truncated;        // 播到一半短讀（檔案被截短）→ 補靜音
    bool     io_error;         // 播到一半 seek／read error
    uint32_t start_frame;      // WAV sample frame
    uint32_t delay_frames;     // mode 格
    uint32_t frames;           // mode 要求格數（0 = natural）
    uint32_t natural_frames;   // WAV natural frame count
    uint32_t play_samples;     // 實際會播幾多 stereo sample frames
    uint32_t play_mode_frames; // 佔幾多 mode 格
    uint32_t end_mode_frame;   // delay_frames + play_mode_frames
    uint32_t samples_played;   // 已由檔案讀出嘅 sample frames
} nc_audio_track_status_t;

typedef struct {
    bool     active;           // session pending／playing
    uint8_t  state;            // nc_audio_session_state_t
    uint8_t  end_reason;       // nc_audio_end_reason_t
    uint8_t  err;              // start／session error（NC_AUDIO_OK = 冇）
    uint8_t  n;                // 今次要求 track 數
    uint8_t  limit;            // audio.limit（0..100）
    uint8_t  sink_kind;        // nc_audio_sink_kind_t
    uint16_t frame_ms;
    uint32_t samples_per_mode_frame; // floor(frame_ms*44100/1000)（20ms = 882）
    uint32_t total_mode_frames;
    uint64_t total_samples;    // B(total_mode_frames)
    uint64_t rendered_samples; // 已 render／write 嘅 stereo sample frames
    uint32_t mode_frame;       // 而家 render 到邊個 mode 格
    char     sink_name[16];
    nc_audio_track_status_t track[NC_AUDIO_MAX_TRACKS];
} nc_audio_status_t;

// ── 輸出 sink（backend）──────────────────────────────────────────
// audio_task 註冊 I2S／null sink；host test 註冊 mock sink。所有 callback 由
// 註冊者提供 ctx。lock/unlock/wake/notify_idle/wait_idle 係 optional，畀
// multi-task firmware 用；host 單執行緒可以全部 NULL。
//   · lock/unlock：保護 session 狀態（audio_task 用 FreeRTOS mutex）。
//   · wake：session 有 pending／stop 時叫（audio_task 用 task notification）。
//   · notify_idle：driver 由 PLAYING → IDLE 之後叫（audio_task give semaphore）。
//   · wait_idle：start 想換走播放中 session 時等 driver 收尾；NULL = 唔支援
//     restart-while-playing（會回 ESP_ERR_INVALID_STATE）。
// write() 要寫齊 frames 個 stereo frames；I2S 用 blocking write 做實時節拍。
typedef struct nc_audio_sink {
    void *ctx;
    const char *name;
    uint8_t kind;              // nc_audio_sink_kind_t
    esp_err_t (*open)(void *ctx, uint32_t rate, uint8_t channels);
    esp_err_t (*write)(void *ctx, const int16_t *pcm, size_t frames, uint32_t timeout_ms);
    void (*close)(void *ctx);
    void (*lock)(void *ctx);
    void (*unlock)(void *ctx);
    void (*wake)(void *ctx);
    void (*notify_idle)(void *ctx);
    bool (*wait_idle)(void *ctx, uint32_t timeout_ms);
} nc_audio_sink_t;

const char *nc_audio_err_name(nc_audio_err_t err);
esp_err_t   nc_audio_err_to_esp(nc_audio_err_t err);

// 時間軸工具（公開畀 test／mode loader 計數；全部用 64-bit 中間值）。
uint32_t nc_audio_samples_per_mode_frame(uint16_t frame_ms);
uint64_t nc_audio_boundary(uint16_t frame_ms, uint32_t mode_frame);

// ── backend 註冊（audio_task on loop 入口／host test）──────────────
esp_err_t nc_audio_backend_register(const nc_audio_sink_t *sink);
esp_err_t nc_audio_backend_unregister(void);
bool      nc_audio_backend_ready(void);

// ── mode 播放（player controller 入口）────────────────────────────
// 一次過交最多 4 條 audio tracks。ESP_OK = 已驗證＋開檔＋排入 pending；
// 之後由 backend pump 播。任何一軌失敗 → 回 error（見 status 每軌 err），
// 唔會開 session。若而家播放中：有 wait_idle 就停舊 session 再上新的，
// 冇就回 ESP_ERR_INVALID_STATE（舊 session 繼續）。
esp_err_t nc_audio_mode_start(const nc_px_audio_track_t *tracks, uint8_t n,
                              uint8_t limit, uint16_t frame_ms);

// 2027-01-02 prepare barrier：同 start 一樣做齊 open／parse／validate／seek＋
// engine pending，但唔 wake／唔開始播；要等 nc_audio_mode_go() 才出第一粒 sample。
esp_err_t nc_audio_mode_prepare(const nc_px_audio_track_t *tracks, uint8_t n,
                                uint8_t limit, uint16_t frame_ms);
// release 已 prepare 的 audio session（同一個 player_mode_loop／同一 task 叫）。
esp_err_t nc_audio_mode_go(void);

// 非阻塞停止。pending 未開始 → 即刻釋放；playing → 通知 driver 下個 chunk 收。
void nc_audio_mode_stop(void);

// Driver pump（audio_task loop／host mock loop）：render 下一個 chunk 並經
// sink->write 寫出。回 1 = 寫咗；0 = 冇 session 或今次收咗尾（睇 status.end_reason）；
// <0 = error（sink／IO）。buf 要至少 frames*2 個 int16（stereo interleaved）。
int nc_audio_mode_pump(int16_t *buf, size_t frames, uint32_t timeout_ms);

// 任何 task 都可以讀嘅診斷快照（sink lock 保護）。
void nc_audio_mode_status(nc_audio_status_t *out);

// 估算 audio 部分要幾多 mode 格（max delay+frames；frames=0 就用 WAV natural
// 長度 → delay+ceil(avail/X)）。f>0 唔開檔；f=0 會 parse WAV header。
// 唔合法／讀唔到嘅 track 略過；全部唔得回 0（唔係 validation；start 會再驗）。
uint32_t nc_audio_mode_steps(const nc_px_audio_track_t *tracks, uint8_t n,
                             uint16_t frame_ms);

#ifdef __cplusplus
}
#endif
