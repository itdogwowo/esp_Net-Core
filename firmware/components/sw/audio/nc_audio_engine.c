// nc_audio_engine.c — 4 軌 s16 定點混音＋soft limiter＋mode timeline（純 C）。
//
// 混音公式同舊 mp_Net-Core slave/tasks/dj_task.py 一致：
//   term = (sample * gain_q15) >> 15          （算術右移 = floor）
//   sum  = Σ term（int32，最多 4 軌）
//   lim  = limit * 32768 / 100
//   s >  lim → s =  lim + ((s - lim) >> 2)
//   s < -lim → s = -lim + ((s + lim) >> 2)
// 最後 clamp 去 s16（舊 dj_task 以 ptr8 寫入會 wrap；呢度明示飽和）。
// 負數右移用 asr() 自己計 floor，避免 C 的 implementation-defined 行為。
#include "nc_audio_engine.h"

#include <string.h>

#define NC_AUDIO_MIX_BLOCK 64u   // 每次 stack 處理嘅 stereo frames（acc=512B）

uint32_t nc_audio_samples_per_mode_frame(uint16_t frame_ms)
{
    return (uint32_t)(((uint64_t)frame_ms * (uint64_t)NC_AUDIO_RATE) / 1000u);
}

uint64_t nc_audio_boundary(uint16_t frame_ms, uint32_t mode_frame)
{
    return (((uint64_t)mode_frame * (uint64_t)frame_ms) * (uint64_t)NC_AUDIO_RATE) /
           1000u;
}

const char *nc_audio_err_name(nc_audio_err_t err)
{
    switch (err) {
    case NC_AUDIO_OK:            return "ok";
    case NC_AUDIO_ERR_ARG:       return "arg";
    case NC_AUDIO_ERR_NO_BACKEND:return "no_backend";
    case NC_AUDIO_ERR_OPEN:      return "open";
    case NC_AUDIO_ERR_IO:        return "io";
    case NC_AUDIO_ERR_RIFF:      return "riff";
    case NC_AUDIO_ERR_FMT:       return "fmt";
    case NC_AUDIO_ERR_DATA:      return "data";
    case NC_AUDIO_ERR_NON_PCM:   return "non_pcm";
    case NC_AUDIO_ERR_BITS:      return "bits";
    case NC_AUDIO_ERR_CHANNELS:  return "channels";
    case NC_AUDIO_ERR_RATE:      return "rate";
    case NC_AUDIO_ERR_RANGE:     return "range";
    case NC_AUDIO_ERR_TIMEOUT:   return "timeout";
    case NC_AUDIO_ERR_SINK:      return "sink";
    case NC_AUDIO_ERR_STATE:     return "state";
    default:                     return "unknown";
    }
}

esp_err_t nc_audio_err_to_esp(nc_audio_err_t err)
{
    switch (err) {
    case NC_AUDIO_OK:             return ESP_OK;
    case NC_AUDIO_ERR_ARG:
    case NC_AUDIO_ERR_RANGE:      return ESP_ERR_INVALID_ARG;
    case NC_AUDIO_ERR_NO_BACKEND:
    case NC_AUDIO_ERR_NON_PCM:
    case NC_AUDIO_ERR_BITS:
    case NC_AUDIO_ERR_CHANNELS:
    case NC_AUDIO_ERR_RATE:       return ESP_ERR_NOT_SUPPORTED;
    case NC_AUDIO_ERR_OPEN:       return ESP_ERR_NOT_FOUND;
    case NC_AUDIO_ERR_RIFF:
    case NC_AUDIO_ERR_FMT:
    case NC_AUDIO_ERR_DATA:       return ESP_ERR_INVALID_ARG;
    case NC_AUDIO_ERR_TIMEOUT:
    case NC_AUDIO_ERR_STATE:      return ESP_ERR_INVALID_STATE;
    case NC_AUDIO_ERR_IO:
    case NC_AUDIO_ERR_SINK:       return ESP_FAIL;
    default:                      return ESP_FAIL;
    }
}

