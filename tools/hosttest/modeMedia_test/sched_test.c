// modeMedia_test — player_task mode media controller（prepare barrier）host test。
//
// 2027-01-02：video／audio 控制權喺 player_task；mode manager 只發佈意圖。
// prepare barrier：content 先發 phase=PREPARE；player controller 令 video
// 「首幀 decoded 並 park」（prepare_track→prepare_state=READY）、audio「開檔／
// 驗證／armed」，經 nc_mode_media_prep_ack 回報；content release（RUN）後才
// release video／go audio。呢個 test compile 真正 controller＋state＋prep ack，
// 用 stubs 代替 player／audio backend，驗證：
//   · 改完 state 唔算 prepared：PREPARE 期間唔 release／唔播；
//   · 收齊 ack 後 RUN 才 release；delay_frames 控制 video release；
//   · prepare fail／abort／新 prep／reset 會取消舊 job，唔會偷播；
//   · audio backend 未 ready → 跳過 audio，唔卡 video；
//   · legacy（冇 PREPARE 的 RUN）仍可即時起播。
#include "nc_player_mode.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "nc_audio.h"
#include "nc_mode_media_prep.h"
#include "nc_mode_media_state.h"
#include "nc_mode_state.h"
#include "nc_player.h"

static int g_fail;

static void check(bool c, const char *name)
{
    printf("  %s %s\n", c ? "PASS" : "FAIL", name);
    if (!c) {
        g_fail++;
    }
}

// ── backend stubs ───────────────────────────────────────────────────
static int g_video_prep_reqs, g_video_releases, g_video_cancels, g_video_plays;
static int g_video_stops;
static int g_audio_preps, g_audio_gos, g_audio_starts, g_audio_stops;
static int g_video_state;          // nc_player_prep_state_t（模擬 worker）
static int g_video_prep_err;
static esp_err_t g_video_prepare_ret;
static bool g_audio_backend_ready;
static esp_err_t g_audio_prepare_ret;
static char g_video_prep_file[128];
static uint32_t g_video_prep_start, g_video_prep_frames;
static uint16_t g_video_prep_ms;
static char g_audio_prep_file[128];
static uint8_t g_audio_prep_n;

esp_err_t nc_player_prepare_track(const char *file, uint32_t start_frame,
                                  uint32_t frames_mode, uint16_t frame_ms,
                                  uint32_t prep_id)
{
    (void)prep_id;
    g_video_prep_reqs++;
    snprintf(g_video_prep_file, sizeof(g_video_prep_file), "%s", file ? file : "");
    g_video_prep_start = start_frame;
    g_video_prep_frames = frames_mode;
    g_video_prep_ms = frame_ms;
    if (g_video_prepare_ret != ESP_OK) {
        return g_video_prepare_ret;
    }
    g_video_state = NC_PLAYER_PREP_BUSY;
    return ESP_OK;
}

int nc_player_prepare_state(uint32_t prep_id, int *err)
{
    (void)prep_id;
    if (err != NULL) {
        *err = g_video_prep_err;
    }
    return g_video_state;
}

esp_err_t nc_player_release_prepared(uint32_t prep_id)
{
    (void)prep_id;
    if (g_video_state != NC_PLAYER_PREP_READY) {
        return ESP_ERR_INVALID_STATE;
    }
    g_video_state = NC_PLAYER_PREP_RELEASED;
    g_video_releases++;
    return ESP_OK;
}

esp_err_t nc_player_cancel_prepared(uint32_t prep_id)
{
    (void)prep_id;
    g_video_cancels++;
    if (g_video_state == NC_PLAYER_PREP_BUSY ||
        g_video_state == NC_PLAYER_PREP_READY) {
        g_video_state = NC_PLAYER_PREP_NONE;
    }
    return ESP_OK;
}

esp_err_t nc_player_play_track(const char *file, uint32_t start_frame,
                               uint32_t frames_mode, uint16_t frame_ms)
{
    (void)file; (void)start_frame; (void)frames_mode; (void)frame_ms;
    g_video_plays++;
    return ESP_OK;
}

esp_err_t nc_player_stop(void)
{
    g_video_stops++;
    return ESP_OK;
}

bool nc_audio_backend_ready(void)
{
    return g_audio_backend_ready;
}

