// modeMedia_test — player_task mode media controller（state-driven）host test。
//
// 2027-01-02 用家定案：video／audio track 的播放控制權喺 player_task；render_task
// 只發佈 nc_mode_media_state。呢個 test 直接 compile nc_player_mode.c＋
// nc_mode_media_state.c，用 strong stubs 代替 nc_player／nc_audio backend，確保
// 「delay_frames 到先播 video」「換場先 stop 舊 session」「pause／stop／mode 尾收
// session」「audio 一次過交」等契約冇走樣。
#include "nc_player_mode.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "nc_audio.h"
#include "nc_mode_media_state.h"
#include "nc_mode_state.h"

static int g_fail;

static void check(bool c, const char *name)
{
    printf("  %s %s\n", c ? "PASS" : "FAIL", name);
    if (!c) {
        g_fail++;
    }
}

// ── player／audio backend stubs（同真 API 同 signature）──────────────
static int g_video_plays;
static int g_video_stops;
static int g_audio_starts;
static int g_audio_stops;
static char g_last_file[128];
static uint32_t g_start_frame;
static uint32_t g_frames;
static uint16_t g_frame_ms;
static uint8_t g_n_audio;
static uint8_t g_audio_limit;
static char g_audio_file[128];
static uint8_t g_audio_volume;
static uint32_t g_audio_start_frame;
static uint32_t g_audio_frames;

esp_err_t nc_player_play_track(const char *file, uint32_t start_frame,
                               uint32_t frames, uint16_t frame_ms)
{
    g_video_plays++;
    snprintf(g_last_file, sizeof(g_last_file), "%s", file ? file : "");
    g_start_frame = start_frame;
    g_frames = frames;
    g_frame_ms = frame_ms;
    return ESP_OK;
}

esp_err_t nc_player_stop(void)
{
    g_video_stops++;
    return ESP_OK;
}

esp_err_t nc_audio_mode_start(const nc_px_audio_track_t *tracks, uint8_t n,
                              uint8_t limit, uint16_t frame_ms)
{
    (void)frame_ms;
    g_audio_starts++;
    g_n_audio = n;
    g_audio_limit = limit;
    if (tracks != NULL && n > 0) {
        snprintf(g_audio_file, sizeof(g_audio_file), "%s", tracks[0].base.file);
        g_audio_volume = tracks[0].volume;
        g_audio_start_frame = tracks[0].base.start_frame;
        g_audio_frames = tracks[0].base.frames;
    }
    return ESP_OK;
}

void nc_audio_mode_stop(void)
{
    g_audio_stops++;
}

static void reset_counters(void)
{
    g_video_plays = 0;
    g_video_stops = 0;
    g_audio_starts = 0;
    g_audio_stops = 0;
    g_last_file[0] = '\0';
    g_start_frame = 0;
    g_frames = 0;
    g_frame_ms = 0;
    g_n_audio = 0;
    g_audio_limit = 0;
    g_audio_file[0] = '\0';
    g_audio_volume = 0;
    g_audio_start_frame = 0;
    g_audio_frames = 0;
}

static nc_mode_media_state_t make_state(bool video, bool audio, uint32_t token,
                                        uint32_t step, uint32_t total)
{
    nc_mode_media_state_t ms;
    memset(&ms, 0, sizeof ms);
    ms.token = token;
    ms.mode = 0x0103;
    ms.frame_ms = 20;
    ms.step = step;
    ms.steps_total = total;
    ms.play_state = NC_MODE_PLAY_PLAYING;
    ms.valid = (video || audio) ? 1u : 0u;
    ms.audio_limit = 80;
    if (video) {
        ms.n_video = 1;
        ms.video_tracks[0].delay_frames = 2;
        ms.video_tracks[0].start_frame = 1;
        ms.video_tracks[0].frames = 30;
        snprintf(ms.video_tracks[0].file, sizeof(ms.video_tracks[0].file), "%s",
                 "/sd/media/demo.avi");
    }
    if (audio) {
        ms.n_audio = 1;
        ms.audio_tracks[0].base.delay_frames = 2;
        ms.audio_tracks[0].base.start_frame = 4410;
        ms.audio_tracks[0].base.frames = 30;
        ms.audio_tracks[0].volume = 80;
        snprintf(ms.audio_tracks[0].base.file, sizeof(ms.audio_tracks[0].base.file),
                 "%s", "/sd/audio/tone.wav");
    }
    return ms;
}

static void publish(const nc_mode_media_state_t *ms)
{
    nc_mode_media_state_publish(ms);
}

