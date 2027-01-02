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
// 2027-01-02 prepare barrier：content 用既有 PAUSED state ＋ prep gate（prep_id
// !=0、valid=0、tracks；唔新增 playback state），
// 呢度令 video 做到「首幀 decoded 並 park」、audio「開檔／驗證／armed」，全部
// ack 齊後 content 才 release（valid=1、PLAYING）；收到 release 才 release video／go audio。
// 「改完 state」唔算 prepared；冇 backend／冇 player build 的 owner 唔會死等。
#include "nc_player_mode.h"

#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "esp_log.h"

#include "nc_audio.h"
#include "nc_mode_media_prep.h"
#include "nc_mode_media_state.h"
#include "nc_mode_state.h"
#include "nc_player.h"

static const char *TAG = "player_mode";

#define PM_ST_IDLE      0u
#define PM_ST_PREPARING 1u
#define PM_ST_READY     2u
#define PM_ST_PLAYING   3u

static uint8_t  s_state;
static uint32_t s_prep_id;
static uint32_t s_token;
static uint16_t s_mode;
static uint16_t s_frame_ms;
static uint8_t  s_n_video;
static uint8_t  s_n_audio;
static uint8_t  s_audio_limit;
static bool     s_video_need;
static bool     s_audio_need;
static bool     s_video_req;
static bool     s_video_ack;
static bool     s_audio_ack;
static bool     s_audio_armed;
static bool     s_audio_go;
static bool     s_video_released;
static nc_mode_media_track_t s_video;
static nc_mode_media_audio_track_t s_audio[NC_MODE_MEDIA_AUDIO_MAX];
// 轉換用 buffer：nc_audio_mode_*() 返回前會 copy，所以 static 安全亦省 stack。
static nc_px_audio_track_t s_audio_conv[NC_PX_AUDIO_TRACK_MAX];

static void clear_mirror(void)
{
    s_state = PM_ST_IDLE;
    s_prep_id = 0;
    s_token = 0;
    s_mode = 0;
    s_frame_ms = 0;
    s_n_video = 0;
    s_n_audio = 0;
    s_audio_limit = 0;
    s_video_need = false;
    s_audio_need = false;
    s_video_req = false;
    s_video_ack = false;
    s_audio_ack = false;
    s_audio_armed = false;
    s_audio_go = false;
    s_video_released = false;
    memset(&s_video, 0, sizeof(s_video));
    memset(s_audio, 0, sizeof(s_audio));
}

static void copy_tracks(const nc_mode_media_state_t *ms)
{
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
    s_video_need = (s_n_video > 0);
    s_audio_need = (s_n_audio > 0);
}

static void prep_ack(uint8_t owner, bool ok)
{
    if (s_prep_id != 0u) {
        nc_mode_media_prep_ack(owner, s_prep_id, ok);
    }
}

static void stop_video_job(void)
{
    if (s_video_released) {
        (void)nc_player_stop();
    } else if (s_video_req && s_prep_id != 0u) {
        (void)nc_player_cancel_prepared(s_prep_id);
    }
    s_video_req = false;
    s_video_released = false;
}

static void stop_audio_job(void)
{
    if (s_audio_armed || s_audio_go) {
        nc_audio_mode_stop();
    }
    s_audio_armed = false;
    s_audio_go = false;
}

static void abort_session(void)
{
    stop_video_job();
    stop_audio_job();
    clear_mirror();
}

static void start_prepare(const nc_mode_media_state_t *ms)
{
    abort_session();
    s_prep_id = ms->prep_id;
    s_token = ms->token;
    s_mode = ms->mode;
    s_frame_ms = (ms->frame_ms != 0) ? ms->frame_ms : 20u;
    copy_tracks(ms);
    s_state = PM_ST_PREPARING;
    ESP_LOGI(TAG, "prepare 開始：prep_id=%u mode=0x%04x video=%u audio=%u",
             (unsigned)s_prep_id, (unsigned)s_mode, (unsigned)s_n_video,
             (unsigned)s_n_audio);
}

