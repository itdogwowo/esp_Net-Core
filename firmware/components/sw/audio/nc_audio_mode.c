// nc_audio_mode.c — mode session：start／stop／pump／status／mode 長度估算。
//
// 一條 audio session 只有一個 owner driver：
//   · nc_audio_mode_start() 由 player_task 的 mode controller（nc_player_mode.c，
//     player_mode_loop 10 ms）叫：
//       驗證＋開檔＋copy 所有 track 欄位（caller 陣列之後可以改）→ 排 pending。
//   · nc_audio_mode_prepare()／nc_audio_mode_go()（2027-01-02 prepare barrier）：
//       prepare = 同上做到 pending 但 armed（s_hold；pump 回 0、唔開 sink、唔出聲）；
//       go = 解除 armed＋wake，audio_task 由 sample 0 開始。
//   · nc_audio_mode_pump() 由 driver task（tasks/audio_task）或 host mock loop 叫：
//       由 pending 接手 → sink open → 逐 chunk render + write → 播完／停 → sink close。
//   · nc_audio_mode_stop() 可以由 player_task mode controller 隨時叫（非阻塞）；pending 即
//       刻釋放，playing 就設 stop flag，driver 喺下個 pump 收尾。
//
// 多 task 同步全部經 sink 提供的 optional callbacks（lock/unlock/wake/
// notify_idle/wait_idle）；host 單執行緒 mock 可以全部 NULL。
#include "nc_audio.h"

#include "nc_audio_engine.h"

#include <stdio.h>
#include <string.h>

static nc_audio_sink_t s_sink;
static bool            s_have_sink;
static nc_audio_engine_t s_engine;
static uint8_t         s_state;       // nc_audio_session_state_t
static bool            s_stop_req;
static bool            s_hold;         // prepare 完但未 go：pump 唔可以開始播
static nc_audio_status_t s_status;

static void sink_lock(void)
{
    if (s_have_sink && s_sink.lock != NULL) {
        s_sink.lock(s_sink.ctx);
    }
}

static void sink_unlock(void)
{
    if (s_have_sink && s_sink.unlock != NULL) {
        s_sink.unlock(s_sink.ctx);
    }
}

static void sink_wake(void)
{
    if (s_have_sink && s_sink.wake != NULL) {
        s_sink.wake(s_sink.ctx);
    }
}

static void sink_notify_idle(void)
{
    if (s_have_sink && s_sink.notify_idle != NULL) {
        s_sink.notify_idle(s_sink.ctx);
    }
}

static void status_put_sink(nc_audio_status_t *st)
{
    st->sink_kind = s_sink.kind;
    if (s_sink.name != NULL) {
        (void)snprintf(st->sink_name, sizeof(st->sink_name), "%s", s_sink.name);
    } else {
        st->sink_name[0] = '\0';
    }
}

esp_err_t nc_audio_backend_register(const nc_audio_sink_t *sink)
{
    if (sink == NULL || sink->open == NULL || sink->write == NULL ||
        sink->close == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_have_sink || s_state != (uint8_t)NC_AUDIO_STATE_IDLE) {
        return ESP_ERR_INVALID_STATE;
    }
    s_sink = *sink;
    s_have_sink = true;
    sink_lock();
    status_put_sink(&s_status);
    sink_unlock();
    return ESP_OK;
}

esp_err_t nc_audio_backend_unregister(void)
{
    if (!s_have_sink) {
        return ESP_OK;
    }
    sink_lock();
    if (s_state != (uint8_t)NC_AUDIO_STATE_IDLE) {
        sink_unlock();
        return ESP_ERR_INVALID_STATE;
    }
    s_status.sink_kind = (uint8_t)NC_AUDIO_SINK_NONE;
    s_status.sink_name[0] = '\0';
    if (s_sink.unlock != NULL) {
        s_sink.unlock(s_sink.ctx);
    }
    s_have_sink = false;
    return ESP_OK;
}

bool nc_audio_backend_ready(void)
{
    return s_have_sink;
}

