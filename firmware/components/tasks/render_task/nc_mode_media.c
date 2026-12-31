// nc_mode_media.c — mode JSON 靜態媒體 track 的播出協調。
//
// 只做「mode 時間軸觸發 + stop」：
//   · pixel.tracks：由 pixel_paint_task 直接讀 .bin 寫 ring；呢度唔重複做。
//   · video.tracks：達 delay_frames 才叫 player；start_frame／frames 由 player backend 處理。
//   · audio.tracks：一次過交 audio backend；backend 自己按 delay／length／volume 混音。
//
// backend 用弱連結：pixel-only build 唔會為 video／audio 拉新 dependency。
#include "sdkconfig.h"

#if CONFIG_NETCORE_CONTENT

#include "nc_mode_media.h"

#include <string.h>

#include "esp_err.h"
#include "esp_log.h"

static const char *TAG = "mode_media";

// 弱連結：冇 build player／audio 時 symbol 為 NULL。
extern esp_err_t nc_player_play_track(const char *file, uint32_t start_frame,
                                      uint32_t frames, uint16_t frame_ms)
    __attribute__((weak));
extern esp_err_t nc_player_stop(void) __attribute__((weak));
extern esp_err_t nc_audio_mode_start(const nc_px_audio_track_t *tracks, uint8_t n,
                                     uint8_t limit, uint16_t frame_ms)
    __attribute__((weak));
extern void nc_audio_mode_stop(void) __attribute__((weak));

static uint16_t s_frame_ms;
static bool     s_active;
static bool     s_video_started;
static bool     s_audio_started;
// mode table 可能在 paint reload 時被 free／realloc：唔可以留住 mode pointer。
// start 時 copy 自己需要的 track 欄位（同 audio backend 一樣要 copy，唔可以借 pointer）。
static bool     s_has_video;
static nc_px_media_track_t s_video;
static uint8_t  s_n_audio;
static uint8_t  s_audio_limit;
static nc_px_audio_track_t s_audio[NC_PX_AUDIO_TRACK_MAX];

static const nc_px_media_track_t *video_track(void)
{
    return s_has_video ? &s_video : NULL;
}

static void stop_video(void)
{
    if (s_video_started && nc_player_stop != NULL) {
        (void)nc_player_stop();
    }
    s_video_started = false;
}

static void stop_audio(void)
{
    if (s_audio_started && nc_audio_mode_stop != NULL) {
        nc_audio_mode_stop();
    }
    s_audio_started = false;
}

static void start_video_now(const nc_px_media_track_t *t)
{
    if (t == NULL || s_video_started) {
        return;
    }
    if (nc_player_play_track == NULL) {
        ESP_LOGW(TAG, "video track %.80s：呢個 image 冇 player backend → 跳過", t->file);
        s_video_started = true;     // 只 warn 一次
        return;
    }
    const esp_err_t e = nc_player_play_track(t->file, t->start_frame, t->frames,
                                             s_frame_ms);
    s_video_started = true;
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
    if (nc_audio_mode_start == NULL) {
        ESP_LOGW(TAG, "audio tracks（%u）：呢個 image 冇 audio backend → 跳過",
                 (unsigned)s_n_audio);
        s_audio_started = true;
        return;
    }
    // backend 一定要喺 start 內 copy tracks（我哋個 static array 之後會再變）。
    const esp_err_t e = nc_audio_mode_start(s_audio, s_n_audio, s_audio_limit,
                                            s_frame_ms);
    s_audio_started = true;
    if (e != ESP_OK) {
        ESP_LOGW(TAG, "audio tracks（%u）→ %s", (unsigned)s_n_audio,
                 esp_err_to_name(e));
    } else {
        ESP_LOGI(TAG, "audio tracks 開始：%u 條、limit=%u",
                 (unsigned)s_n_audio, (unsigned)s_audio_limit);
    }
}

void nc_mode_media_start(const nc_px_mode_t *mode, uint16_t frame_ms)
{
    nc_mode_media_stop();
    if (mode == NULL) {
        return;
    }
    s_frame_ms = (frame_ms != 0) ? frame_ms : 20u;
    s_video_started = false;
    s_audio_started = false;
    s_has_video = (mode->nvideo_tracks > 0);
    if (s_has_video) {
        s_video = mode->video_tracks[0];
    } else {
        memset(&s_video, 0, sizeof(s_video));
    }
    s_n_audio = (mode->naudio_tracks > NC_PX_AUDIO_TRACK_MAX)
                    ? NC_PX_AUDIO_TRACK_MAX : mode->naudio_tracks;
    s_audio_limit = mode->audio_limit;
    if (s_n_audio > 0) {
        memcpy(s_audio, mode->audio_tracks, (size_t)s_n_audio * sizeof(s_audio[0]));
    } else {
        memset(s_audio, 0, sizeof(s_audio));
    }
    s_active = s_has_video || (s_n_audio > 0);
    if (!s_active) {
        return;
    }
    // audio backend 自己處理每條 track 的 delay_frames；一次過交。
    start_audio_now();
    // video 只有一條；delay=0 即時，否則等 tick 到 step。
    if (s_has_video && s_video.delay_frames == 0) {
        start_video_now(&s_video);
    }
}

void nc_mode_media_tick(uint32_t step)
{
    if (!s_active) {
        return;
    }
    const nc_px_media_track_t *vt = video_track();
    if (vt != NULL && !s_video_started && step >= vt->delay_frames) {
        start_video_now(vt);
    }
    // 防禦：如果 audio backend 未支援 delay（舊 API），呢度唔重複 start。
}

void nc_mode_media_stop(void)
{
    stop_video();
    stop_audio();
    s_has_video = false;
    s_n_audio = 0;
    memset(&s_video, 0, sizeof(s_video));
    memset(s_audio, 0, sizeof(s_audio));
    s_active = false;
}

#endif  // CONFIG_NETCORE_CONTENT