esp_err_t nc_audio_mode_prepare(const nc_px_audio_track_t *tracks, uint8_t n,
                                uint8_t limit, uint16_t frame_ms)
{
    (void)limit; (void)frame_ms;
    g_audio_preps++;
    g_audio_prep_n = n;
    if (tracks != NULL && n > 0) {
        snprintf(g_audio_prep_file, sizeof(g_audio_prep_file), "%s", tracks[0].base.file);
    }
    return g_audio_prepare_ret;
}

esp_err_t nc_audio_mode_go(void)
{
    g_audio_gos++;
    return ESP_OK;
}

esp_err_t nc_audio_mode_start(const nc_px_audio_track_t *tracks, uint8_t n,
                              uint8_t limit, uint16_t frame_ms)
{
    (void)tracks; (void)n; (void)limit; (void)frame_ms;
    g_audio_starts++;
    return ESP_OK;
}

void nc_audio_mode_stop(void)
{
    g_audio_stops++;
}

static void reset_counters(void)
{
    g_video_prep_reqs = g_video_releases = g_video_cancels = 0;
    g_video_plays = g_video_stops = 0;
    g_audio_preps = g_audio_gos = g_audio_starts = g_audio_stops = 0;
    g_video_state = NC_PLAYER_PREP_NONE;
    g_video_prep_err = 0;
    g_video_prepare_ret = ESP_OK;
    g_audio_backend_ready = true;
    g_audio_prepare_ret = ESP_OK;
    g_video_prep_file[0] = '\0';
    g_audio_prep_file[0] = '\0';
    g_audio_prep_n = 0;
}

static void idle_state(void)
{
    nc_mode_media_state_t ms;
    memset(&ms, 0, sizeof ms);
    ms.phase = NC_MODE_MEDIA_PHASE_IDLE;
    nc_mode_media_state_publish(&ms);
}

static void reset_case(void)
{
    idle_state();
    nc_player_mode_tick();
    nc_player_mode_reset();
    nc_mode_media_prep_reset();
    reset_counters();
}

