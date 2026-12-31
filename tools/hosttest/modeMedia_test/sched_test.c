// mode_media scheduler host test — 只驗 mode 時間軸觸發／停，唔需要 hardware。
//
// 用 strong stubs 代替 player／audio backend；直接 compile nc_mode_media.c，
// 確保「delay_frames 到先播 video」「restart／stop 收舊 session」「audio 一次過交」
// 等 orchestration 契約冇走樣。
#include "nc_mode_media.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_err.h"

static int g_fail;

static void check(bool c, const char *name)
{
    printf("  %s %s\n", c ? "PASS" : "FAIL", name);
    if (!c) {
        g_fail++;
    }
}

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
}

static nc_px_mode_t make_mode(bool video, bool audio)
{
    nc_px_mode_t m;
    memset(&m, 0, sizeof(m));
    m.audio_limit = 80;
    if (video) {
        m.nvideo_tracks = 1;
        m.video_tracks[0].delay_frames = 2;
        m.video_tracks[0].start_frame = 1;
        m.video_tracks[0].frames = 30;
        snprintf(m.video_tracks[0].file, sizeof(m.video_tracks[0].file), "%s",
                 "/sd/media/demo.avi");
    }
    if (audio) {
        m.naudio_tracks = 1;
        m.audio_tracks[0].base.delay_frames = 2;
        m.audio_tracks[0].base.start_frame = 4410;
        m.audio_tracks[0].base.frames = 30;
        m.audio_tracks[0].volume = 80;
        snprintf(m.audio_tracks[0].base.file, sizeof(m.audio_tracks[0].base.file),
                 "%s", "/sd/audio/tone.wav");
    }
    return m;
}

int main(void)
{
    printf("modeMedia_test — mode track 觸發協調\n");
    reset_counters();

    nc_px_mode_t m = make_mode(true, true);
    nc_mode_media_start(&m, 20);
    check(g_audio_starts == 1, "audio 在 mode start 一次過交 backend");
    check(g_n_audio == 1 && g_audio_limit == 80 &&
          strcmp(g_audio_file, "/sd/audio/tone.wav") == 0,
          "audio track／limit 傳遞正確");
    check(g_video_plays == 0, "video delay_frames=2：未到 step 唔播");
    nc_mode_media_tick(1);
    check(g_video_plays == 0, "tick(1) 仍未播 video");
    nc_mode_media_tick(2);
    check(g_video_plays == 1, "tick(2) 播 video");
    check(strcmp(g_last_file, "/sd/media/demo.avi") == 0 &&
          g_start_frame == 1 && g_frames == 30 && g_frame_ms == 20,
          "video file／start_frame／frames／frame_ms 傳遞正確");
    nc_mode_media_tick(5);
    check(g_video_plays == 1, "同一 playback 唔重複播 video");

    nc_mode_media_stop();
    check(g_video_stops == 1 && g_audio_stops == 1, "stop 收 video＋audio");
    nc_mode_media_tick(99);
    check(g_video_plays == 1, "stop 後 tick 唔會再起");

    // delay==0：mode start 即播；restart 唔會漏 stop 舊 session。
    reset_counters();
    m = make_mode(true, false);
    m.video_tracks[0].delay_frames = 0;
    nc_mode_media_start(&m, 20);
    check(g_video_plays == 1 && g_audio_starts == 0,
          "delay=0 即時播 video；冇 audio 唔叫 audio");
    nc_mode_media_start(&m, 20);
    check(g_video_plays == 2 && g_video_stops == 1,
          "restart：先 stop 舊 session 再播新 video");
    nc_mode_media_stop();

    // 純 pixel／冇 media backend：唔應該叫 video/audio。
    reset_counters();
    nc_px_mode_t plain;
    memset(&plain, 0, sizeof plain);
    plain.audio_limit = 80;
    nc_mode_media_start(&plain, 20);
    nc_mode_media_tick(100);
    check(g_video_plays == 0 && g_audio_starts == 0,
          "冇 media tracks → 唔叫任何 backend");
    nc_mode_media_stop();

    printf("\n%s（%d 個失敗）\n", g_fail ? "FAILED" : "ALL PASS", g_fail);
    return g_fail ? 1 : 0;
}