void nc_audio_mode_status(nc_audio_status_t *out)
{
    if (out == NULL) {
        return;
    }
    if (!s_have_sink) {
        *out = s_status;
        return;
    }
    sink_lock();
    *out = s_status;
    sink_unlock();
}

static esp_err_t mode_start_common(const nc_px_audio_track_t *tracks, uint8_t n,
                                   uint8_t limit, uint16_t frame_ms, bool hold)
{
    if (!s_have_sink) {
        // 冇 backend：明確報，唔好扮開始咗。
        memset(&s_status, 0, sizeof(s_status));
        s_status.err = (uint8_t)NC_AUDIO_ERR_NO_BACKEND;
        s_status.end_reason = (uint8_t)NC_AUDIO_END_ERROR;
        s_status.n = n;
        s_status.limit = limit;
        s_status.frame_ms = frame_ms;
        return ESP_ERR_NOT_SUPPORTED;
    }

    // 先喺 lock 外驗證＋開檔（舊 session 可以照播）；engine 自己 copy 欄位，
    // caller 個 tracks 陣列之後改都唔影響。
    nc_audio_engine_t e;
    const esp_err_t err = nc_audio_engine_start(&e, tracks, n, limit, frame_ms);
    if (err != ESP_OK) {
        sink_lock();
        if (s_state == (uint8_t)NC_AUDIO_STATE_IDLE) {
            // 冇進行中 session 先覆寫 status；唔好蓋走正在播嘅診斷。
            nc_audio_engine_get_status(&e, &s_status);
            status_put_sink(&s_status);
            s_status.active = false;
            s_status.state = (uint8_t)NC_AUDIO_STATE_IDLE;
            s_status.end_reason = (uint8_t)NC_AUDIO_END_ERROR;
        }
        sink_unlock();
        nc_audio_engine_close(&e);
        return err;
    }

    // 舊 session（pending／playing）先收走。pending 直接釋放；playing 要
    // driver 喺 chunk 邊界收尾，靠 wait_idle 等（stale notify 由 loop 重試）。
    bool idle = false;
    for (int tries = 0; tries < 8; tries++) {
        sink_lock();
        if (s_state == (uint8_t)NC_AUDIO_STATE_IDLE) {
            sink_unlock();
            idle = true;
            break;
        }
        if (s_state == (uint8_t)NC_AUDIO_STATE_PENDING) {
            nc_audio_engine_close(&s_engine);
            s_state = (uint8_t)NC_AUDIO_STATE_IDLE;
            s_stop_req = false;
            s_hold = false;
            sink_unlock();
            idle = true;
            break;
        }
        // PLAYING
        if (s_sink.wait_idle == NULL) {
            sink_unlock();
            break;
        }
        s_stop_req = true;
        sink_wake();
        sink_unlock();
        if (!s_sink.wait_idle(s_sink.ctx, 1000)) {
            break;                       // timeout → 下面 idle=false
        }
    }
    if (!idle) {
        nc_audio_engine_close(&e);
        return ESP_ERR_INVALID_STATE;
    }

    sink_lock();
    if (s_state != (uint8_t)NC_AUDIO_STATE_IDLE) {
        sink_unlock();
        nc_audio_engine_close(&e);
        return ESP_ERR_INVALID_STATE;
    }
    s_engine = e;
    s_state = (uint8_t)NC_AUDIO_STATE_PENDING;
    s_stop_req = false;
    s_hold = hold;
    nc_audio_engine_get_status(&s_engine, &s_status);
    status_put_sink(&s_status);
    s_status.active = true;
    s_status.state = (uint8_t)NC_AUDIO_STATE_PENDING;
    s_status.end_reason = (uint8_t)NC_AUDIO_END_NONE;
    if (!hold) {
        sink_wake();
    }
    sink_unlock();
    return ESP_OK;
}

// 正常起播：一次過 open＋validate＋pending＋wake（舊 caller 語義不變）。
esp_err_t nc_audio_mode_start(const nc_px_audio_track_t *tracks, uint8_t n,
                              uint8_t limit, uint16_t frame_ms)
{
    return mode_start_common(tracks, n, limit, frame_ms, false);
}

