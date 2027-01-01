// nc_player_mode.c — player_task 側的 mode media（video／audio）playback controller。
//
// 分層（2027-01-02 用家定案）：
//   · mode manager（render_task/nc_px_content）只發佈 nc_mode_media_state：邊個
//     token／mode、而家 step、係咪 playing、video／audio tracks 係乜。
//   · 呢個 controller 喺 player_task 自己的 loop（10 ms）訂閱 snapshot，擁有
//     start／stop／delay／換場／收 session 嘅控制權。
//   · pixel_paint_task 的 pixel.tracks raw LED 流唔經 player：pixel-only build
//     冇 player_task 都要播到；佢只係 LED 輸出層，唔係 TFT player 控制。
//
// 舊版本（render_task/nc_mode_media.c）由 content tick 直接 call player／audio；
// 已搬走，render／pixel 唔再摸 player/audio API。
#include "nc_player_mode.h"

#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "esp_log.h"

#include "nc_audio.h"
#include "nc_mode_media_state.h"
#include "nc_mode_state.h"
#include "nc_player.h"

static const char *TAG = "player_mode";

static bool     s_session;
static uint32_t s_token;
static uint16_t s_mode;
static uint16_t s_frame_ms;
static bool     s_video_started;
static bool     s_audio_started;
static uint8_t  s_n_video;
static nc_mode_media_track_t s_video;
static uint8_t  s_n_audio;
static nc_mode_media_audio_track_t s_audio[NC_MODE_MEDIA_AUDIO_MAX];
static uint8_t  s_audio_limit;

// 轉換用 buffer：nc_audio_mode_start() 返回前會 copy，所以 static 安全亦省 stack。
static nc_px_audio_track_t s_audio_conv[NC_PX_AUDIO_TRACK_MAX];

static void stop_video(void)
{
    if (s_video_started) {
        (void)nc_player_stop();
        s_video_started = false;
    }
}

static void stop_audio(void)
{
    if (s_audio_started) {
        nc_audio_mode_stop();
        s_audio_started = false;
    }
}

static void clear_mirror(void)
{
    s_session = false;
    s_token = 0;
    s_mode = 0;
    s_frame_ms = 0;
    s_n_video = 0;
    s_n_audio = 0;
    s_audio_limit = 0;
    memset(&s_video, 0, sizeof(s_video));
    memset(s_audio, 0, sizeof(s_audio));
}

static void stop_session(void)
{
    stop_video();
    stop_audio();
    clear_mirror();
}

static void start_video_now(const nc_mode_media_track_t *t)
{
    if (t == NULL || s_video_started) {
        return;
    }
    s_video_started = true;   // 失敗都唔好每 10 ms 重試（同舊 content 行為一致）
    const esp_err_t e = nc_player_play_track(t->file, t->start_frame, t->frames,
                                             s_frame_ms);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "video track %.80s（start=%u frames=%u）→ %s",
                 t->file, (unsigned)t->start_frame, (unsigned)t->frames,
                 esp_err_to_name(e));
    } else {
        ESP_LOGI(TAG, "video track 開始：%.80s（start=%u frames=%u）",
                 t->file, (unsigned)t->start_frame, (unsigned)t->frames);
    }
}

static void start_audio_now(void)
{
    if (s_n_audio == 0 || s_audio_started) {
        return;
    }
    s_audio_started = true;
    uint8_t n = s_n_audio;
    if (n > NC_PX_AUDIO_TRACK_MAX) {
        n = NC_PX_AUDIO_TRACK_MAX;
    }
    for (uint8_t i = 0; i < n; i++) {
        memset(&s_audio_conv[i], 0, sizeof(s_audio_conv[i]));
        // 同大細固定 array：直接 copy 再補 NUL，避免 -Wformat-truncation 誤報。
        memcpy(s_audio_conv[i].base.file, s_audio[i].base.file,
               sizeof(s_audio_conv[i].base.file));
        s_audio_conv[i].base.file[sizeof(s_audio_conv[i].base.file) - 1] = '\0';
        s_audio_conv[i].base.start_frame = s_audio[i].base.start_frame;
        s_audio_conv[i].base.delay_frames = s_audio[i].base.delay_frames;
        s_audio_conv[i].base.frames = s_audio[i].base.frames;
        s_audio_conv[i].volume = s_audio[i].volume;
    }
    const esp_err_t e = nc_audio_mode_start(s_audio_conv, n, s_audio_limit, s_frame_ms);
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "audio tracks（%u）→ %s", (unsigned)n, esp_err_to_name(e));
    } else {
        ESP_LOGI(TAG, "audio tracks 開始：%u 條、limit=%u",
                 (unsigned)n, (unsigned)s_audio_limit);
    }
}

static void start_session(const nc_mode_media_state_t *ms)
{
    stop_session();
    s_session = true;
    s_token = ms->token;
    s_mode = ms->mode;
    s_frame_ms = (ms->frame_ms != 0) ? ms->frame_ms : 20u;
    s_n_video = (ms->n_video > 0) ? 1u : 0u;
    if (s_n_video > 0) {
        s_video = ms->video_tracks[0];
        s_video.file[sizeof(s_video.file) - 1] = '\0';
    }
    s_n_audio = ms->n_audio;
    if (s_n_audio > NC_MODE_MEDIA_AUDIO_MAX) {
        s_n_audio = NC_MODE_MEDIA_AUDIO_MAX;
    }
    for (uint8_t i = 0; i < s_n_audio; i++) {
        s_audio[i] = ms->audio_tracks[i];
        s_audio[i].base.file[sizeof(s_audio[i].base.file) - 1] = '\0';
    }
    s_audio_limit = ms->audio_limit;
    // audio backend 自己處理每條 track 的 delay_frames；一次過交。
    start_audio_now();
    // video 只有一條；delay=0 即時，否則等 tick 到 step。
    if (s_n_video > 0 && s_video.delay_frames == 0) {
        start_video_now(&s_video);
    }
}

void nc_player_mode_tick(void)
{
    nc_mode_media_state_t ms;
    if (!nc_mode_media_state_get(&ms)) {
        return;
    }
    const bool valid = (ms.valid != 0) && ms.mode != 0 &&
                       ms.play_state == NC_MODE_PLAY_PLAYING &&
                       !(ms.steps_total > 0 && ms.step >= ms.steps_total);
    if (!valid) {
        if (s_session) {
            stop_session();
        }
        return;
    }
    if (!s_session || s_token != ms.token || s_mode != ms.mode) {
        start_session(&ms);
    }
    // 新 session 若 apply 已行到 delay_frames 之後，同一 tick 即刻起 video
    //（同舊 content tick「start 完即刻 tick」行為一致）；delay==0 喺
    // start_session() 已起，唔會重複。
    if (s_n_video > 0 && !s_video_started && ms.step >= s_video.delay_frames) {
        start_video_now(&s_video);
    }
}

void nc_player_mode_reset(void)
{
    stop_session();
}