int main(void)
{
    printf("modeMedia_test — state-driven player mode controller\n");
    nc_player_mode_reset();
    reset_counters();

    // 未有 state / valid=0：唔應該叫任何 backend。
    nc_player_mode_tick();
    check(g_video_plays == 0 && g_audio_starts == 0,
          "冇 media state → 唔叫 video／audio");

    // 1) 正常 playing：audio 即交；video 等 delay_frames=2；同一 session 唔重播。
    nc_mode_media_state_t ms = make_state(true, true, 1, 0, 100);
    publish(&ms);
    nc_player_mode_tick();
    check(g_audio_starts == 1, "audio 喺 mode start 一次過交 backend");
    check(g_n_audio == 1 && g_audio_limit == 80 &&
          strcmp(g_audio_file, "/sd/audio/tone.wav") == 0 &&
          g_audio_volume == 80 && g_audio_start_frame == 4410 &&
          g_audio_frames == 30,
          "audio track／delay／start／frames／volume／limit 傳遞正確");
    check(g_video_plays == 0, "video delay_frames=2：未到 step 唔播");
    ms.step = 1;
    publish(&ms);
    nc_player_mode_tick();
    check(g_video_plays == 0, "step 1 仍未播 video");
    ms.step = 2;
    publish(&ms);
    nc_player_mode_tick();
    check(g_video_plays == 1, "step 2 播 video");
    check(strcmp(g_last_file, "/sd/media/demo.avi") == 0 &&
          g_start_frame == 1 && g_frames == 30 && g_frame_ms == 20,
          "video file／start_frame／frames／frame_ms 傳遞正確");
    ms.step = 5;
    publish(&ms);
    nc_player_mode_tick();
    check(g_video_plays == 1, "同一 playback 唔重複播 video");

    // 2) 換場（token 變）：先 stop 舊 session，再播新 video（delay=0 即播）。
    reset_counters();
    ms = make_state(true, true, 2, 0, 100);
    ms.video_tracks[0].delay_frames = 0;
    publish(&ms);
    nc_player_mode_tick();
    check(g_video_stops == 1 && g_audio_stops == 1,
          "換場：先 stop 舊 video＋audio");
    check(g_video_plays == 1 && g_audio_starts == 1,
          "換場：再 start 新 video＋audio");

    // 3) pause／stop：play_state 改變 → 收 video＋audio，之後 tick 唔再起。
    reset_counters();
    ms = make_state(true, true, 2, 5, 100);
    ms.play_state = NC_MODE_PLAY_PAUSED;
    publish(&ms);
    nc_player_mode_tick();
    check(g_video_stops == 1 && g_audio_stops == 1,
          "PAUSED：收 video＋audio");
    nc_player_mode_tick();
    check(g_video_plays == 0 && g_audio_starts == 0,
          "PAUSED 後 tick 唔會再起");

    // 4) mode 到 steps_total：收 session（先開返一個 playing session）。
    reset_counters();
    ms = make_state(true, true, 10, 10, 100);
    publish(&ms);
    nc_player_mode_tick();
    check(g_video_plays == 1 && g_audio_starts == 1 && g_video_stops == 0,
          "mode 尾前：video＋audio 運作中");
    ms.step = 100;
    publish(&ms);
    nc_player_mode_tick();
    check(g_video_stops == 1 && g_audio_stops == 1,
          "step >= steps_total：收 video＋audio");

    // 5) applying／fallback（valid=0）：收 session；新 token 再開始。
    reset_counters();
    ms = make_state(true, true, 3, 0, 100);
    ms.video_tracks[0].delay_frames = 0;
    publish(&ms);
    nc_player_mode_tick();
    check(g_video_plays == 1 && g_audio_starts == 1, "新 token 開始");
    ms = make_state(false, false, 3, 0, 100);
    publish(&ms);
    nc_player_mode_tick();
    check(g_video_stops == 1 && g_audio_stops == 1,
          "valid=0／applying：收舊 session");

    // 6) delay==0 video-only；audio-only 唔會叫 video。
    reset_counters();
    ms = make_state(true, false, 4, 0, 100);
    ms.video_tracks[0].delay_frames = 0;
    publish(&ms);
    nc_player_mode_tick();
    check(g_video_plays == 1 && g_audio_starts == 0,
          "delay=0 video-only 即播；冇 audio 唔叫 audio");
    reset_counters();
    ms = make_state(false, true, 5, 0, 100);
    publish(&ms);
    nc_player_mode_tick();
    check(g_video_plays == 0 && g_audio_starts == 1,
          "audio-only：唔叫 video");

    // 7) reset（player_task on_stop）：收 video＋audio；之後 invalid state 唔會再起。
    reset_counters();
    ms = make_state(true, true, 12, 0, 100);
    ms.video_tracks[0].delay_frames = 0;
    publish(&ms);
    nc_player_mode_tick();
    check(g_video_plays == 1 && g_audio_starts == 1,
          "reset 前有 active video＋audio");
    reset_counters();
    nc_player_mode_reset();
    check(g_video_stops == 1 && g_audio_stops == 1,
          "reset：收 video＋audio");
    ms.valid = 0;
    publish(&ms);
    nc_player_mode_tick();
    check(g_video_plays == 0 && g_audio_starts == 0,
          "reset 後 invalid state 唔會再起");

    // 8) media state seqlock：publish → get 內容一致。
    ms = make_state(true, true, 9, 7, 50);
    publish(&ms);
    nc_mode_media_state_t got;
    check(nc_mode_media_state_get(&got) && got.token == 9 && got.step == 7 &&
          got.steps_total == 50 && got.n_video == 1 && got.n_audio == 1 &&
          strcmp(got.video_tracks[0].file, "/sd/media/demo.avi") == 0 &&
          strcmp(got.audio_tracks[0].base.file, "/sd/audio/tone.wav") == 0,
          "media state snapshot 完整");

    printf("\n%s（%d 個失敗）\n", g_fail ? "FAILED" : "ALL PASS", g_fail);
    return g_fail ? 1 : 0;
}