// prepare barrier（2027-01-02）：只 open／parse／validate／seek＋armed，
// 唔 wake、pump 見到 s_hold 會回 0；等 content release 後 nc_audio_mode_go()。
esp_err_t nc_audio_mode_prepare(const nc_px_audio_track_t *tracks, uint8_t n,
                                uint8_t limit, uint16_t frame_ms)
{
    return mode_start_common(tracks, n, limit, frame_ms, true);
}

esp_err_t nc_audio_mode_go(void)
{
    if (!s_have_sink) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    sink_lock();
    if (s_state == (uint8_t)NC_AUDIO_STATE_PENDING && s_hold) {
        s_hold = false;
        sink_wake();
        sink_unlock();
        return ESP_OK;
    }
    if (s_state == (uint8_t)NC_AUDIO_STATE_PLAYING && !s_hold) {
        sink_unlock();
        return ESP_OK;
    }
    sink_unlock();
    return ESP_ERR_INVALID_STATE;
}

void nc_audio_mode_stop(void)
{
    if (!s_have_sink) {
        return;
    }
    sink_lock();
    if (s_state == (uint8_t)NC_AUDIO_STATE_PENDING) {
        // 未開始播：即刻釋放，唔使等 driver。
        nc_audio_engine_get_status(&s_engine, &s_status);
        status_put_sink(&s_status);
        nc_audio_engine_close(&s_engine);
        s_state = (uint8_t)NC_AUDIO_STATE_IDLE;
        s_stop_req = false;
        s_hold = false;
        s_status.active = false;
        s_status.state = (uint8_t)NC_AUDIO_STATE_IDLE;
        s_status.end_reason = (uint8_t)NC_AUDIO_END_STOPPED;
    } else if (s_state == (uint8_t)NC_AUDIO_STATE_PLAYING) {
        // 非阻塞：driver 下一個 pump 見到 flag 就收尾。
        s_stop_req = true;
        s_hold = false;
        sink_wake();
    }
    sink_unlock();
}

static int finish_session(uint8_t reason, uint8_t err)
{
    // 只有 driver 會入嚟；sink 一定開咗（open 成功之後先會行 render）。
    s_sink.close(s_sink.ctx);

    sink_lock();
    nc_audio_engine_get_status(&s_engine, &s_status);
    status_put_sink(&s_status);
    s_status.state = (uint8_t)NC_AUDIO_STATE_IDLE;
    s_status.active = false;
    s_status.end_reason = reason;
    if (err != (uint8_t)NC_AUDIO_OK) {
        s_status.err = err;
    }
    nc_audio_engine_close(&s_engine);
    s_state = (uint8_t)NC_AUDIO_STATE_IDLE;
    s_stop_req = false;
    s_hold = false;
    sink_unlock();
    sink_notify_idle();
    return (reason == (uint8_t)NC_AUDIO_END_ERROR) ? -1 : 0;
}