static nc_mode_media_state_t make_state(uint8_t phase, uint32_t prep_id,
                                        uint32_t token, uint32_t step,
                                        uint32_t total, bool video, bool audio,
                                        uint32_t vdelay)
{
    nc_mode_media_state_t ms;
    memset(&ms, 0, sizeof ms);
    ms.token = token;
    ms.mode = 0x0103;
    ms.frame_ms = 20;
    ms.step = step;
    ms.steps_total = total;
    ms.phase = phase;
    ms.prep_id = prep_id;
    ms.play_state = (phase == NC_MODE_MEDIA_PHASE_PREPARE)
                        ? NC_MODE_PLAY_PREPARING
                        : NC_MODE_PLAY_PLAYING;
    ms.valid = (phase == NC_MODE_MEDIA_PHASE_RUN && (video || audio)) ? 1u : 0u;
    ms.audio_limit = 80;
    if (video) {
        ms.n_video = 1;
        ms.video_tracks[0].delay_frames = vdelay;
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
    if (ms->phase == NC_MODE_MEDIA_PHASE_PREPARE) {
        uint8_t need = 0;
        if (ms->n_video > 0) {
            need |= NC_MODE_PREP_VIDEO;
        }
        if (ms->n_audio > 0) {
            need |= NC_MODE_PREP_AUDIO;
        }
        nc_mode_media_prep_begin(ms->prep_id, need);
    }
    nc_mode_media_state_publish(ms);
}

static void prep_done_with_video_ready(void)
{
    g_video_state = NC_PLAYER_PREP_READY;
    nc_player_mode_tick();   // poll video READY → ack VIDEO
}

int main(void)
{
    printf("modeMedia_test — prepare barrier（player_task mode controller）\n");
    reset_case();

    // 0) 冇 state：唔叫任何 backend。
    idle_state();
    nc_player_mode_tick();
    check(g_video_prep_reqs == 0 && g_audio_preps == 0 && g_video_releases == 0,
          "冇 media state → 唔叫 video／audio");

    // 1) PREPARE：video 首幀 decoded + audio armed 才 ack；未 RUN 唔 release／唔播。
    reset_case();
    nc_mode_media_state_t ms = make_state(NC_MODE_MEDIA_PHASE_PREPARE, 1, 1, 0, 100,
                                          true, true, 0);
    publish(&ms);
    nc_player_mode_tick();
    check(g_video_prep_reqs == 1 && g_audio_preps == 1,
          "PREPARE：video prepare 已排、audio prepare 已做");
    check(g_video_prep_file[0] != '\0' && strcmp(g_video_prep_file, "/sd/media/demo.avi") == 0 &&
          g_video_prep_start == 1 && g_video_prep_frames == 30 && g_video_prep_ms == 20 &&
          strcmp(g_audio_prep_file, "/sd/audio/tone.wav") == 0 && g_audio_prep_n == 1,
          "prepare 傳遞 file／start／frames／frame_ms／audio tracks");
    check(g_video_releases == 0 && g_audio_gos == 0 &&
          g_video_plays == 0 && g_audio_starts == 0,
          "PREPARE 期間：唔 release、唔 go、唔直接播");
    uint8_t fail_mask = 0;
    uint8_t ready = nc_mode_media_prep_poll(1, NC_MODE_PREP_VIDEO | NC_MODE_PREP_AUDIO,
                                            &fail_mask);
    check((ready & NC_MODE_PREP_AUDIO) != 0 && (ready & NC_MODE_PREP_VIDEO) == 0 &&
          fail_mask == 0,
          "video 未 READY：只有 audio ack OK（唔算全部 prepared）");
    prep_done_with_video_ready();
    ready = nc_mode_media_prep_poll(1, NC_MODE_PREP_VIDEO | NC_MODE_PREP_AUDIO, &fail_mask);
    check(ready == (NC_MODE_PREP_VIDEO | NC_MODE_PREP_AUDIO) && fail_mask == 0,
          "video READY + audio armed → 兩個 ack OK");
    check(g_video_releases == 0 && g_audio_gos == 0,
          "收齊 ack 但未 RUN：仍然唔 release");
    ms = make_state(NC_MODE_MEDIA_PHASE_RUN, 1, 1, 0, 100, true, true, 0);
    publish(&ms);
    nc_player_mode_tick();
    check(g_video_releases == 1 && g_audio_gos == 1,
          "RUN（delay=0）：release prepared video＋audio go");
    check(g_video_plays == 0 && g_audio_starts == 0,
          "RUN 用 prepared path：唔再 direct play／audio start");
    nc_player_mode_tick();
    check(g_video_releases == 1 && g_audio_gos == 1,
          "RUN 後同一 prep 唔重複 release／go");

    // 2) video delay_frames=2：RUN 後 step 未到唔 release；audio 照 go。
    reset_case();
    ms = make_state(NC_MODE_MEDIA_PHASE_PREPARE, 2, 2, 0, 100, true, true, 2);
    publish(&ms);
    nc_player_mode_tick();
    prep_done_with_video_ready();
    ms = make_state(NC_MODE_MEDIA_PHASE_RUN, 2, 2, 0, 100, true, true, 2);
    publish(&ms);
    nc_player_mode_tick();
    check(g_audio_gos == 1 && g_video_releases == 0,
          "PREPARE barrier：audio 喺 RUN 即 go；video 等 delay_frames=2");
    ms.step = 1;
    publish(&ms);
    nc_player_mode_tick();
    check(g_video_releases == 0, "step 1 仍未 release video");
    ms.step = 2;
    publish(&ms);
    nc_player_mode_tick();
    check(g_video_releases == 1, "step 2 release prepared video");

    // 3) video prepare 失敗：ack FAIL；content abort（phase IDLE）→ cancel＋audio stop。
    reset_case();
    ms = make_state(NC_MODE_MEDIA_PHASE_PREPARE, 3, 3, 0, 100, true, true, 0);
    publish(&ms);
    nc_player_mode_tick();
    g_video_state = NC_PLAYER_PREP_FAILED;
    g_video_prep_err = (int)ESP_FAIL;
    nc_player_mode_tick();
    ready = nc_mode_media_prep_poll(3, NC_MODE_PREP_VIDEO | NC_MODE_PREP_AUDIO, &fail_mask);
    check((fail_mask & NC_MODE_PREP_VIDEO) != 0 && (ready & NC_MODE_PREP_AUDIO) != 0,
          "video prepare fail → VIDEO ack FAIL（audio 仍 ack OK）");
    idle_state();
    nc_player_mode_tick();
    check(g_video_cancels >= 1 && g_audio_stops >= 1 && g_video_releases == 0 &&
          g_audio_gos == 0,
          "prepare fail／abort：取消 parked video＋停 armed audio，冇 release");

    // 4) audio prepare 失敗 → AUDIO ack FAIL；content abort 會收 video。
    reset_case();
    g_audio_prepare_ret = ESP_FAIL;
    ms = make_state(NC_MODE_MEDIA_PHASE_PREPARE, 4, 4, 0, 100, true, true, 0);
    publish(&ms);
    nc_player_mode_tick();
    prep_done_with_video_ready();
    ready = nc_mode_media_prep_poll(4, NC_MODE_PREP_VIDEO | NC_MODE_PREP_AUDIO, &fail_mask);
    check((fail_mask & NC_MODE_PREP_AUDIO) != 0 && (ready & NC_MODE_PREP_VIDEO) != 0,
          "audio prepare fail → AUDIO ack FAIL");
    idle_state();
    nc_player_mode_tick();
    check(g_video_cancels >= 1 && g_audio_gos == 0 && g_audio_gos == 0,
          "audio fail 後 abort：cancel video、未 go audio");

    // 5) audio backend 未 ready → 跳過 audio，唔卡 video。
    reset_case();
    g_audio_backend_ready = false;
    ms = make_state(NC_MODE_MEDIA_PHASE_PREPARE, 5, 5, 0, 100, true, true, 0);
    publish(&ms);
    nc_player_mode_tick();
    check(g_audio_preps == 0, "audio backend 未 ready → 唔 call audio prepare");
    prep_done_with_video_ready();
    ready = nc_mode_media_prep_poll(5, NC_MODE_PREP_VIDEO | NC_MODE_PREP_AUDIO, &fail_mask);
    check(ready == (NC_MODE_PREP_VIDEO | NC_MODE_PREP_AUDIO) && fail_mask == 0,
          "audio skip 都 ack OK；video READY → 可 release");
    ms = make_state(NC_MODE_MEDIA_PHASE_RUN, 5, 5, 0, 100, true, true, 0);
    publish(&ms);
    nc_player_mode_tick();
    check(g_video_releases == 1 && g_audio_gos == 0 && g_audio_starts == 0,
          "audio 未 ready：video 照 release，唔會 go audio");

    // 6) audio-only：唔 prepare video；RUN → 只有 audio go。
    reset_case();
    ms = make_state(NC_MODE_MEDIA_PHASE_PREPARE, 6, 6, 0, 100, false, true, 0);
    publish(&ms);
    nc_player_mode_tick();
    check(g_video_prep_reqs == 0 && g_audio_preps == 1, "audio-only：只 prepare audio");
    ready = nc_mode_media_prep_poll(6, NC_MODE_PREP_VIDEO | NC_MODE_PREP_AUDIO, &fail_mask);
    check(ready == (NC_MODE_PREP_VIDEO | NC_MODE_PREP_AUDIO) && fail_mask == 0,
          "audio-only：VIDEO 唔需要 prepare 都 ack OK");
    ms = make_state(NC_MODE_MEDIA_PHASE_RUN, 6, 6, 0, 100, false, true, 0);
    publish(&ms);
    nc_player_mode_tick();
    check(g_audio_gos == 1 && g_video_releases == 0 && g_video_plays == 0,
          "audio-only RUN：audio go、唔 release video");

    // 7) video-only：唔 call audio prepare；RUN → release video。
    reset_case();
    ms = make_state(NC_MODE_MEDIA_PHASE_PREPARE, 7, 7, 0, 100, true, false, 0);
    publish(&ms);
    nc_player_mode_tick();
    check(g_audio_preps == 0 && g_video_prep_reqs == 1, "video-only：只 prepare video");
    prep_done_with_video_ready();
    ms = make_state(NC_MODE_MEDIA_PHASE_RUN, 7, 7, 0, 100, true, false, 0);
    publish(&ms);
    nc_player_mode_tick();
    check(g_video_releases == 1 && g_audio_gos == 0,
          "video-only RUN：release video、唔 go audio");

    // 8) abort during PREPARE（pause／stop／reload）：取消 prepared、唔 release。
    reset_case();
    ms = make_state(NC_MODE_MEDIA_PHASE_PREPARE, 8, 8, 0, 100, true, true, 0);
    publish(&ms);
    nc_player_mode_tick();
    prep_done_with_video_ready();
    idle_state();
    nc_player_mode_tick();
    check(g_video_cancels >= 1 && g_audio_stops >= 1 && g_video_releases == 0 &&
          g_audio_gos == 0,
          "PREPARE 中 abort：取消 parked video＋停 armed audio");

    // 9) 新 prep_id：舊 prepared 先取消，再 prepare 新 tracks。
    reset_case();
    ms = make_state(NC_MODE_MEDIA_PHASE_PREPARE, 9, 9, 0, 100, true, true, 0);
    publish(&ms);
    nc_player_mode_tick();
    prep_done_with_video_ready();
    ms = make_state(NC_MODE_MEDIA_PHASE_PREPARE, 10, 10, 0, 100, true, true, 0);
    ms.video_tracks[0].file[0] = '\0';
    snprintf(ms.video_tracks[0].file, sizeof(ms.video_tracks[0].file), "%s", "/sd/media/new.avi");
    publish(&ms);
    nc_player_mode_tick();
    check(g_video_cancels >= 1 && g_audio_stops >= 1,
          "新 prep_id：先取消舊 parked video＋停舊 armed audio");
    check(g_video_prep_reqs == 2 && strcmp(g_video_prep_file, "/sd/media/new.avi") == 0,
          "新 prep_id：再 prepare 新 video track");

    // 10) 舊 prep_id ack 唔可以污染新 prep。
    nc_mode_media_prep_reset();
    nc_mode_media_prep_begin(11, NC_MODE_PREP_VIDEO);
    nc_mode_media_prep_ack(NC_MODE_PREP_VIDEO, 10, true);   // stale
    ready = nc_mode_media_prep_poll(11, NC_MODE_PREP_VIDEO, &fail_mask);
    check(ready == 0 && fail_mask == 0, "prep ack：舊 prep_id ack 被忽略");
    nc_mode_media_prep_ack(NC_MODE_PREP_VIDEO, 11, true);
    ready = nc_mode_media_prep_poll(11, NC_MODE_PREP_VIDEO, &fail_mask);
    check(ready == NC_MODE_PREP_VIDEO && fail_mask == 0, "prep ack：新 prep_id OK");
    nc_mode_media_prep_ack(NC_MODE_PREP_AUDIO, 11, false);
    ready = nc_mode_media_prep_poll(11, NC_MODE_PREP_VIDEO | NC_MODE_PREP_AUDIO, &fail_mask);
    check(ready == NC_MODE_PREP_VIDEO && fail_mask == NC_MODE_PREP_AUDIO,
          "prep ack：fail bit 回報");

    // 11) legacy RUN（phase IDLE＋valid=1，冇 PREPARE）：維持即時起播。
    reset_case();
    ms = make_state(NC_MODE_MEDIA_PHASE_IDLE, 0, 12, 0, 100, true, true, 0);
    ms.valid = 1;
    ms.play_state = NC_MODE_PLAY_PLAYING;
    publish(&ms);
    nc_player_mode_tick();
    check(g_audio_starts == 1 && g_video_plays == 1 && g_video_releases == 0,
          "legacy RUN（冇 prepare）：audio start＋video play_track 即時起播");
    nc_player_mode_tick();
    check(g_audio_starts == 1 && g_video_plays == 1, "legacy RUN 唔重複起");

    // 12) reset（player_task on_stop）：取消 prepared／停 armed audio。
    reset_case();
    ms = make_state(NC_MODE_MEDIA_PHASE_PREPARE, 13, 13, 0, 100, true, true, 0);
    publish(&ms);
    nc_player_mode_tick();
    prep_done_with_video_ready();
    nc_player_mode_reset();
    check(g_video_cancels >= 1 && g_audio_stops >= 1 && g_video_releases == 0 &&
          g_audio_gos == 0,
          "reset：取消 parked video＋停 armed audio");

    // 13) media state snapshot 完整（prep id／phase／tracks）。
    reset_case();
    ms = make_state(NC_MODE_MEDIA_PHASE_PREPARE, 77, 9, 7, 50, true, true, 0);
    publish(&ms);
    nc_mode_media_state_t got;
    check(nc_mode_media_state_get(&got) && got.prep_id == 77 && got.phase == NC_MODE_MEDIA_PHASE_PREPARE &&
          got.token == 9 && got.step == 7 && got.steps_total == 50 &&
          got.n_video == 1 && got.n_audio == 1 &&
          strcmp(got.video_tracks[0].file, "/sd/media/demo.avi") == 0 &&
          strcmp(got.audio_tracks[0].base.file, "/sd/audio/tone.wav") == 0,
          "media state snapshot（prep_id／phase／tracks）完整");

    printf("\n%s（%d 個失敗）\n", g_fail ? "FAILED" : "ALL PASS", g_fail);
    return g_fail ? 1 : 0;
}