static void prepare_video_tick(void)
{
    if (!s_video_need) {
        if (!s_video_ack) {
            s_video_ack = true;
            prep_ack(NC_MODE_PREP_VIDEO, true);
        }
        return;
    }
    if (!s_video_req) {
        const esp_err_t e = nc_player_prepare_track(
            s_video.file, s_video.start_frame, s_video.frames, s_frame_ms,
            s_prep_id);
        if (e == ESP_OK) {
            s_video_req = true;
            ESP_LOGI(TAG, "video prepare 已排：%.80s（start=%u frames=%u）",
                     s_video.file, (unsigned)s_video.start_frame,
                     (unsigned)s_video.frames);
        } else if (e != ESP_ERR_INVALID_STATE) {
            ESP_LOGW(TAG, "video prepare 排隊失敗：%.80s → %s", s_video.file,
                     esp_err_to_name(e));
            s_video_ack = true;
            prep_ack(NC_MODE_PREP_VIDEO, false);
        }
        return;
    }
    if (s_video_ack) {
        return;
    }
    int perr = 0;
    const int st = nc_player_prepare_state(s_prep_id, &perr);
    if (st == NC_PLAYER_PREP_READY) {
        ESP_LOGI(TAG, "video prepared：%.80s（首幀 decoded、park 等 release）",
                 s_video.file);
        s_video_ack = true;
        prep_ack(NC_MODE_PREP_VIDEO, true);
    } else if (st == NC_PLAYER_PREP_FAILED) {
        ESP_LOGW(TAG, "video prepare 失敗：%.80s → %s", s_video.file,
                 esp_err_to_name((esp_err_t)perr));
        s_video_ack = true;
        prep_ack(NC_MODE_PREP_VIDEO, false);
    }
}

static void prepare_audio_tick(void)
{
    if (!s_audio_need) {
        if (!s_audio_ack) {
            s_audio_ack = true;
            prep_ack(NC_MODE_PREP_AUDIO, true);
        }
        return;
    }
    if (s_audio_ack) {
        return;
    }
    if (!nc_audio_backend_ready()) {
        // 有 audio track 但冇 audio backend（audio_task 未開／未 build）：
        // 同舊行為一致跳過 audio，唔好因此卡住 video／pixel。
        ESP_LOGW(TAG, "audio backend 未 ready → 略過 audio tracks（%u 條）",
                 (unsigned)s_n_audio);
        s_audio_ack = true;
        prep_ack(NC_MODE_PREP_AUDIO, true);
        return;
    }
    uint8_t n = s_n_audio;
    if (n > NC_PX_AUDIO_TRACK_MAX) {
        n = NC_PX_AUDIO_TRACK_MAX;
    }
    for (uint8_t i = 0; i < n; i++) {
        memset(&s_audio_conv[i], 0, sizeof(s_audio_conv[i]));
        memcpy(s_audio_conv[i].base.file, s_audio[i].base.file,
               sizeof(s_audio_conv[i].base.file));
        s_audio_conv[i].base.file[sizeof(s_audio_conv[i].base.file) - 1] = '\0';
        s_audio_conv[i].base.start_frame = s_audio[i].base.start_frame;
        s_audio_conv[i].base.delay_frames = s_audio[i].base.delay_frames;
        s_audio_conv[i].base.frames = s_audio[i].base.frames;
        s_audio_conv[i].volume = s_audio[i].volume;
    }
    const esp_err_t e =
        nc_audio_mode_prepare(s_audio_conv, n, s_audio_limit, s_frame_ms);
    s_audio_ack = true;
    if (e == ESP_OK) {
        s_audio_armed = true;
        prep_ack(NC_MODE_PREP_AUDIO, true);
        ESP_LOGI(TAG, "audio prepared：%u 條（開檔／驗證／armed、等 go）",
                 (unsigned)n);
    } else {
        ESP_LOGW(TAG, "audio prepare 失敗：%u 條 → %s", (unsigned)n,
                 esp_err_to_name(e));
        prep_ack(NC_MODE_PREP_AUDIO, false);
    }
}

// 舊 caller／legacy state（冇 PREPARE）：維持舊即時起播行為（UI player 除外）。
static void start_legacy_run(const nc_mode_media_state_t *ms)
{
    abort_session();
    s_prep_id = ms->prep_id;
    s_token = ms->token;
    s_mode = ms->mode;
    s_frame_ms = (ms->frame_ms != 0) ? ms->frame_ms : 20u;
    copy_tracks(ms);
    s_state = PM_ST_PLAYING;
    s_video_ack = true;
    s_audio_ack = true;
    ESP_LOGW(TAG, "RUN 冇 prepare（legacy）→ 即時起播 mode=0x%04x",
             (unsigned)s_mode);
    if (s_audio_need) {
        uint8_t n = s_n_audio;
        if (n > NC_PX_AUDIO_TRACK_MAX) {
            n = NC_PX_AUDIO_TRACK_MAX;
        }
        for (uint8_t i = 0; i < n; i++) {
            memset(&s_audio_conv[i], 0, sizeof(s_audio_conv[i]));
            memcpy(s_audio_conv[i].base.file, s_audio[i].base.file,
                   sizeof(s_audio_conv[i].base.file));
            s_audio_conv[i].base.file[sizeof(s_audio_conv[i].base.file) - 1] = '\0';
            s_audio_conv[i].base.start_frame = s_audio[i].base.start_frame;
            s_audio_conv[i].base.delay_frames = s_audio[i].base.delay_frames;
            s_audio_conv[i].base.frames = s_audio[i].base.frames;
            s_audio_conv[i].volume = s_audio[i].volume;
        }
        const esp_err_t e = nc_audio_mode_start(s_audio_conv, n, s_audio_limit,
                                                s_frame_ms);
        if (e == ESP_OK) {
            s_audio_go = true;
        } else {
            ESP_LOGW(TAG, "legacy audio start（%u 條）→ %s", (unsigned)n,
                     esp_err_to_name(e));
        }
    }
    if (s_video_need && s_video.delay_frames == 0) {
        const esp_err_t e = nc_player_play_track(s_video.file, s_video.start_frame,
                                                 s_video.frames, s_frame_ms);
        if (e == ESP_OK) {
            s_video_released = true;
        } else {
            ESP_LOGW(TAG, "legacy video start：%.80s → %s", s_video.file,
                     esp_err_to_name(e));
        }
    }
}

