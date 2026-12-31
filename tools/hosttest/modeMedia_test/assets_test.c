// assets_test — 用 example/mode-media 的生成素材驗證 mode JSON + pixel/video/audio range。
//
// 這支測試唔需要板：同一份 mode parser／pixel geometry／video frame-range／WAV header
// 規則，用真正生成嘅 .bin／.avi／.wav 行一次，確保示例素材同 mode JSON 夾。
#include "nc_px_layer.h"
#include "nc_px_layer_scan.h"
#include "nc_media.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_err.h"

static int g_fail;

static void check(bool c, const char *name)
{
    printf("  %s %s\n", c ? "PASS" : "FAIL", name);
    if (!c) {
        g_fail++;
    }
}

static char *read_all(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    const long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) {
        fclose(f);
        return NULL;
    }
    char *b = (char *)malloc((size_t)sz);
    if (b == NULL) {
        fclose(f);
        return NULL;
    }
    *n = fread(b, 1, (size_t)sz, f);
    fclose(f);
    return b;
}

static bool file_exists(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && st.st_size > 0;
}

// 讀 WAV header（RIFF/WAVE，16-bit PCM）＋ data chunk 大小；唔靠 audio module。
static bool wav_info(const char *path, uint16_t *ch, uint32_t *rate,
                     uint16_t *bits, uint32_t *frames)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return false;
    }
    unsigned char riff[12];
    if (fread(riff, 1, 12, f) != 12 || memcmp(riff, "RIFF", 4) != 0 ||
        memcmp(riff + 8, "WAVE", 4) != 0) {
        fclose(f);
        return false;
    }
    bool got_fmt = false;
    for (;;) {
        unsigned char hd[8];
        if (fread(hd, 1, 8, f) != 8) {
            break;
        }
        const uint32_t sz = (uint32_t)hd[4] | ((uint32_t)hd[5] << 8) |
                            ((uint32_t)hd[6] << 16) | ((uint32_t)hd[7] << 24);
        if (memcmp(hd, "fmt ", 4) == 0 && sz >= 16) {
            unsigned char b[16];
            if (fread(b, 1, 16, f) != 16) {
                break;
            }
            *ch = (uint16_t)(b[2] | (b[3] << 8));
            *rate = (uint32_t)b[4] | ((uint32_t)b[5] << 8) |
                    ((uint32_t)b[6] << 16) | ((uint32_t)b[7] << 24);
            *bits = (uint16_t)(b[14] | (b[15] << 8));
            got_fmt = true;
            const long pad = (long)(sz - 16) + (long)(sz & 1u);
            if (fseek(f, pad, SEEK_CUR) != 0) {
                break;
            }
        } else if (memcmp(hd, "data", 4) == 0) {
            if (!got_fmt) {
                break;
            }
            *frames = sz / ((uint32_t)(*ch) * (uint32_t)(*bits) / 8u);
            fclose(f);
            return true;
        } else {
            if (fseek(f, (long)sz + (long)(sz & 1u), SEEK_CUR) != 0) {
                break;
            }
        }
    }
    fclose(f);
    return false;
}