static uint8_t wav_err_to_audio(nc_wav_err_t w)
{
    switch (w) {
    case NC_WAV_ERR_ARG:               return NC_AUDIO_ERR_ARG;
    case NC_WAV_ERR_OPEN:              return NC_AUDIO_ERR_OPEN;
    case NC_WAV_ERR_IO:                return NC_AUDIO_ERR_IO;
    case NC_WAV_ERR_RIFF:              return NC_AUDIO_ERR_RIFF;
    case NC_WAV_ERR_FMT:               return NC_AUDIO_ERR_FMT;
    case NC_WAV_ERR_DATA:              return NC_AUDIO_ERR_DATA;
    case NC_WAV_ERR_UNSUPPORTED_FORMAT:return NC_AUDIO_ERR_NON_PCM;
    case NC_WAV_ERR_UNSUPPORTED_BITS:  return NC_AUDIO_ERR_BITS;
    case NC_WAV_ERR_UNSUPPORTED_CHANNELS: return NC_AUDIO_ERR_CHANNELS;
    case NC_WAV_OK:
    default:                           return NC_AUDIO_ERR_IO;
    }
}

// floor(x / 2^sh)：C 對負數 >> 係 implementation-defined；自己寫確保同 Python >> 一樣。
static inline int32_t asr(int32_t x, unsigned sh)
{
    if (x >= 0) {
        return x >> sh;
    }
    return -(((-x) + ((int32_t)1 << sh) - 1) >> sh);
}

static inline int32_t soft_limit(int32_t s, int32_t lim)
{
    if (s > lim) {
        s = lim + asr(s - lim, 2);
    } else if (s < -lim) {
        s = -lim + asr(s + lim, 2);
    }
    if (s > 32767) {
        s = 32767;
    } else if (s < -32768) {
        s = -32768;
    }
    return s;
}

static void track_close(nc_audio_track_t *t)
{
    if (t->fp != NULL) {
        (void)fclose(t->fp);
        t->fp = NULL;
    }
}

static void track_fail(nc_audio_track_t *t, nc_audio_err_t err, uint8_t *first,
                       uint8_t *nfailed)
{
    track_close(t);
    t->err = (uint8_t)err;
    t->state = (uint8_t)NC_AUDIO_TRACK_ERROR;
    (*nfailed)++;
    if (*first == (uint8_t)NC_AUDIO_OK) {
        *first = (uint8_t)err;
    }
}

