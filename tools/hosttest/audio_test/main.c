// audio_test：mode JSON audio.tracks runtime 的 host test（2026-12-31）。
//
// 覆蓋：
//   · nc_wav：RIFF/WAVE header、chunk 跳過、mono/stereo、natural frame count、
//     截短／串流 data、非 PCM／非 16-bit／>2ch 等明示拒絕；
//   · mode runtime：start 驗證（missing／format／rate／range／args、fail closed）、
//     mock sink 的 start→pump→status→close、delay／frames／start_frame／volume／
//     4 軌混音／soft limiter／timeline（含 odd frame_ms 邊界）、natural EOF、
//     播放中檔案被截短、stop pending／playing、restart、sink error、fd 冇漏。
//
// 手動 run：bash tools/hosttest/audio_test/run.sh
#define _POSIX_C_SOURCE 200809L

#include "nc_audio.h"
#include "nc_audio_engine.h"
#include "nc_wav.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fails;
static int g_checks;

static char g_data[1024];

#define CHECK(c)                                                              \
    do {                                                                      \
        g_checks++;                                                           \
        if (!(c)) {                                                           \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);      \
            g_fails++;                                                        \
        }                                                                     \
    } while (0)

#define CHECK_U32(actual, expected)                                           \
    do {                                                                      \
        const uint32_t a_ = (uint32_t)(actual);                               \
        const uint32_t e_ = (uint32_t)(expected);                             \
        g_checks++;                                                           \
        if (a_ != e_) {                                                       \
            fprintf(stderr, "FAIL %s:%d: %s = %u (0x%x), expected %u\n",      \
                    __FILE__, __LINE__, #actual, a_, a_, e_);                 \
            g_fails++;                                                        \
        }                                                                     \
    } while (0)

#define CHECK_I32(actual, expected)                                           \
    do {                                                                      \
        const int32_t a_ = (int32_t)(actual);                                 \
        const int32_t e_ = (int32_t)(expected);                               \
        g_checks++;                                                           \
        if (a_ != e_) {                                                       \
            fprintf(stderr, "FAIL %s:%d: %s = %d, expected %d\n",             \
                    __FILE__, __LINE__, #actual, (int)a_, (int)e_);           \
            g_fails++;                                                        \
        }                                                                     \
    } while (0)

#define CHECK_U64(actual, expected)                                           \
    do {                                                                      \
        const unsigned long long a_ = (unsigned long long)(actual);           \
        const unsigned long long e_ = (unsigned long long)(expected);         \
        g_checks++;                                                           \
        if (a_ != e_) {                                                       \
            fprintf(stderr, "FAIL %s:%d: %s = %llu, expected %llu\n",         \
                    __FILE__, __LINE__, #actual, a_, e_);                     \
            g_fails++;                                                        \
        }                                                                     \
    } while (0)

// 組 path（唔用 snprintf("%s/%s") 以免 -Wformat-truncation 對 128-byte file 欄位報警）。
static void join_path(char *dst, size_t cap, const char *dir, const char *name)
{
    size_t n = strlen(dir);
    if (n > cap - 1) {
        n = cap - 1;
    }
    memcpy(dst, dir, n);
    if (n < cap - 1) {
        dst[n++] = '/';
    }
    size_t m = strlen(name);
    if (m > cap - 1 - n) {
        m = cap - 1 - n;
    }
    memcpy(dst + n, name, m);
    dst[n + m] = '\0';
}

static void tpath(char *out, size_t cap, const char *name)
{
    join_path(out, cap, g_data, name);
}

// ── 參考混音公式（同 nc_audio.h 契約一致；故意獨立寫一次）──────────────
static int32_t ref_asr(int32_t x, unsigned sh)
{
    if (x >= 0) {
        return x >> sh;
    }
    return -(((-x) + ((int32_t)1 << sh) - 1) >> sh);
}

static int32_t ref_term(int32_t sample, uint8_t vol)
{
    const int32_t gain = (int32_t)(((uint32_t)vol * 32768u) / 100u);
    return ref_asr(sample * gain, 15);
}

static int32_t ref_limit(int32_t s, uint8_t limit)
{
    const int32_t lim = (int32_t)(((uint32_t)limit * 32768u) / 100u);
    if (s > lim) {
        s = lim + ref_asr(s - lim, 2);
    } else if (s < -lim) {
        s = -lim + ref_asr(s + lim, 2);
    }
    if (s > 32767) {
        s = 32767;
    } else if (s < -32768) {
        s = -32768;
    }
    return s;
}

// ── 測試側 raw PCM（經 nc_wav parser 拿 data_offset，再讀 bytes）──────
typedef struct {
    int16_t *pcm;
    uint32_t frames;
    uint32_t ch;
} raw_wav_t;

static bool raw_load(const char *path, raw_wav_t *out)
{
    memset(out, 0, sizeof(*out));
    nc_wav_info_t w;
    if (nc_wav_parse_file(path, &w, NULL) != ESP_OK) {
        return false;
    }
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return false;
    }
    int16_t *p = (int16_t *)malloc(w.data_bytes);
    if (p == NULL) {
        (void)fclose(f);
        return false;
    }
    if (fseek(f, (long)w.data_offset, SEEK_SET) != 0 ||
        fread(p, 1, w.data_bytes, f) != w.data_bytes) {
        free(p);
        (void)fclose(f);
        return false;
    }
    (void)fclose(f);
    out->pcm = p;
    out->frames = w.total_frames;
    out->ch = w.channels;
    return true;
}

static void raw_free(raw_wav_t *r)
{
    free(r->pcm);
    memset(r, 0, sizeof(*r));
}

static int32_t raw_s(const raw_wav_t *r, uint32_t frame, uint32_t channel)
{
    const uint32_t c = (r->ch == 1u) ? 0u : channel;
    return r->pcm[(size_t)frame * r->ch + c];
}

// ── mock sink：捕獲 PCM、記 open/close/write、可設定失敗 ───────────────
typedef struct {
    int16_t *pcm;
    size_t frames;
    size_t cap;
    int opens;
    int closes;
    int writes;
    uint32_t open_rate;
    uint8_t open_channels;
    bool fail_open;
    int fail_write_at;      // 第 N 次 write（0-based）失敗；-1 = 唔失敗
} mock_t;

static mock_t g_mock;

static void mock_clear_capture(void)
{
    free(g_mock.pcm);
    g_mock.pcm = NULL;
    g_mock.frames = 0;
    g_mock.cap = 0;
}

static void mock_reset(void)
{
    mock_clear_capture();
    memset(&g_mock, 0, sizeof(g_mock));
    g_mock.fail_write_at = -1;
}

static esp_err_t mock_open(void *ctx, uint32_t rate, uint8_t channels)
{
    mock_t *m = (mock_t *)ctx;
    m->opens++;
    m->open_rate = rate;
    m->open_channels = channels;
    if (m->fail_open) {
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t mock_write(void *ctx, const int16_t *pcm, size_t frames,
                            uint32_t timeout_ms)
{
    (void)timeout_ms;
    mock_t *m = (mock_t *)ctx;
    if (m->fail_write_at >= 0 && m->writes >= m->fail_write_at) {
        return ESP_FAIL;
    }
    const size_t need = m->frames + frames;
    if (need > m->cap) {
        size_t ncap = (m->cap == 0) ? 4096u : m->cap;
        while (ncap < need) {
            ncap *= 2u;
        }
        int16_t *np = (int16_t *)realloc(m->pcm, ncap * 2u * sizeof(int16_t));
        if (np == NULL) {
            return ESP_FAIL;
        }
        m->pcm = np;
        m->cap = ncap;
    }
    memcpy(m->pcm + m->frames * 2u, pcm, frames * 2u * sizeof(int16_t));
    m->frames += frames;
    m->writes++;
    return ESP_OK;
}

static void mock_close(void *ctx)
{
    mock_t *m = (mock_t *)ctx;
    m->closes++;
}

static nc_audio_sink_t make_mock_sink(void)
{
    nc_audio_sink_t s;
    memset(&s, 0, sizeof(s));
    s.ctx = &g_mock;
    s.name = "mock";
    s.kind = (uint8_t)NC_AUDIO_SINK_MOCK;
    s.open = mock_open;
    s.write = mock_write;
    s.close = mock_close;
    return s;
}

// pump 直到 session 完／停（0）或 error（<0）。chunk <= 512。
static int pump_all(size_t chunk, int *chunks_out)
{
    int16_t buf[512 * 2];
    int chunks = 0;
    for (int i = 0; i < 200000; i++) {
        const int r = nc_audio_mode_pump(buf, chunk, 100);
        if (r > 0) {
            chunks++;
            continue;
        }
        if (chunks_out != NULL) {
            *chunks_out = chunks;
        }
        return r;
    }
    if (chunks_out != NULL) {
        *chunks_out = chunks;
    }
    return -99;
}

static nc_audio_status_t status_get(void)
{
    nc_audio_status_t st;
    nc_audio_mode_status(&st);
    return st;
}

static nc_px_audio_track_t mk(const char *name, uint32_t start, uint32_t delay,
                              uint32_t frames, uint8_t vol)
{
    nc_px_audio_track_t t;
    memset(&t, 0, sizeof(t));
    join_path(t.base.file, sizeof(t.base.file), g_data, name);
    t.base.start_frame = start;
    t.base.delay_frames = delay;
    t.base.frames = frames;
    t.volume = vol;
    return t;
}

static esp_err_t start_one(const char *name, uint32_t start, uint32_t delay,
                           uint32_t frames, uint8_t vol, uint8_t limit,
                           uint16_t frame_ms)
{
    nc_px_audio_track_t t = mk(name, start, delay, frames, vol);
    return nc_audio_mode_start(&t, 1, limit, frame_ms);
}

// 比較 mock 捕獲嘅 PCM 同 per-sample 期望（期望由 callback 提供 L／R）。
typedef void (*expect_fn)(uint32_t i, void *ctx, int32_t *l, int32_t *r);

static bool compare_pcm(expect_fn fn, void *ctx, const char *tag)
{
    for (size_t i = 0; i < g_mock.frames; i++) {
        int32_t el = 0;
        int32_t er = 0;
        fn((uint32_t)i, ctx, &el, &er);
        const int32_t al = g_mock.pcm[2u * i];
        const int32_t ar = g_mock.pcm[2u * i + 1u];
        if (al != el || ar != er) {
            fprintf(stderr,
                    "FAIL %s: sample %zu got (%d,%d), expected (%d,%d)\n",
                    tag, i, (int)al, (int)ar, (int)el, (int)er);
            g_checks++;
            g_fails++;
            return false;
        }
    }
    g_checks++;
    return true;
}

// ═══════════════════════ WAV header tests ═══════════════════════
static void test_wav(void)
{
    char p[1024];
    nc_wav_info_t w;
    nc_wav_err_t why = NC_WAV_OK;

    tpath(p, sizeof(p), "tone_lr_1s.wav");
    CHECK(nc_wav_parse_file(p, &w, &why) == ESP_OK);
    CHECK(why == NC_WAV_OK);
    CHECK_U32(w.format_tag, 1);
    CHECK_U32(w.channels, 2);
    CHECK_U32(w.bits_per_sample, 16);
    CHECK_U32(w.sample_rate, 44100);
    CHECK_U32(w.block_align, 4);
    CHECK_U32(w.byte_rate, 176400);
    CHECK_U32(w.data_offset, 44);
    CHECK_U32(w.data_bytes, 176400);
    CHECK_U32(w.declared_data_bytes, 176400);
    CHECK_U32(w.total_frames, 44100);
    CHECK(!w.truncated);

    tpath(p, sizeof(p), "tone_220_500ms.wav");
    CHECK(nc_wav_parse_file(p, &w, &why) == ESP_OK);
    CHECK_U32(w.total_frames, 22050);
    CHECK_U32(w.data_bytes, 88200);
    CHECK(!w.truncated);

    tpath(p, sizeof(p), "mono_330_300ms.wav");
    CHECK(nc_wav_parse_file(p, &w, &why) == ESP_OK);
    CHECK_U32(w.channels, 1);
    CHECK_U32(w.block_align, 2);
    CHECK_U32(w.byte_rate, 88200);
    CHECK_U32(w.data_offset, 44);
    CHECK_U32(w.data_bytes, 26460);
    CHECK_U32(w.total_frames, 13230);

    // LIST/JUNK odd-size chunks：data_offset = 44 + 14 + 14 = 72。
    tpath(p, sizeof(p), "tone_list_500ms.wav");
    CHECK(nc_wav_parse_file(p, &w, &why) == ESP_OK);
    CHECK_U32(w.data_offset, 72);
    CHECK_U32(w.total_frames, 22050);
    CHECK_U32(w.data_bytes, 88200);
    CHECK(!w.truncated);

    // data size 0xFFFFFFFF：讀到 EOF，唔當 truncated。
    tpath(p, sizeof(p), "tone_stream_200ms.wav");
    CHECK(nc_wav_parse_file(p, &w, &why) == ESP_OK);
    CHECK_U32(w.declared_data_bytes, 0xFFFFFFFFu);
    CHECK_U32(w.data_bytes, 35280);
    CHECK_U32(w.total_frames, 8820);
    CHECK(!w.truncated);

    // Header 寫 1.0 s，實際只有 0.25 s：natural frame count 跟實際 bytes。
    tpath(p, sizeof(p), "truncated_data_1s.wav");
    CHECK(nc_wav_parse_file(p, &w, &why) == ESP_OK);
    CHECK_U32(w.declared_data_bytes, 176400);
    CHECK_U32(w.data_bytes, 44100);
    CHECK_U32(w.total_frames, 11025);
    CHECK(w.truncated);

    // 48k 係合法 WAV；runtime 才 reject RATE。
    tpath(p, sizeof(p), "tone_48k_300ms.wav");
    CHECK(nc_wav_parse_file(p, &w, &why) == ESP_OK);
    CHECK_U32(w.sample_rate, 48000);
    CHECK_U32(w.total_frames, 14400);

    struct {
        const char *name;
        nc_wav_err_t err;
    } const bad[] = {
        { "bad_short.wav", NC_WAV_ERR_RIFF },
        { "bad_not_riff.wav", NC_WAV_ERR_RIFF },
        { "bad_no_fmt.wav", NC_WAV_ERR_FMT },
        { "bad_no_data.wav", NC_WAV_ERR_DATA },
        { "bad_float.wav", NC_WAV_ERR_UNSUPPORTED_FORMAT },
        { "bad_8bit.wav", NC_WAV_ERR_UNSUPPORTED_BITS },
        { "bad_3ch.wav", NC_WAV_ERR_UNSUPPORTED_CHANNELS },
        { "bad_fmt_inconsistent.wav", NC_WAV_ERR_FMT },
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        tpath(p, sizeof(p), bad[i].name);
        why = NC_WAV_OK;
        CHECK(nc_wav_parse_file(p, &w, &why) != ESP_OK);
        CHECK(why == bad[i].err);
    }

    why = NC_WAV_OK;
    CHECK(nc_wav_parse_file("/nonexistent/audio_test/no_such.wav", &w, &why) ==
          ESP_ERR_NOT_FOUND);
    CHECK(why == NC_WAV_ERR_OPEN);
    CHECK(nc_wav_parse_file(NULL, &w, &why) == ESP_ERR_INVALID_ARG);
    CHECK(why == NC_WAV_ERR_ARG);
    CHECK(nc_wav_err_name(NC_WAV_ERR_DATA) != NULL);
    CHECK(strcmp(nc_wav_err_name(NC_WAV_ERR_UNSUPPORTED_BITS), "unsupported_bits") == 0);
    printf("wav parser: OK\n");
}

// ═══════════════════════ validation / errors ═══════════════════════
static void test_validation(void)
{
    nc_audio_status_t st;

    struct {
        const char *name;
        esp_err_t esp;
        uint8_t err;
        bool missing;
    } const cases[] = {
        { "missing_file.wav", ESP_ERR_NOT_FOUND, NC_AUDIO_ERR_OPEN, true },
        { "bad_short.wav", ESP_ERR_INVALID_ARG, NC_AUDIO_ERR_RIFF, false },
        { "bad_not_riff.wav", ESP_ERR_INVALID_ARG, NC_AUDIO_ERR_RIFF, false },
        { "bad_no_fmt.wav", ESP_ERR_INVALID_ARG, NC_AUDIO_ERR_FMT, false },
        { "bad_no_data.wav", ESP_ERR_INVALID_ARG, NC_AUDIO_ERR_DATA, false },
        { "bad_float.wav", ESP_ERR_NOT_SUPPORTED, NC_AUDIO_ERR_NON_PCM, false },
        { "bad_8bit.wav", ESP_ERR_NOT_SUPPORTED, NC_AUDIO_ERR_BITS, false },
        { "bad_3ch.wav", ESP_ERR_NOT_SUPPORTED, NC_AUDIO_ERR_CHANNELS, false },
        { "bad_fmt_inconsistent.wav", ESP_ERR_INVALID_ARG, NC_AUDIO_ERR_FMT, false },
        { "tone_48k_300ms.wav", ESP_ERR_NOT_SUPPORTED, NC_AUDIO_ERR_RATE, false },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        mock_reset();
        const esp_err_t e = start_one(cases[i].name, 0, 0, 0, 100, 80, 20);
        CHECK(e == cases[i].esp);
        st = status_get();
        CHECK(!st.active);
        CHECK_U32(st.state, NC_AUDIO_STATE_IDLE);
        CHECK_U32(st.end_reason, NC_AUDIO_END_ERROR);
        CHECK_U32(st.err, cases[i].err);
        CHECK_U32(st.track[0].err, cases[i].err);
        CHECK_U32(st.track[0].state, NC_AUDIO_TRACK_ERROR);
        CHECK_U32(g_mock.opens, 0);
        CHECK_U32(g_mock.writes, 0);
    }

    // start_frame 越界（等於 EOF 都當越界）。
    mock_reset();
    CHECK(start_one("tone_220_500ms.wav", 22050, 0, 0, 100, 80, 20) ==
          ESP_ERR_INVALID_ARG);
    st = status_get();
    CHECK_U32(st.err, NC_AUDIO_ERR_RANGE);
    CHECK_U32(st.track[0].err, NC_AUDIO_ERR_RANGE);
    CHECK_U32(st.end_reason, NC_AUDIO_END_ERROR);

    // frames 超出剩餘樣本：tone_220_500ms 22050 frames；start=20000 → avail 2050。
    mock_reset();
    CHECK(start_one("tone_220_500ms.wav", 20000, 0, 3, 100, 80, 20) ==
          ESP_ERR_INVALID_ARG);
    st = status_get();
    CHECK_U32(st.err, NC_AUDIO_ERR_RANGE);
    // 2 格 = 1764 samples ≤ 2050 → OK。
    mock_reset();
    CHECK(start_one("tone_220_500ms.wav", 20000, 0, 2, 100, 100, 20) == ESP_OK);
    CHECK(pump_all(256, NULL) == 0);
    CHECK_U32(g_mock.frames, 1764);

    // 邊界：tone_lr_1s start=4410 → avail 39690 = 45 × 882。
    mock_reset();
    CHECK(start_one("tone_lr_1s.wav", 4410, 0, 45, 100, 100, 20) == ESP_OK);
    CHECK_U32(status_get().total_samples, 39690);
    CHECK(pump_all(256, NULL) == 0);
    CHECK_U32(g_mock.frames, 39690);
    mock_reset();
    CHECK(start_one("tone_lr_1s.wav", 4410, 0, 46, 100, 100, 20) ==
          ESP_ERR_INVALID_ARG);
    CHECK_U32(status_get().err, NC_AUDIO_ERR_RANGE);

    // 參數 validation。
    mock_reset();
    {
        nc_px_audio_track_t t = mk("tone_220_500ms.wav", 0, 0, 1, 101);
        CHECK(nc_audio_mode_start(&t, 1, 80, 20) == ESP_ERR_INVALID_ARG);
        st = status_get();
        CHECK_U32(st.err, NC_AUDIO_ERR_ARG);
        CHECK_U32(st.track[0].err, NC_AUDIO_ERR_ARG);
    }
    mock_reset();
    CHECK(start_one("tone_220_500ms.wav", 0, 0, 1, 100, 101, 20) ==
          ESP_ERR_INVALID_ARG);
    CHECK_U32(status_get().err, NC_AUDIO_ERR_ARG);
    mock_reset();
    CHECK(start_one("tone_220_500ms.wav", 0, 0, 1, 100, 80, 0) ==
          ESP_ERR_INVALID_ARG);
    CHECK_U32(status_get().err, NC_AUDIO_ERR_ARG);
    mock_reset();
    {
        nc_px_audio_track_t t = mk("tone_220_500ms.wav", 0, 0, 1, 100);
        CHECK(nc_audio_mode_start(&t, 0, 80, 20) == ESP_ERR_INVALID_ARG);
        CHECK(nc_audio_mode_start(&t, 5, 80, 20) == ESP_ERR_INVALID_ARG);
        CHECK(nc_audio_mode_start(NULL, 1, 80, 20) == ESP_ERR_INVALID_ARG);
    }
    mock_reset();
    {
        nc_px_audio_track_t t = mk("tone_220_500ms.wav", 0, 0, 1, 100);
        t.base.file[0] = '\0';
        CHECK(nc_audio_mode_start(&t, 1, 80, 20) == ESP_ERR_INVALID_ARG);
        CHECK_U32(status_get().track[0].err, NC_AUDIO_ERR_ARG);
    }
    mock_reset();
    {
        nc_px_audio_track_t t = mk("tone_220_500ms.wav", 0, 0, 1, 100);
        memset(t.base.file, 'A', sizeof(t.base.file));   // 冇 NUL
        CHECK(nc_audio_mode_start(&t, 1, 80, 20) == ESP_ERR_INVALID_ARG);
        CHECK_U32(status_get().err, NC_AUDIO_ERR_ARG);
    }

    // fail closed：一軌壞 → 全部唔播，已開嘅 FILE* 要收返（fd leak 睇後面 test_fd）。
    mock_reset();
    {
        nc_px_audio_track_t ts[2];
        ts[0] = mk("tone_220_500ms.wav", 0, 0, 1, 100);
        ts[1] = mk("bad_8bit.wav", 0, 0, 0, 100);
        const esp_err_t e = nc_audio_mode_start(ts, 2, 80, 20);
        CHECK(e == ESP_ERR_NOT_SUPPORTED);
        st = status_get();
        CHECK(!st.active);
        CHECK_U32(st.n, 2);
        CHECK_U32(st.err, NC_AUDIO_ERR_BITS);
        CHECK_U32(st.track[0].state, NC_AUDIO_TRACK_EMPTY);
        CHECK_U32(st.track[1].state, NC_AUDIO_TRACK_ERROR);
        CHECK_U32(st.track[1].err, NC_AUDIO_ERR_BITS);
        CHECK_U32(g_mock.opens, 0);
        CHECK(nc_audio_mode_pump((int16_t[64]){0}, 32, 10) == 0);
    }

    // 失敗之後可以正常再 start（狀態冇卡死）。
    mock_reset();
    CHECK(start_one("tone_220_500ms.wav", 0, 0, 1, 100, 100, 20) == ESP_OK);
    CHECK(pump_all(256, NULL) == 0);
    CHECK_U32(g_mock.frames, 882);
    printf("validation/errors: OK\n");
}

// ═══════════════════════ timeline / slicing / delay ═══════════════════════
typedef struct {
    const raw_wav_t *raw;
    uint32_t start;
    uint32_t delay_samples;
    uint32_t play_samples;
    uint32_t total_samples;
    uint8_t vol;
    uint8_t limit;
} one_expect_t;

static void one_expect_fn(uint32_t i, void *ctx, int32_t *l, int32_t *r)
{
    one_expect_t *e = (one_expect_t *)ctx;
    if (i < e->delay_samples || i >= e->delay_samples + e->play_samples) {
        *l = 0;
        *r = 0;
        return;
    }
    const uint32_t p = i - e->delay_samples;
    *l = ref_limit(ref_term(raw_s(e->raw, e->start + p, 0), e->vol), e->limit);
    *r = ref_limit(ref_term(raw_s(e->raw, e->start + p, 1), e->vol), e->limit);
}

static void test_timeline(void)
{
    raw_wav_t lr, t220, pat;
    char p[1024];
    nc_audio_status_t st;

    tpath(p, sizeof(p), "tone_lr_1s.wav");
    CHECK(raw_load(p, &lr));
    tpath(p, sizeof(p), "tone_220_500ms.wav");
    CHECK(raw_load(p, &t220));
    tpath(p, sizeof(p), "pattern_100ms.wav");
    CHECK(raw_load(p, &pat));

    // ── example mode：start=4410（0.1s）、delay=2 格、frames=30、vol=80、limit=100 ──
    mock_reset();
    {
        nc_px_audio_track_t t = mk("tone_lr_1s.wav", 4410, 2, 30, 80);
        CHECK(nc_audio_mode_start(&t, 1, 100, 20) == ESP_OK);
        st = status_get();
        CHECK(st.active);
        CHECK_U32(st.state, NC_AUDIO_STATE_PENDING);
        CHECK_U32(st.n, 1);
        CHECK_U32(st.limit, 100);
        CHECK_U32(st.frame_ms, 20);
        CHECK_U32(st.samples_per_mode_frame, 882);
        CHECK_U32(st.total_mode_frames, 32);
        CHECK_U64(st.total_samples, 32u * 882u);
        CHECK_U64(st.rendered_samples, 0);
        CHECK_U32(st.track[0].state, NC_AUDIO_TRACK_DELAY);
        CHECK_U32(st.track[0].natural_frames, 44100);
        CHECK_U32(st.track[0].play_samples, 30u * 882u);
        CHECK_U32(st.track[0].play_mode_frames, 30);
        CHECK_U32(st.track[0].end_mode_frame, 32);
        CHECK_U32(st.track[0].volume, 80);
        CHECK_U32(st.sink_kind, NC_AUDIO_SINK_MOCK);
        CHECK(strcmp(st.sink_name, "mock") == 0);
        CHECK(!st.track[0].mono);
        CHECK(!st.track[0].truncated);

        CHECK(pump_all(256, NULL) == 0);
        CHECK_U32(g_mock.opens, 1);
        CHECK_U32(g_mock.closes, 1);
        CHECK_U32(g_mock.open_rate, 44100);
        CHECK_U32(g_mock.open_channels, 2);
        CHECK_U32(g_mock.frames, 28224);

        st = status_get();
        CHECK(!st.active);
        CHECK_U32(st.state, NC_AUDIO_STATE_IDLE);
        CHECK_U32(st.end_reason, NC_AUDIO_END_COMPLETE);
        CHECK_U64(st.rendered_samples, 28224);
        CHECK_U32(st.mode_frame, 32);
        CHECK_U32(st.track[0].state, NC_AUDIO_TRACK_DONE);
        CHECK_U32(st.track[0].samples_played, 26460);

        // 全條 timeline 逐 sample 對：delay 2 格靜音 → raw[4410..] × vol 80。
        int bad = 0;
        for (uint32_t i = 0; i < 28224 && !bad; i++) {
            int32_t el = 0;
            int32_t er = 0;
            if (i >= 1764u) {
                const uint32_t s = 4410u + (i - 1764u);
                el = ref_limit(ref_term(lr.pcm[2u * s], 80), 100);
                er = ref_limit(ref_term(lr.pcm[2u * s + 1u], 80), 100);
            }
            if (g_mock.pcm[2u * i] != el || g_mock.pcm[2u * i + 1u] != er) {
                fprintf(stderr,
                        "FAIL timeline example @%u: got (%d,%d) expected (%d,%d)\n",
                        i, (int)g_mock.pcm[2u * i], (int)g_mock.pcm[2u * i + 1u],
                        (int)el, (int)er);
                bad = 1;
            }
        }
        CHECK(!bad);
    }

    // ── natural EOF（frames=0）＋ start_frame=100 ＋ delay=1 ──
    mock_reset();
    {
        nc_px_audio_track_t t = mk("tone_220_500ms.wav", 100, 1, 0, 100);
        CHECK(nc_audio_mode_start(&t, 1, 100, 20) == ESP_OK);
        st = status_get();
        CHECK_U32(st.track[0].natural_frames, 22050);
        CHECK_U32(st.track[0].play_samples, 21950);
        CHECK_U32(st.track[0].play_mode_frames, 25);    // ceil(21950/882)
        CHECK_U32(st.track[0].end_mode_frame, 26);
        CHECK_U32(st.total_mode_frames, 26);
        CHECK_U64(st.total_samples, 26u * 882u);
        CHECK(pump_all(256, NULL) == 0);
        CHECK_U32(g_mock.frames, 22932);
        int bad = 0;
        for (uint32_t i = 0; i < 22932 && !bad; i++) {
            int32_t e = 0;
            if (i >= 882u && i < 882u + 21950u) {
                e = ref_limit(ref_term(raw_s(&t220, 100u + (i - 882u), 0), 100), 100);
            }
            if (g_mock.pcm[2u * i] != e || g_mock.pcm[2u * i + 1u] != e) {
                fprintf(stderr,
                        "FAIL natural EOF+delay @%u: got (%d,%d) expected %d\n",
                        i, (int)g_mock.pcm[2u * i], (int)g_mock.pcm[2u * i + 1u], (int)e);
                bad = 1;
            }
        }
        CHECK(!bad);
        CHECK_U32(status_get().end_reason, NC_AUDIO_END_COMPLETE);
    }

    // ── natural EOF 無 delay：整條 = raw（vol=100、limit=100 唔改 sample）──
    mock_reset();
    {
        one_expect_t ex = { .raw = &t220, .start = 0, .delay_samples = 0,
                            .play_samples = 22050, .total_samples = 22050,
                            .vol = 100, .limit = 100 };
        CHECK(start_one("tone_220_500ms.wav", 0, 0, 0, 100, 100, 20) == ESP_OK);
        CHECK_U32(status_get().total_mode_frames, 25);
        CHECK(pump_all(256, NULL) == 0);
        CHECK_U32(g_mock.frames, 22050);
        CHECK(compare_pcm(one_expect_fn, &ex, "natural EOF"));
    }

    // ── 截短 data fixture：natural = 實際 11025 frames（0.25s），尾格補靜音 ──
    mock_reset();
    {
        raw_wav_t tr;
        tpath(p, sizeof(p), "truncated_data_1s.wav");
        CHECK(raw_load(p, &tr));
        CHECK_U32(tr.frames, 11025);
        one_expect_t ex = { .raw = &tr, .start = 0, .delay_samples = 0,
                            .play_samples = 11025, .total_samples = 11466,
                            .vol = 100, .limit = 100 };
        CHECK(start_one("truncated_data_1s.wav", 0, 0, 0, 100, 100, 20) == ESP_OK);
        st = status_get();
        CHECK_U32(st.track[0].natural_frames, 11025);
        CHECK_U32(st.track[0].play_mode_frames, 13);    // ceil(11025/882)
        CHECK_U32(st.total_mode_frames, 13);
        CHECK_U64(st.total_samples, 13u * 882u);
        CHECK(pump_all(256, NULL) == 0);
        CHECK_U32(g_mock.frames, 11466);
        CHECK(compare_pcm(one_expect_fn, &ex, "truncated fixture natural"));
        raw_free(&tr);
    }

    // ── odd frame_ms=25：samples = floor(4*25*44100/1000)=4410；
    //    格邊界 1102／2205／3307／4410（最後一格 1103）。用 chunk=7 逼跨格。──
    mock_reset();
    {
        one_expect_t ex = { .raw = &t220, .start = 0, .delay_samples = 0,
                            .play_samples = 4410, .total_samples = 4410,
                            .vol = 100, .limit = 100 };
        CHECK_U32(nc_audio_samples_per_mode_frame(20), 882);
        CHECK_U32(nc_audio_samples_per_mode_frame(25), 1102);
        CHECK_U64(nc_audio_boundary(25, 0), 0);
        CHECK_U64(nc_audio_boundary(25, 1), 1102);
        CHECK_U64(nc_audio_boundary(25, 2), 2205);
        CHECK_U64(nc_audio_boundary(25, 3), 3307);
        CHECK_U64(nc_audio_boundary(25, 4), 4410);
        CHECK(start_one("tone_220_500ms.wav", 0, 0, 4, 100, 100, 25) == ESP_OK);
        st = status_get();
        CHECK_U32(st.total_mode_frames, 4);
        CHECK_U64(st.total_samples, 4410);
        CHECK(pump_all(7, NULL) == 0);
        CHECK_U32(g_mock.frames, 4410);
        CHECK(compare_pcm(one_expect_fn, &ex, "odd frame_ms=25"));
    }

    // ── mono upmix：L=R=mono sample；volume=100/limit=100 原樣 ──
    mock_reset();
    {
        raw_wav_t mono;
        tpath(p, sizeof(p), "mono_330_300ms.wav");
        CHECK(raw_load(p, &mono));
        CHECK_U32(mono.ch, 1);
        CHECK(start_one("mono_330_300ms.wav", 0, 0, 0, 100, 100, 20) == ESP_OK);
        st = status_get();
        CHECK(st.track[0].mono);
        CHECK_U32(st.total_mode_frames, 15);            // 13230/882 = 15
        CHECK(pump_all(256, NULL) == 0);
        CHECK_U32(g_mock.frames, 13230);
        int bad = 0;
        for (uint32_t i = 0; i < 13230 && !bad; i++) {
            const int32_t e = mono.pcm[i];
            if (g_mock.pcm[2u * i] != e || g_mock.pcm[2u * i + 1u] != e) {
                fprintf(stderr, "FAIL mono upmix @%u: got (%d,%d) expected %d\n",
                        i, (int)g_mock.pcm[2u * i], (int)g_mock.pcm[2u * i + 1u], (int)e);
                bad = 1;
            }
        }
        CHECK(!bad);

        // mono + start_frame=100 + frames=1：offset 要按 block_align=2 計。
        mock_reset();
        CHECK(start_one("mono_330_300ms.wav", 100, 0, 1, 100, 100, 20) == ESP_OK);
        CHECK(pump_all(256, NULL) == 0);
        CHECK_U32(g_mock.frames, 882);
        bad = 0;
        for (uint32_t i = 0; i < 882 && !bad; i++) {
            const int32_t e = mono.pcm[100u + i];
            if (g_mock.pcm[2u * i] != e || g_mock.pcm[2u * i + 1u] != e) {
                fprintf(stderr, "FAIL mono start_frame @%u: got (%d,%d) expected %d\n",
                        i, (int)g_mock.pcm[2u * i], (int)g_mock.pcm[2u * i + 1u], (int)e);
                bad = 1;
            }
        }
        CHECK(!bad);
        raw_free(&mono);
    }

    raw_free(&lr);
    raw_free(&t220);
    raw_free(&pat);
    printf("timeline/slicing/delay/natural/mono: OK\n");
}

// ═══════════════════════ multi-track mix + volume + limiter ═══════════════════════
typedef struct {
    const raw_wav_t *a;
    const raw_wav_t *b;
    uint32_t a_samples;
    uint32_t b_delay;
    uint32_t b_samples;
    uint32_t total;
    uint8_t va;
    uint8_t vb;
    uint8_t limit;
} mix_expect_t;

static void mix_expect_fn(uint32_t i, void *ctx, int32_t *l, int32_t *r)
{
    mix_expect_t *e = (mix_expect_t *)ctx;
    int32_t accl = 0;
    int32_t accr = 0;
    if (i < e->a_samples) {
        accl += ref_term(raw_s(e->a, i, 0), e->va);
        accr += ref_term(raw_s(e->a, i, 1), e->va);
    }
    if (i >= e->b_delay && i < e->b_delay + e->b_samples) {
        accl += ref_term(raw_s(e->b, i - e->b_delay, 0), e->vb);
        accr += ref_term(raw_s(e->b, i - e->b_delay, 1), e->vb);
    }
    *l = ref_limit(accl, e->limit);
    *r = ref_limit(accr, e->limit);
}

static void test_mix_and_limit(void)
{
    raw_wav_t lr, t220, pat;
    char p[1024];
    nc_audio_status_t st;
    tpath(p, sizeof(p), "tone_lr_1s.wav");
    CHECK(raw_load(p, &lr));
    tpath(p, sizeof(p), "tone_220_500ms.wav");
    CHECK(raw_load(p, &t220));
    tpath(p, sizeof(p), "pattern_100ms.wav");
    CHECK(raw_load(p, &pat));

    // ── 2 軌：A（delay 0、frames 10、vol 50）＋B（delay 5、frames 10、vol 25）──
    // total = 15 格 = 13230 samples；limit=100 唔會壓到（sum ≤ 10000 < lim）。
    mock_reset();
    {
        nc_px_audio_track_t ts[2];
        ts[0] = mk("tone_lr_1s.wav", 0, 0, 10, 50);
        ts[1] = mk("tone_220_500ms.wav", 0, 5, 10, 25);
        CHECK(nc_audio_mode_start(ts, 2, 100, 20) == ESP_OK);
        st = status_get();
        CHECK_U32(st.total_mode_frames, 15);
        CHECK_U64(st.total_samples, 15u * 882u);
        CHECK_U32(st.track[0].end_mode_frame, 10);
        CHECK_U32(st.track[1].end_mode_frame, 15);
        CHECK_U32(st.track[1].state, NC_AUDIO_TRACK_DELAY);
        CHECK(pump_all(256, NULL) == 0);
        CHECK_U32(g_mock.frames, 13230);
        mix_expect_t ex = { .a = &lr, .b = &t220, .a_samples = 10u * 882u,
                            .b_delay = 5u * 882u, .b_samples = 10u * 882u,
                            .total = 13230, .va = 50, .vb = 25, .limit = 100 };
        CHECK(compare_pcm(mix_expect_fn, &ex, "2-track delay/volume mix"));
        st = status_get();
        CHECK_U32(st.track[0].state, NC_AUDIO_TRACK_DONE);
        CHECK_U32(st.track[1].state, NC_AUDIO_TRACK_DONE);
        CHECK_U32(st.track[0].samples_played, 10u * 882u);
        CHECK_U32(st.track[1].samples_played, 10u * 882u);
    }

    // ── volume 50：pattern 頭 8 個樣本精確值（包括負數 arithmetic shift）──
    mock_reset();
    {
        static const int16_t exp_l[8] = { 16383, -16384, 8000, -8000, 6000, -6000, 0, 0 };
        static const int16_t exp_r[8] = { 16383, -16384, 8000, -8000, -6000, 6000, -1, 0 };
        CHECK(start_one("pattern_100ms.wav", 0, 0, 1, 50, 100, 20) == ESP_OK);
        CHECK(pump_all(256, NULL) == 0);
        CHECK_U32(g_mock.frames, 882);
        for (int j = 0; j < 8; j++) {
            CHECK_I32(g_mock.pcm[2 * j], exp_l[j]);
            CHECK_I32(g_mock.pcm[2 * j + 1], exp_r[j]);
        }
        // 882 = 110 × 8 + 2：再抽尾兩個 sample 對照 pattern。
        for (uint32_t i = 0; i < 882; i++) {
            const uint32_t k = i % 8u;
            CHECK_I32(g_mock.pcm[2u * i], ref_term(pat.pcm[2u * k], 50));
            CHECK_I32(g_mock.pcm[2u * i + 1u], ref_term(pat.pcm[2u * k + 1u], 50));
        }
    }

    // ── volume 0：仍然行完整 timeline，但全部靜音 ──
    mock_reset();
    {
        CHECK(start_one("pattern_100ms.wav", 0, 0, 2, 0, 80, 20) == ESP_OK);
        CHECK(pump_all(256, NULL) == 0);
        CHECK_U32(g_mock.frames, 1764);
        int nz = 0;
        for (uint32_t i = 0; i < 1764; i++) {
            if (g_mock.pcm[2u * i] != 0 || g_mock.pcm[2u * i + 1u] != 0) {
                nz++;
            }
        }
        CHECK_U32(nz, 0);
    }

    // ── 單軌 soft knee：limit=30（lim=9830），vol=100 ──
    mock_reset();
    {
        CHECK(start_one("pattern_100ms.wav", 0, 0, 1, 100, 30, 20) == ESP_OK);
        CHECK(pump_all(256, NULL) == 0);
        CHECK_U32(g_mock.frames, 882);
        static const int16_t exp_l[8] = { 15564, -15565, 11372, -11373, 10372, -10373, 1, 0 };
        static const int16_t exp_r[8] = { 15564, -15565, 11372, -11373, -10373, 10372, -1, 0 };
        for (int j = 0; j < 8; j++) {
            CHECK_I32(g_mock.pcm[2 * j], exp_l[j]);
            CHECK_I32(g_mock.pcm[2 * j + 1], exp_r[j]);
        }
        for (uint32_t i = 0; i < 882; i++) {
            const uint32_t k = i % 8u;
            CHECK_I32(g_mock.pcm[2u * i], ref_limit(pat.pcm[2u * k], 30));
        }
    }

    // ── 4 軌同播：vol=100、limit=80（lim=26214）；舊 formula 會 wrap，本實作 clamp ──
    mock_reset();
    {
        nc_px_audio_track_t ts[4];
        for (int i = 0; i < 4; i++) {
            ts[i] = mk("pattern_100ms.wav", 0, 0, 1, 100);
        }
        CHECK(nc_audio_mode_start(ts, 4, 80, 20) == ESP_OK);
        CHECK(pump_all(256, NULL) == 0);
        CHECK_U32(g_mock.frames, 882);
        static const int16_t exp_l[8] = { 32767, -32768, 32767, -32768, 31660, -31661, 4, 0 };
        static const int16_t exp_r[8] = { 32767, -32768, 32767, -32768, -31661, 31660, -4, 0 };
        for (int j = 0; j < 8; j++) {
            CHECK_I32(g_mock.pcm[2 * j], exp_l[j]);
            CHECK_I32(g_mock.pcm[2 * j + 1], exp_r[j]);
        }
        for (uint32_t i = 0; i < 882; i++) {
            const uint32_t k = i % 8u;
            const int32_t s = 4 * (int32_t)pat.pcm[2u * k];
            CHECK_I32(g_mock.pcm[2u * i], ref_limit(s, 80));
        }
        // 明確確認冇 s16 wrap（舊 ptr8 寫法會變成負數）。
        CHECK_I32(g_mock.pcm[0], 32767);
        CHECK_I32(g_mock.pcm[2], -32768);
    }

    // ── 2 軌、limit=100（lim=32768）：2×32767 會過 lim → knee → clamp 32767 ──
    mock_reset();
    {
        nc_px_audio_track_t ts[2];
        ts[0] = mk("pattern_100ms.wav", 0, 0, 1, 100);
        ts[1] = mk("pattern_100ms.wav", 0, 0, 1, 100);
        CHECK(nc_audio_mode_start(ts, 2, 100, 20) == ESP_OK);
        CHECK(pump_all(256, NULL) == 0);
        CHECK_U32(g_mock.frames, 882);
        for (uint32_t i = 0; i < 882; i++) {
            const uint32_t k = i % 8u;
            const int32_t s = 2 * (int32_t)pat.pcm[2u * k];
            CHECK_I32(g_mock.pcm[2u * i], ref_limit(s, 100));
        }
        CHECK_I32(g_mock.pcm[0], 32767);              // 2×32767 → clamp
        CHECK_I32(g_mock.pcm[2 * 2], 32000);          // 2×16000 = 32000 < 32768
    }

    // ── 2 軌唔同 volume（100 + 50）、limit=40：gain 先計、相加、再 limiter ──
    mock_reset();
    {
        nc_px_audio_track_t ts[2];
        ts[0] = mk("pattern_100ms.wav", 0, 0, 1, 100);
        ts[1] = mk("pattern_100ms.wav", 0, 0, 1, 50);
        CHECK(nc_audio_mode_start(ts, 2, 40, 20) == ESP_OK);
        CHECK(pump_all(256, NULL) == 0);
        CHECK_U32(g_mock.frames, 882);
        for (uint32_t i = 0; i < 882; i++) {
            const uint32_t k = i % 8u;
            const int32_t s = (int32_t)pat.pcm[2u * k] +
                              ref_term(pat.pcm[2u * k], 50);
            CHECK_I32(g_mock.pcm[2u * i], ref_limit(s, 40));
        }
        CHECK_I32(g_mock.pcm[0], 13107 + ((49150 - 13107) >> 2));   // 1.5×32767 → knee
    }

    raw_free(&lr);
    raw_free(&t220);
    raw_free(&pat);
    printf("volume/mix/soft-limit: OK\n");
}

// ═══════════════════════ mode backend state machine ═══════════════════════
static void test_backend(void)
{
    nc_audio_status_t st;
    int16_t buf[256 * 2];
    raw_wav_t t220, lr;
    char p[1024];
    tpath(p, sizeof(p), "tone_220_500ms.wav");
    CHECK(raw_load(p, &t220));
    tpath(p, sizeof(p), "tone_lr_1s.wav");
    CHECK(raw_load(p, &lr));

    // 冇 backend：明示 no_backend。
    CHECK(nc_audio_backend_unregister() == ESP_OK);
    CHECK(!nc_audio_backend_ready());
    mock_reset();
    CHECK(start_one("tone_220_500ms.wav", 0, 0, 1, 100, 80, 20) ==
          ESP_ERR_NOT_SUPPORTED);
    st = status_get();
    CHECK(!st.active);
    CHECK_U32(st.err, NC_AUDIO_ERR_NO_BACKEND);
    CHECK_U32(st.end_reason, NC_AUDIO_END_ERROR);
    CHECK_U32(g_mock.opens, 0);
    {
        nc_audio_sink_t s = make_mock_sink();
        CHECK(nc_audio_backend_register(&s) == ESP_OK);
    }
    CHECK(nc_audio_backend_ready());
    CHECK(strcmp(nc_audio_err_name(NC_AUDIO_ERR_NO_BACKEND), "no_backend") == 0);

    // start pending 再 start pending：舊 pending 直接釋放，只播新嘅。
    mock_reset();
    {
        nc_px_audio_track_t t1 = mk("tone_lr_1s.wav", 0, 0, 1, 100);
        nc_px_audio_track_t t2 = mk("tone_220_500ms.wav", 0, 0, 1, 100);
        CHECK(nc_audio_mode_start(&t1, 1, 100, 20) == ESP_OK);
        CHECK(nc_audio_mode_start(&t2, 1, 100, 20) == ESP_OK);
        st = status_get();
        CHECK_U32(st.track[0].natural_frames, 22050);
        CHECK(pump_all(256, NULL) == 0);
        CHECK_U32(g_mock.opens, 1);
        CHECK_U32(g_mock.closes, 1);
        CHECK_U32(g_mock.frames, 882);
        one_expect_t ex = { .raw = &t220, .start = 0, .delay_samples = 0,
                            .play_samples = 882, .total_samples = 882,
                            .vol = 100, .limit = 100 };
        CHECK(compare_pcm(one_expect_fn, &ex, "pending replace"));
    }

    // 播放中再 start（host 冇 wait_idle）：回 INVALID_STATE；舊 session 照播到尾。
    mock_reset();
    {
        nc_px_audio_track_t t1 = mk("tone_220_500ms.wav", 0, 0, 0, 100);
        nc_px_audio_track_t t2 = mk("tone_lr_1s.wav", 0, 0, 1, 100);
        CHECK(nc_audio_mode_start(&t1, 1, 100, 20) == ESP_OK);
        CHECK(nc_audio_mode_pump(buf, 256, 100) == 1);
        CHECK_U32(g_mock.frames, 256);
        CHECK(nc_audio_mode_start(&t2, 1, 100, 20) == ESP_ERR_INVALID_STATE);
        st = status_get();
        CHECK(st.active);
        CHECK_U32(st.track[0].natural_frames, 22050);
        CHECK(pump_all(256, NULL) == 0);
        CHECK_U32(g_mock.frames, 22050);
        CHECK_U32(g_mock.opens, 1);
        CHECK_U32(g_mock.closes, 1);
        one_expect_t ex = { .raw = &t220, .start = 0, .delay_samples = 0,
                            .play_samples = 22050, .total_samples = 22050,
                            .vol = 100, .limit = 100 };
        CHECK(compare_pcm(one_expect_fn, &ex, "busy start keeps old session"));
    }

    // stop when pending：唔開 sink、唔播；狀態 STOPPED。
    mock_reset();
    {
        CHECK(start_one("tone_220_500ms.wav", 0, 0, 0, 100, 100, 20) == ESP_OK);
        nc_audio_mode_stop();
        st = status_get();
        CHECK(!st.active);
        CHECK_U32(st.state, NC_AUDIO_STATE_IDLE);
        CHECK_U32(st.end_reason, NC_AUDIO_END_STOPPED);
        CHECK(nc_audio_mode_pump(buf, 256, 100) == 0);
        CHECK_U32(g_mock.opens, 0);
        CHECK_U32(g_mock.closes, 0);
        CHECK_U32(g_mock.frames, 0);
    }

    // stop while playing：下一個 pump 收尾；之前已寫嘅 chunk 唔會被收回。
    mock_reset();
    {
        CHECK(start_one("tone_220_500ms.wav", 0, 0, 0, 100, 100, 20) == ESP_OK);
        for (int i = 0; i < 5; i++) {
            CHECK(nc_audio_mode_pump(buf, 256, 100) == 1);
        }
        CHECK_U32(g_mock.frames, 1280);
        nc_audio_mode_stop();
        CHECK(nc_audio_mode_pump(buf, 256, 100) == 0);
        CHECK_U32(g_mock.frames, 1280);
        CHECK_U32(g_mock.opens, 1);
        CHECK_U32(g_mock.closes, 1);
        st = status_get();
        CHECK(!st.active);
        CHECK_U32(st.end_reason, NC_AUDIO_END_STOPPED);
        CHECK_U64(st.rendered_samples, 1280);
        one_expect_t ex = { .raw = &t220, .start = 0, .delay_samples = 0,
                            .play_samples = 1280, .total_samples = 1280,
                            .vol = 100, .limit = 100 };
        CHECK(compare_pcm(one_expect_fn, &ex, "stop while playing"));
    }

    // sink open 失敗：pump 回 -1；狀態 ERROR/SINK；之後可以再 start。
    mock_reset();
    g_mock.fail_open = true;
    CHECK(start_one("tone_220_500ms.wav", 0, 0, 1, 100, 100, 20) == ESP_OK);
    CHECK(nc_audio_mode_pump(buf, 256, 100) < 0);
    st = status_get();
    CHECK(!st.active);
    CHECK_U32(st.state, NC_AUDIO_STATE_IDLE);
    CHECK_U32(st.end_reason, NC_AUDIO_END_ERROR);
    CHECK_U32(st.err, NC_AUDIO_ERR_SINK);
    CHECK_U32(g_mock.opens, 1);
    CHECK_U32(g_mock.closes, 0);
    CHECK_U32(g_mock.frames, 0);

    mock_reset();
    CHECK(start_one("tone_220_500ms.wav", 0, 0, 1, 100, 100, 20) == ESP_OK);
    CHECK(pump_all(256, NULL) == 0);
    CHECK_U32(g_mock.frames, 882);

    // sink write 第 3 次失敗：前 2 個 chunk 已寫；之後 ERROR/SINK、sink close。
    mock_reset();
    g_mock.fail_write_at = 2;
    CHECK(start_one("tone_220_500ms.wav", 0, 0, 0, 100, 100, 20) == ESP_OK);
    {
        int chunks = 0;
        CHECK(pump_all(256, &chunks) < 0);
        CHECK_U32(chunks, 2);
        CHECK_U32(g_mock.writes, 2);
        CHECK_U32(g_mock.frames, 512);
        CHECK_U32(g_mock.opens, 1);
        CHECK_U32(g_mock.closes, 1);
        st = status_get();
        CHECK(!st.active);
        CHECK_U32(st.end_reason, NC_AUDIO_END_ERROR);
        CHECK_U32(st.err, NC_AUDIO_ERR_SINK);
    }

    raw_free(&t220);
    raw_free(&lr);
    printf("backend state machine: OK\n");
}

// ═══════════════════════ mode steps helper ═══════════════════════
static void test_steps(void)
{
    nc_px_audio_track_t ts[2];
    // 例：start=4410、delay=2、frames=30 → 2+30=32。
    ts[0] = mk("tone_lr_1s.wav", 4410, 2, 30, 80);
    CHECK_U32(nc_audio_mode_steps(ts, 1, 20), 32);

    // natural：tone_220_500ms 22050 frames；start=0、delay=1 → 1+ceil(22050/882)=26。
    ts[0] = mk("tone_220_500ms.wav", 0, 1, 0, 100);
    CHECK_U32(nc_audio_mode_steps(ts, 1, 20), 26);
    // start=100、delay=1 → 1+ceil(21950/882)=26（尾格 782 samples + 100 靜音）。
    ts[0] = mk("tone_220_500ms.wav", 100, 1, 0, 100);
    CHECK_U32(nc_audio_mode_steps(ts, 1, 20), 26);
    // frame_ms=25：ceil(22050 / 1102.5) = 20 → 20。
    ts[0] = mk("tone_220_500ms.wav", 0, 0, 0, 100);
    CHECK_U32(nc_audio_mode_steps(ts, 1, 25), 20);
    // missing natural 檔：略過 → 0。
    ts[0] = mk("missing_file.wav", 0, 3, 0, 100);
    CHECK_U32(nc_audio_mode_steps(ts, 1, 20), 0);
    // frames>0 唔使開檔：missing 檔都計 delay+frames。
    ts[0] = mk("missing_file.wav", 0, 3, 7, 100);
    CHECK_U32(nc_audio_mode_steps(ts, 1, 20), 10);
    // 兩軌取 max；natural 失敗唔影響另一軌。
    ts[0] = mk("missing_file.wav", 0, 0, 0, 100);
    ts[1] = mk("tone_lr_1s.wav", 4410, 2, 30, 80);
    CHECK_U32(nc_audio_mode_steps(ts, 2, 20), 32);
    // 48k natural：唔合 44.1k 契約 → 略過。
    ts[0] = mk("tone_48k_300ms.wav", 0, 0, 0, 100);
    CHECK_U32(nc_audio_mode_steps(ts, 1, 20), 0);
    // 參數坏 → 0。
    CHECK_U32(nc_audio_mode_steps(NULL, 1, 20), 0);
    CHECK_U32(nc_audio_mode_steps(ts, 0, 20), 0);
    CHECK_U32(nc_audio_mode_steps(ts, 5, 20), 0);
    CHECK_U32(nc_audio_mode_steps(ts, 1, 0), 0);
    printf("mode steps helper: OK\n");
}

// ═══════════════════════ fd leak check ═══════════════════════
#if defined(__linux__)
static int count_fds(void)
{
    DIR *d = opendir("/proc/self/fd");
    if (d == NULL) {
        return -1;
    }
    int n = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] != '.') {
            n++;
        }
    }
    (void)closedir(d);
    return n;
}
#endif

static void test_fd_leak(void)
{
#if defined(__linux__)
    mock_reset();
    const int before = count_fds();
    CHECK(before > 0);
    int16_t buf[256 * 2];
    for (int i = 0; i < 30; i++) {
        // 正常播完
        CHECK(start_one("tone_220_500ms.wav", 0, 0, 1, 100, 100, 20) == ESP_OK);
        mock_clear_capture();
        CHECK(pump_all(256, NULL) == 0);
        // pending 被 stop
        CHECK(start_one("tone_lr_1s.wav", 0, 0, 1, 100, 100, 20) == ESP_OK);
        nc_audio_mode_stop();
        CHECK(nc_audio_mode_pump(buf, 256, 100) == 0);
        // open 成功但 range fail（要收返 FILE*）
        CHECK(start_one("tone_lr_1s.wav", 4410, 0, 46, 100, 100, 20) ==
              ESP_ERR_INVALID_ARG);
        // 兩軌其中一軌壞（要收返第一軌 FILE*）
        {
            nc_px_audio_track_t ts[2];
            ts[0] = mk("tone_220_500ms.wav", 0, 0, 1, 100);
            ts[1] = mk("missing_file.wav", 0, 0, 0, 100);
            CHECK(nc_audio_mode_start(ts, 2, 80, 20) == ESP_ERR_NOT_FOUND);
        }
    }
    mock_clear_capture();
    const int after = count_fds();
    if (before != after) {
        fprintf(stderr, "FAIL fd leak: before=%d after=%d\n", before, after);
    }
    CHECK_U32(after, before);
#else
    printf("fd leak check skipped (non-Linux)\n");
#endif
    printf("fd leak: OK\n");
}

// 2027-01-02 prepare barrier：prepare 只開檔／驗證／armed，唔開 sink、唔出 sample；
// go 之後才開始 pump；未 go 就 stop 要即刻釋放（唔會有 FILE*／fd 殘留）。
static void test_prepare_go(void)
{
    int16_t buf[256 * 2];

    mock_reset();
    {
        nc_px_audio_track_t t = mk("tone_220_500ms.wav", 0, 0, 1, 100);
        CHECK(nc_audio_mode_prepare(&t, 1, 100, 20) == ESP_OK);
        nc_audio_status_t st = status_get();
        CHECK_U32(st.state, NC_AUDIO_STATE_PENDING);
        CHECK(st.active);
        CHECK_U32(nc_audio_mode_pump(buf, 256, 100), 0);   // held：唔會開 sink
        CHECK_U32(g_mock.opens, 0);
        CHECK_U32(g_mock.writes, 0);
        CHECK_U32(g_mock.frames, 0);
        CHECK(nc_audio_mode_go() == ESP_OK);
        CHECK_U32(nc_audio_mode_pump(buf, 256, 100), 1);
        CHECK_U32(g_mock.opens, 1);
        CHECK_U32(g_mock.writes, 1);
        CHECK(g_mock.frames > 0);
        CHECK(pump_all(256, NULL) == 0);
        CHECK_U32(g_mock.closes, 1);
        CHECK(nc_audio_mode_go() == ESP_ERR_INVALID_STATE);   // 已完結
    }

    // prepare 後未 go 就 stop：pending 即釋放、唔會出 sample／開 sink。
    mock_reset();
    {
        nc_px_audio_track_t t = mk("tone_lr_1s.wav", 0, 0, 1, 100);
        CHECK(nc_audio_mode_prepare(&t, 1, 100, 20) == ESP_OK);
        nc_audio_mode_stop();
        CHECK_U32(nc_audio_mode_pump(buf, 256, 100), 0);
        CHECK_U32(g_mock.opens, 0);
        CHECK_U32(g_mock.frames, 0);
        CHECK(nc_audio_mode_go() == ESP_ERR_INVALID_STATE);
        nc_audio_status_t st = status_get();
        CHECK(!st.active);
        CHECK_U32(st.state, NC_AUDIO_STATE_IDLE);
    }
    printf("prepare/go barrier: OK\n");
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: audio_test <data-dir>\n");
        return 2;
    }
    (void)snprintf(g_data, sizeof(g_data), "%s", argv[1]);

    mock_reset();
    {
        nc_audio_sink_t s = make_mock_sink();
        if (nc_audio_backend_register(&s) != ESP_OK) {
            fprintf(stderr, "register mock backend failed\n");
            return 1;
        }
    }

    test_wav();
    test_validation();
    test_timeline();
    test_mix_and_limit();
    test_backend();
    test_steps();
    test_prepare_go();
    test_fd_leak();

    (void)nc_audio_backend_unregister();
    mock_clear_capture();

    if (g_fails != 0) {
        printf("FAILED: %d/%d checks failed\n", g_fails, g_checks);
        return 1;
    }
    printf("ALL PASS (%d checks)\n", g_checks);
    return 0;
}