// RUN phase：audio 一次過 go；video 等 delay_frames（delay=0 即 release）。
static void run_tick(const nc_mode_media_state_t *ms, bool legacy)
{
    if (legacy) {
        if (s_video_need && !s_video_released && !s_video_req &&
            ms->step >= s_video.delay_frames) {
            const esp_err_t e = nc_player_play_track(
                s_video.file, s_video.start_frame, s_video.frames, s_frame_ms);
            if (e == ESP_OK) {
                s_video_released = true;
            } else {
                ESP_LOGW(TAG, "legacy video start：%.80s → %s", s_video.file,
                         esp_err_to_name(e));
            }
        }
        return;
    }
    if (s_audio_need && s_audio_armed && !s_audio_go) {
        const esp_err_t e = nc_audio_mode_go();
        if (e == ESP_OK) {
            s_audio_go = true;
            ESP_LOGI(TAG, "audio go（mode=0x%04x）", (unsigned)s_mode);
        } else {
            ESP_LOGW(TAG, "audio go → %s", esp_err_to_name(e));
        }
    }
    if (s_video_need && !s_video_released &&
        (s_video.delay_frames == 0 || ms->step >= s_video.delay_frames)) {
        const esp_err_t e = nc_player_release_prepared(s_prep_id);
        if (e == ESP_OK) {
            s_video_released = true;
            ESP_LOGI(TAG, "video release（prep_id=%u、step=%u delay=%u）",
                     (unsigned)s_prep_id, (unsigned)ms->step,
                     (unsigned)s_video.delay_frames);
        } else {
            ESP_LOGW(TAG, "video release（prep_id=%u）→ %s", (unsigned)s_prep_id,
                     esp_err_to_name(e));
        }
    }
}

void nc_player_mode_tick(void)
{
    nc_mode_media_state_t ms;
    if (!nc_mode_media_state_get(&ms)) {
        return;
    }
    const bool has_tracks = (ms.n_video > 0 || ms.n_audio > 0);
    // prep gate（唔新增 playback state）：content 用既有 PAUSED＋prep_id／valid=0
    // 表示「tracks 要預備、時間軸未起步」；valid=1 才係已 release。
    const bool prep_gate = (ms.prep_id != 0 && ms.valid == 0 && ms.mode != 0 &&
                            has_tracks);
    if (prep_gate) {
        if (s_state == PM_ST_IDLE || s_prep_id != ms.prep_id ||
            s_token != ms.token || s_mode != ms.mode) {
            start_prepare(&ms);
        }
        prepare_video_tick();
        prepare_audio_tick();
        if (s_video_ack && s_audio_ack) {
            s_state = PM_ST_READY;
        }
        return;
    }

    const bool run_ok = (ms.valid != 0) && ms.mode != 0 &&
                        ms.play_state == NC_MODE_PLAY_PLAYING &&
                        !(ms.steps_total > 0 && ms.step >= ms.steps_total);
    if (!run_ok) {
        if (s_state != PM_ST_IDLE) {
            abort_session();
        }
        return;
    }

    const bool legacy_run = (ms.prep_id == 0);
    if (legacy_run) {
        if (s_state == PM_ST_IDLE || s_prep_id != ms.prep_id ||
            s_token != ms.token || s_mode != ms.mode) {
            start_legacy_run(&ms);
        }
        run_tick(&ms, true);
        return;
    }

    // 正常 barrier path：要同 prepare 同一 prep_id／token／mode。
    if (s_state == PM_ST_IDLE || s_prep_id != ms.prep_id ||
        s_token != ms.token || s_mode != ms.mode) {
        // content 理論上一定等齊 ack 才發 RUN；真係見到都照 legacy 起播，唔好靜默。
        start_legacy_run(&ms);
        run_tick(&ms, true);
        return;
    }
    if (s_state == PM_ST_PREPARING && !(s_video_ack && s_audio_ack)) {
        return;   // acks 未齊（正常唔會由 content release）
    }
    s_state = PM_ST_PLAYING;
    run_tick(&ms, false);
}

void nc_player_mode_reset(void)
{
    abort_session();
}

bool nc_player_mode_available(void)
{
    return true;
}