esp_err_t nc_audio_engine_start(nc_audio_engine_t *e,
                                const nc_px_audio_track_t *tracks, uint8_t n,
                                uint8_t limit, uint16_t frame_ms)
{
    if (e == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(e, 0, sizeof(*e));
    e->valid = true;
    e->n = n;
    e->limit = limit;
    e->frame_ms = frame_ms;

    if (tracks == NULL || n == 0 || n > NC_AUDIO_MAX_TRACKS || frame_ms == 0 ||
        limit > 100) {
        e->failed = true;
        e->err = (uint8_t)NC_AUDIO_ERR_ARG;
        e->nfailed = 1;
        e->done = true;
        return ESP_ERR_INVALID_ARG;
    }
    e->samples_per_mode_frame = nc_audio_samples_per_mode_frame(frame_ms);

    uint32_t best_end = 0;
    uint8_t first_err = (uint8_t)NC_AUDIO_OK;
    uint8_t nfailed = 0;

    for (uint8_t i = 0; i < n; i++) {
        nc_audio_track_t *t = &e->tr[i];
        const nc_px_audio_track_t *src = &tracks[i];
        nc_audio_err_t terr = NC_AUDIO_OK;

        t->state = (uint8_t)NC_AUDIO_TRACK_EMPTY;
        t->err = (uint8_t)NC_AUDIO_OK;

        // 防禦：file 欄位一定要喺 128 bytes 內有 NUL，否則唔當字串用。
        if (memchr(src->base.file, '\0', sizeof(src->base.file)) == NULL ||
            src->base.file[0] == '\0') {
            terr = NC_AUDIO_ERR_ARG;
            goto track_done;
        }
        if (src->volume > 100) {
            terr = NC_AUDIO_ERR_ARG;
            goto track_done;
        }
        t->volume = src->volume;
        t->start_frame = src->base.start_frame;
        t->delay_frames = src->base.delay_frames;
        t->frames = src->base.frames;

        t->fp = fopen(src->base.file, "rb");
        if (t->fp == NULL) {
            terr = NC_AUDIO_ERR_OPEN;
            goto track_done;
        }
        {
            nc_wav_err_t why = NC_WAV_OK;
            const esp_err_t we = nc_wav_parse_fp(t->fp, &t->wav, &why);
            if (we != ESP_OK) {
                terr = (nc_audio_err_t)wav_err_to_audio(why);
                goto track_done;
            }
        }
        if (t->wav.sample_rate != NC_AUDIO_RATE) {
            terr = NC_AUDIO_ERR_RATE;
            goto track_done;
        }
        t->mono = (t->wav.channels == 1);
        t->natural_frames = t->wav.total_frames;

        if (t->start_frame >= t->natural_frames) {
            // start_frame 等於 EOF 都當越界（0 個 sample 可播），唔靜默當靜音 track。
            terr = NC_AUDIO_ERR_RANGE;
            goto track_done;
        }
        const uint32_t avail = t->natural_frames - t->start_frame;

        uint32_t play_samples = 0;
        uint32_t play_mode_frames = 0;
        if (t->frames > 0) {
            const uint64_t need = nc_audio_boundary(frame_ms, t->frames);
            if (need == 0 || need > (uint64_t)avail) {
                terr = NC_AUDIO_ERR_RANGE;   // 要求長過檔案剩餘 → 明示拒絕
                goto track_done;
            }
            play_samples = (uint32_t)need;
            play_mode_frames = t->frames;
        } else {
            play_samples = avail;
            const uint64_t denom = (uint64_t)frame_ms * (uint64_t)NC_AUDIO_RATE;
            const uint64_t mf = ((uint64_t)avail * 1000u + denom - 1u) / denom;
            if (mf == 0 || mf > 0xFFFFFFFFu) {
                terr = NC_AUDIO_ERR_RANGE;
                goto track_done;
            }
            play_mode_frames = (uint32_t)mf;
        }
        const uint64_t end = (uint64_t)t->delay_frames + (uint64_t)play_mode_frames;
        if (end > 0xFFFFFFFFu) {
            terr = NC_AUDIO_ERR_RANGE;
            goto track_done;
        }
        t->play_samples = play_samples;
        t->play_mode_frames = play_mode_frames;
        t->end_mode_frame = (uint32_t)end;
        t->read_pos = 0;
        if (fseek(t->fp,
                  (long)((uint64_t)t->wav.data_offset +
                         (uint64_t)t->start_frame * t->wav.block_align),
                  SEEK_SET) != 0) {
            terr = NC_AUDIO_ERR_IO;
            goto track_done;
        }
        t->state = (t->delay_frames == 0u) ? (uint8_t)NC_AUDIO_TRACK_PLAYING
                                           : (uint8_t)NC_AUDIO_TRACK_DELAY;
        if ((uint32_t)end > best_end) {
            best_end = (uint32_t)end;
        }
        continue;

track_done:
        if (terr != NC_AUDIO_OK) {
            track_fail(t, terr, &first_err, &nfailed);
        }
    }

    if (nfailed > 0) {
        // fail closed：任何一軌唔得都唔開 session；已開嘅檔案全部關。
        for (uint8_t i = 0; i < n; i++) {
            nc_audio_track_t *t = &e->tr[i];
            track_close(t);
            if (t->state != (uint8_t)NC_AUDIO_TRACK_ERROR) {
                t->state = (uint8_t)NC_AUDIO_TRACK_EMPTY;
            }
        }
        e->failed = true;
        e->err = first_err;
        e->nfailed = nfailed;
        e->total_mode_frames = 0;
        e->total_samples = 0;
        e->done = true;
        return nc_audio_err_to_esp((nc_audio_err_t)first_err);
    }

    e->total_mode_frames = best_end;
    e->total_samples = nc_audio_boundary(frame_ms, best_end);
    e->done = (best_end == 0u);
    return ESP_OK;
}

void nc_audio_engine_close(nc_audio_engine_t *e)
{
    if (e == NULL) {
        return;
    }
    for (uint8_t i = 0; i < NC_AUDIO_MAX_TRACKS; i++) {
        track_close(&e->tr[i]);
    }
    e->done = true;
    e->valid = false;
}

bool nc_audio_engine_finished(const nc_audio_engine_t *e)
{
    if (e == NULL || !e->valid) {
        return true;
    }
    return e->done || e->sample_pos >= e->total_samples;
}

void nc_audio_engine_get_status(const nc_audio_engine_t *e,
                                nc_audio_status_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (e == NULL) {
        return;
    }
    out->n = e->n;
    out->limit = e->limit;
    out->frame_ms = e->frame_ms;
    out->samples_per_mode_frame = e->samples_per_mode_frame;
    out->total_mode_frames = e->total_mode_frames;
    out->total_samples = e->total_samples;
    out->rendered_samples = e->sample_pos;
    out->mode_frame = e->mode_frame;
    out->err = e->err;
    const uint8_t cnt = (e->n <= NC_AUDIO_MAX_TRACKS) ? e->n : NC_AUDIO_MAX_TRACKS;
    for (uint8_t i = 0; i < cnt; i++) {
        const nc_audio_track_t *t = &e->tr[i];
        nc_audio_track_status_t *s = &out->track[i];
        s->state = t->state;
        s->err = t->err;
        s->volume = t->volume;
        s->mono = t->mono;
        s->truncated = t->truncated;
        s->io_error = t->io_error;
        s->start_frame = t->start_frame;
        s->delay_frames = t->delay_frames;
        s->frames = t->frames;
        s->natural_frames = t->natural_frames;
        s->play_samples = t->play_samples;
        s->play_mode_frames = t->play_mode_frames;
        s->end_mode_frame = t->end_mode_frame;
        s->samples_played = t->read_pos;
    }
}

esp_err_t nc_audio_engine_render(nc_audio_engine_t *e, int16_t *dst,
                                 uint32_t max_frames, uint32_t *out_frames)
{
    if (out_frames != NULL) {
        *out_frames = 0;
    }
    if (e == NULL || dst == NULL || out_frames == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!e->valid || e->failed) {
        return ESP_ERR_INVALID_STATE;
    }
    if (e->done || max_frames == 0) {
        return ESP_OK;
    }

    uint32_t produced = 0;
    const int32_t lim = (int32_t)(((uint32_t)e->limit * 32768u) / 100u);

    while (produced < max_frames && !e->done) {
        const uint32_t k = e->mode_frame;
        if (k >= e->total_mode_frames) {
            e->done = true;
            break;
        }
        const uint64_t b0 = nc_audio_boundary(e->frame_ms, k);
        const uint64_t b1 = nc_audio_boundary(e->frame_ms, k + 1u);
        if (b1 <= b0) {                 // frame_ms>=1 時唔應該發生；防禦
            e->done = true;
            break;
        }
        const uint32_t frame_n = (uint32_t)(b1 - b0);
        uint32_t take = frame_n - e->frame_offset;
        if (take > max_frames - produced) {
            take = max_frames - produced;
        }

        uint32_t done_in_seg = 0;
        while (done_in_seg < take) {
            uint32_t sub = take - done_in_seg;
            if (sub > NC_AUDIO_MIX_BLOCK) {
                sub = NC_AUDIO_MIX_BLOCK;
            }
            int32_t acc[NC_AUDIO_MIX_BLOCK * 2];
            memset(acc, 0, (size_t)sub * 2u * sizeof(int32_t));
            const uint64_t g = b0 + (uint64_t)e->frame_offset + done_in_seg;

            for (uint8_t i = 0; i < e->n; i++) {
                nc_audio_track_t *t = &e->tr[i];
                if (t->fp == NULL || t->err != (uint8_t)NC_AUDIO_OK) {
                    continue;
                }
                const uint64_t start_g = nc_audio_boundary(e->frame_ms, t->delay_frames);
                if (g < start_g) {
                    if (t->state != (uint8_t)NC_AUDIO_TRACK_DONE) {
                        t->state = (uint8_t)NC_AUDIO_TRACK_DELAY;
                    }
                    continue;
                }
                const uint64_t p64 = g - start_g;
                if (p64 >= (uint64_t)t->play_samples) {
                    t->state = (uint8_t)NC_AUDIO_TRACK_DONE;
                    continue;
                }
                if (t->truncated) {
                    // 之前短讀過：之後全部補靜音，唔再讀檔。
                    t->state = (uint8_t)NC_AUDIO_TRACK_DONE;
                    continue;
                }
                const uint32_t p = (uint32_t)p64;
                uint32_t want = t->play_samples - p;
                if (want > sub) {
                    want = sub;
                }
                if (t->read_pos != p) {
                    const uint64_t off = (uint64_t)t->wav.data_offset +
                                         ((uint64_t)t->start_frame + p) *
                                             (uint64_t)t->wav.block_align;
                    if (fseek(t->fp, (long)off, SEEK_SET) != 0) {
                        t->io_error = true;
                        t->read_pos = t->play_samples;
                        t->state = (uint8_t)NC_AUDIO_TRACK_DONE;
                        continue;
                    }
                    t->read_pos = p;
                }

                const uint32_t ch = t->mono ? 1u : 2u;
                const size_t bytes = (size_t)want * t->wav.block_align;
                int16_t raw[NC_AUDIO_MIX_BLOCK * 2];
                const size_t got = fread(raw, 1, bytes, t->fp);
                const uint32_t got_frames = (uint32_t)(got / t->wav.block_align);
                if (got_frames < want) {
                    // 檔案播到一半被截短：剩餘補靜音，標 truncated，唔炸。
                    t->truncated = true;
                    if (ferror(t->fp)) {
                        t->io_error = true;
                    }
                    clearerr(t->fp);
                    memset(raw + (size_t)got_frames * ch, 0,
                           (size_t)(want - got_frames) * t->wav.block_align);
                }

                const int32_t gain = (int32_t)(((uint32_t)t->volume * 32768u) / 100u);
                for (uint32_t j = 0; j < want; j++) {
                    int16_t l;
                    int16_t r;
                    if (t->mono) {
                        l = raw[j];
                        r = raw[j];
                    } else {
                        l = raw[2u * j];
                        r = raw[2u * j + 1u];
                    }
                    acc[2u * j] += asr((int32_t)l * gain, 15);
                    acc[2u * j + 1u] += asr((int32_t)r * gain, 15);
                }

                if (got_frames < want) {
                    t->read_pos = p + got_frames;
                    t->state = (uint8_t)NC_AUDIO_TRACK_DONE;
                } else {
                    t->read_pos = p + want;
                    if (t->read_pos >= t->play_samples) {
                        t->state = (uint8_t)NC_AUDIO_TRACK_DONE;
                    } else {
                        t->state = (uint8_t)NC_AUDIO_TRACK_PLAYING;
                    }
                }
            }

            int16_t *o = dst + (size_t)(produced + done_in_seg) * 2u;
            for (uint32_t j = 0; j < sub; j++) {
                o[2u * j] = (int16_t)soft_limit(acc[2u * j], lim);
                o[2u * j + 1u] = (int16_t)soft_limit(acc[2u * j + 1u], lim);
            }
            done_in_seg += sub;
        }

        produced += take;
        e->sample_pos += take;
        e->frame_offset += take;
        if (e->frame_offset >= frame_n) {
            e->frame_offset = 0;
            e->mode_frame++;
        }
        if (e->mode_frame >= e->total_mode_frames) {
            e->done = true;
        }
    }

    *out_frames = produced;
    return ESP_OK;
}