int main(void)
{
    printf("modeMedia_test — example/mode-media 生成素材驗證\n");
    static const char *mode_path = "example/mode-media/modes/media_demo.json";
    size_t n = 0;
    char *json = read_all(mode_path, &n);
    check(json != NULL, "讀到 example mode JSON");
    if (json == NULL) {
        return 1;
    }

    nc_px_mode_t m;
    const esp_err_t e = nc_px_mode_parse(json, n, NULL, 0, &m);
    free(json);
    check(e == ESP_OK, "example mode parse 成功");
    check(m.id == 73 && strcmp(m.name, "media_demo") == 0, "id／name 正確");
    check(m.npixel_tracks == 1 && m.nvideo_tracks == 1 && m.naudio_tracks == 1,
          "三路各一條 track");

    check(m.pixel_tracks[0].start_frame == 2 &&
          m.pixel_tracks[0].delay_frames == 0 &&
          m.pixel_tracks[0].frames == 30,
          "pixel track start/delay/frames");
    check(m.video_tracks[0].start_frame == 1 &&
          m.video_tracks[0].delay_frames == 2 &&
          m.video_tracks[0].frames == 30,
          "video track start/delay/frames");
    check(m.audio_tracks[0].base.start_frame == 4410 &&
          m.audio_tracks[0].base.delay_frames == 2 &&
          m.audio_tracks[0].base.frames == 30 &&
          m.audio_tracks[0].volume == 80 && m.audio_limit == 80,
          "audio track start/delay/frames/volume/limit");
    check(m.maxF == 32, "maxF=32");
    check(nc_px_mode_steps(&m) == 32, "mode steps = max(delay+frames, maxF) = 32");

    const uint64_t pbytes = 8192;
    uint32_t file_frames = 0, avail = 0, ff = 0;
    check(nc_px_pixel_track_geometry(pbytes, 64, 2, &file_frames, &avail) == ESP_OK &&
          file_frames == 32 && avail == 30, "pixel .bin geometry：32 格、start 2 後 30 格");
    check(nc_px_pixel_track_frame_at(&m.pixel_tracks[0], avail, 0, &ff) && ff == 2,
          "pixel mode frame 0 → file frame 2");
    check(nc_px_pixel_track_frame_at(&m.pixel_tracks[0], avail, 29, &ff) && ff == 31,
          "pixel mode frame 29 → file frame 31");
    check(!nc_px_pixel_track_frame_at(&m.pixel_tracks[0], avail, 30, &ff),
          "pixel frames=30 之後出黑");

    nc_media_entry_t ve;
    memset(&ve, 0, sizeof ve);
    check(nc_media_probe_path("example/mode-media/video/demo.avi", &ve) == 0 &&
          ve.kind == NC_MEDIA_KIND_AVI_MJPEG && ve.w == 160 && ve.h == 120 &&
          ve.fps == 10 && ve.frames == 8,
          "demo.avi probe：160×120、10 fps、8 frames");
    nc_media_frame_range_t vr;
    memset(&vr, 0, sizeof vr);
    check(nc_media_frame_range(ve.frames, ve.fps, m.video_tracks[0].start_frame,
                               m.video_tracks[0].frames, 20, &vr) == NC_MEDIA_RANGE_OK &&
          vr.start_frame == 1 && vr.frames == 6 && !vr.clamped,
          "video 30 mode 格 ×20ms @10fps → 6 source frames（start=1）");

    uint16_t ch = 0, bits = 0;
    uint32_t rate = 0, aframes = 0;
    check(wav_info("example/mode-media/audio/tone.wav", &ch, &rate, &bits, &aframes) &&
          ch == 2 && rate == 44100 && bits == 16 && aframes == 44100,
          "tone.wav：44.1kHz／16-bit／stereo／44100 sample frames");
    const uint64_t need = (uint64_t)m.audio_tracks[0].base.start_frame +
                          ((uint64_t)m.audio_tracks[0].base.frames * 20u * 44100u) / 1000u;
    check(need <= aframes, "audio start 4410 + 600ms samples 落在檔尾內");
    check(file_exists("example/mode-media/pixel/show.bin") &&
          file_exists("example/mode-media/video/demo.avi") &&
          file_exists("example/mode-media/audio/tone.wav"),
          "三個生成素材都在 example/mode-media/");

    // 2026-12-31：scan 唔可以再 fail-closed 媒體 mode；亦要接受冇 map 的 mode。
    nc_px_layer_clear();
    const esp_err_t se = nc_px_mode_scan("example/mode-media/modes");
    const nc_px_mode_tbl_t *tbl = nc_px_mode_table();
    check(se == ESP_OK && tbl != NULL && tbl->n == 1 && tbl->rejected == 0 &&
          tbl->item[0].id == 73 &&
          (tbl->item[0].npixel_tracks + tbl->item[0].nvideo_tracks +
           tbl->item[0].naudio_tracks) == 3,
          "scan 接受 media-only mode（冇 map；rejected=0）");

    printf("\n%s（%d 個失敗）\n", g_fail ? "FAILED" : "ALL PASS", g_fail);
    return g_fail ? 1 : 0;
}