int nc_audio_mode_pump(int16_t *buf, size_t frames, uint32_t timeout_ms)
{
    if (!s_have_sink || buf == NULL || frames == 0) {
        return -1;
    }
    if (frames > 0xFFFFFFFFu) {
        frames = 0xFFFFFFFFu;
    }

    bool need_open = false;
    sink_lock();
    if (s_state == (uint8_t)NC_AUDIO_STATE_IDLE) {
        sink_unlock();
        return 0;
    }
    if (s_state == (uint8_t)NC_AUDIO_STATE_PENDING) {
        if (s_hold) {
            sink_unlock();
            return 0;               // prepare barrier：armed，等 go
        }
        s_state = (uint8_t)NC_AUDIO_STATE_PLAYING;
        s_stop_req = false;
        s_hold = false;
        s_status.state = (uint8_t)NC_AUDIO_STATE_PLAYING;
        s_status.active = true;
        need_open = true;
    }
    sink_unlock();

    if (need_open) {
        const esp_err_t oe = s_sink.open(s_sink.ctx, NC_AUDIO_RATE, NC_AUDIO_CHANNELS);
        if (oe != ESP_OK) {
            sink_lock();
            nc_audio_engine_get_status(&s_engine, &s_status);
            status_put_sink(&s_status);
            s_status.err = (uint8_t)NC_AUDIO_ERR_SINK;
            s_status.state = (uint8_t)NC_AUDIO_STATE_IDLE;
            s_status.active = false;
            s_status.end_reason = (uint8_t)NC_AUDIO_END_ERROR;
            nc_audio_engine_close(&s_engine);
            s_state = (uint8_t)NC_AUDIO_STATE_IDLE;
            s_stop_req = false;
            sink_unlock();
            sink_notify_idle();
            return -1;
        }
    }

    sink_lock();
    const bool stop = s_stop_req;
    const bool done = nc_audio_engine_finished(&s_engine);
    sink_unlock();
    if (done) {
        return finish_session((uint8_t)NC_AUDIO_END_COMPLETE, (uint8_t)NC_AUDIO_OK);
    }
    if (stop) {
        return finish_session((uint8_t)NC_AUDIO_END_STOPPED, (uint8_t)NC_AUDIO_OK);
    }

    uint32_t got = 0;
    const esp_err_t re = nc_audio_engine_render(&s_engine, buf, (uint32_t)frames, &got);
    if (re != ESP_OK) {
        return finish_session((uint8_t)NC_AUDIO_END_ERROR, (uint8_t)NC_AUDIO_ERR_IO);
    }
    if (got == 0) {
        return finish_session((uint8_t)NC_AUDIO_END_COMPLETE, (uint8_t)NC_AUDIO_OK);
    }
    const esp_err_t we = s_sink.write(s_sink.ctx, buf, got, timeout_ms);
    if (we != ESP_OK) {
        return finish_session((uint8_t)NC_AUDIO_END_ERROR, (uint8_t)NC_AUDIO_ERR_SINK);
    }

    sink_lock();
    if (s_state == (uint8_t)NC_AUDIO_STATE_PLAYING) {
        nc_audio_engine_get_status(&s_engine, &s_status);
        status_put_sink(&s_status);
        s_status.state = (uint8_t)NC_AUDIO_STATE_PLAYING;
        s_status.active = true;
        s_status.end_reason = (uint8_t)NC_AUDIO_END_NONE;
    }
    sink_unlock();
    return 1;
}

uint32_t nc_audio_mode_steps(const nc_px_audio_track_t *tracks, uint8_t n,
                             uint16_t frame_ms)
{
    if (tracks == NULL || n == 0 || n > NC_AUDIO_MAX_TRACKS || frame_ms == 0) {
        return 0;
    }
    uint64_t best = 0;
    for (uint8_t i = 0; i < n; i++) {
        const nc_px_audio_track_t *t = &tracks[i];
        if (t->volume > 100) {
            continue;
        }
        if (t->base.frames > 0) {
            // 指定格數：唔使開檔都知佔幾多格（file 存在／range 由 start 驗）。
            const uint64_t end = (uint64_t)t->base.delay_frames + (uint64_t)t->base.frames;
            if (end > best) {
                best = (end > 0xFFFFFFFFu) ? 0xFFFFFFFFu : end;
            }
            continue;
        }
        if (memchr(t->base.file, '\0', sizeof(t->base.file)) == NULL ||
            t->base.file[0] == '\0') {
            continue;
        }
        nc_wav_info_t w;
        nc_wav_err_t why = NC_WAV_OK;
        if (nc_wav_parse_file(t->base.file, &w, &why) != ESP_OK) {
            continue;
        }
        if (w.sample_rate != NC_AUDIO_RATE || w.channels > 2) {
            continue;
        }
        if (t->base.start_frame >= w.total_frames) {
            continue;
        }
        const uint32_t avail = w.total_frames - t->base.start_frame;
        const uint64_t denom = (uint64_t)frame_ms * (uint64_t)NC_AUDIO_RATE;
        const uint64_t mf = ((uint64_t)avail * 1000u + denom - 1u) / denom;
        const uint64_t end = (uint64_t)t->base.delay_frames + mf;
        if (end > best) {
            best = (end > 0xFFFFFFFFu) ? 0xFFFFFFFFu : end;
        }
    }
    return (uint32_t)best;
}
