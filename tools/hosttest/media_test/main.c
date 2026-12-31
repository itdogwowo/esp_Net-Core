// media_test：nc_media 的 host test（媒體庫 scan、JPEG SOF、MJPEG AVI parser、
// AVI frame skip、mode video track range 換算）。
#include "nc_media.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;

#define CHECK(c) do { \
    if (!(c)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
        fails++; \
    } \
} while (0)

static uint32_t fnv1a(const uint8_t *p, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

static nc_media_entry_t *find_name(nc_media_list_t *l, const char *name)
{
    for (int i = 0; i < l->count; i++) {
        if (strcmp(l->items[i].name, name) == 0) {
            return &l->items[i];
        }
    }
    return NULL;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: media_test <data-dir>\n");
        return 2;
    }
    char sd[NC_MEDIA_PATH_MAX], flash[NC_MEDIA_PATH_MAX];
    snprintf(sd, sizeof(sd), "%s/sd", argv[1]);
    snprintf(flash, sizeof(flash), "%s/flash", argv[1]);
    const char *const roots[2] = { sd, flash };
    const uint8_t sources[2] = { 0, 1 };

    nc_media_list_t l;
    CHECK(nc_media_scan_roots(roots, sources, 2, &l) == 0);
    CHECK(l.count == 3);
    printf("scan: count=%d skipped=%d\n", l.count, l.skipped);

    nc_media_entry_t *avi = find_name(&l, "clip.avi");
    CHECK(avi != NULL);
    if (avi != NULL) {
        CHECK(avi->kind == NC_MEDIA_KIND_AVI_MJPEG);
        CHECK(avi->w == 160 && avi->h == 120);
        CHECK(avi->fps == 10);
        CHECK(avi->frames == 4);
        CHECK(avi->source == 0);
        CHECK(strncmp(avi->uri, "media://sd/", 11) == 0);
    }
    nc_media_entry_t *seq = find_name(&l, "seq");
    CHECK(seq != NULL);
    if (seq != NULL) {
        CHECK(seq->kind == NC_MEDIA_KIND_JPEG_SEQ);
        CHECK(seq->w == 32 && seq->h == 24);
        CHECK(seq->fps == 12);
        CHECK(seq->frames == 3);
        CHECK(strcmp(seq->uri, "media://sd/seq") == 0);
    }
    nc_media_entry_t *raw = find_name(&l, "thing.raw");
    CHECK(raw != NULL);
    if (raw != NULL) {
        CHECK(raw->kind == NC_MEDIA_KIND_RAW_RGB565);
        CHECK(raw->w == 8 && raw->h == 4);
        CHECK(raw->fps == 12);
        CHECK(raw->frames == 1);
        CHECK(raw->source == 1);
        CHECK(strncmp(raw->uri, "media://flash/", 14) == 0);
    }

    uint16_t jw = 0, jh = 0;
    char jp[NC_MEDIA_PATH_MAX + 32];
    snprintf(jp, sizeof(jp), "%s/seq/001.jpg", sd);
    CHECK(nc_media_jpeg_size(jp, &jw, &jh) == 0);
    CHECK(jw == 32 && jh == 24);

    char ap[NC_MEDIA_PATH_MAX + 32];
    snprintf(ap, sizeof(ap), "%s/sd/clip.avi", argv[1]);
    nc_media_avi_t a;
    CHECK(nc_media_avi_open(&a, ap) == 0);
    CHECK(a.w == 160 && a.h == 120 && a.fps == 10 && a.frames == 4);
    uint8_t buf[65536];
    int n = 0;
    uint32_t fhash[4] = {0};
    for (;;) {
        size_t len = 0;
        const int r = nc_media_avi_next(&a, buf, sizeof(buf), &len);
        if (r == 0) {
            break;
        }
        CHECK(r == 1);
        if (r != 1) {
            break;
        }
        CHECK(len > 2 && buf[0] == 0xFF && buf[1] == 0xD8);
        CHECK(buf[len - 2] == 0xFF && buf[len - 1] == 0xD9);
        if (n < 4) {
            fhash[n] = fnv1a(buf, len);
        }
        n++;
    }
    CHECK(n == 4);
    printf("avi frames: %d\n", n);
    nc_media_avi_close(&a);

    // ── AVI skip（start_frame seek）：跳過嘅格要同順序讀一模一樣 ──
    {
        nc_media_avi_t sk;
        CHECK(nc_media_avi_open(&sk, ap) == 0);
        CHECK(nc_media_avi_skip(&sk, 0) == 0);       // 0 = no-op
        for (int i = 0; i < 4; i++) {
            size_t len = 0;
            const int r = nc_media_avi_next(&sk, buf, sizeof(buf), &len);
            CHECK(r == 1);
            if (r == 1) {
                CHECK(fnv1a(buf, len) == fhash[i]);
            }
        }
        {
            size_t len = 0;
            CHECK(nc_media_avi_next(&sk, buf, sizeof(buf), &len) == 0);   // EOF
        }
        nc_media_avi_close(&sk);

        CHECK(nc_media_avi_open(&sk, ap) == 0);
        CHECK(nc_media_avi_skip(&sk, 1) == 0);
        for (int i = 1; i < 4; i++) {
            size_t len = 0;
            const int r = nc_media_avi_next(&sk, buf, sizeof(buf), &len);
            CHECK(r == 1);
            if (r == 1) {
                CHECK(fnv1a(buf, len) == fhash[i]);
            }
        }
        {
            size_t len = 0;
            CHECK(nc_media_avi_next(&sk, buf, sizeof(buf), &len) == 0);
        }
        nc_media_avi_close(&sk);

        CHECK(nc_media_avi_open(&sk, ap) == 0);
        CHECK(nc_media_avi_skip(&sk, 2) == 0);
        for (int i = 2; i < 4; i++) {
            size_t len = 0;
            const int r = nc_media_avi_next(&sk, buf, sizeof(buf), &len);
            CHECK(r == 1);
            if (r == 1) {
                CHECK(fnv1a(buf, len) == fhash[i]);
            }
        }
        nc_media_avi_close(&sk);

        CHECK(nc_media_avi_open(&sk, ap) == 0);
        CHECK(nc_media_avi_skip(&sk, 3) == 0);
        {
            size_t len = 0;
            CHECK(nc_media_avi_next(&sk, buf, sizeof(buf), &len) == 1);
            CHECK(fnv1a(buf, len) == fhash[3]);
        }
        nc_media_avi_close(&sk);

        CHECK(nc_media_avi_open(&sk, ap) == 0);
        CHECK(nc_media_avi_skip(&sk, 4) == 0);       // 跳晒 4 格 = 去到 EOF，合法
        {
            size_t len = 0;
            CHECK(nc_media_avi_next(&sk, buf, sizeof(buf), &len) == 0);
        }
        nc_media_avi_close(&sk);

        CHECK(nc_media_avi_open(&sk, ap) == 0);
        CHECK(nc_media_avi_skip(&sk, 5) < 0);        // 越界：明確失敗
        nc_media_avi_close(&sk);
    }

    // ── 直接 probe path（nc_player_play_track 用嘅路徑，唔經 scan）──
    {
        nc_media_entry_t pe;
        CHECK(nc_media_probe_path(ap, &pe) == 0);
        CHECK(pe.kind == NC_MEDIA_KIND_AVI_MJPEG && pe.frames == 4 && pe.fps == 10);
        char sp[NC_MEDIA_PATH_MAX + 32];
        snprintf(sp, sizeof(sp), "%s/sd/seq", argv[1]);
        CHECK(nc_media_probe_path(sp, &pe) == 0);
        CHECK(pe.kind == NC_MEDIA_KIND_JPEG_SEQ && pe.frames == 3 && pe.fps == 12);
        char rp[NC_MEDIA_PATH_MAX + 32];
        snprintf(rp, sizeof(rp), "%s/flash/raw/thing.raw", argv[1]);
        CHECK(nc_media_probe_path(rp, &pe) == 0);
        CHECK(pe.kind == NC_MEDIA_KIND_RAW_RGB565 && pe.frames == 1 && pe.fps == 12);
        CHECK(nc_media_probe_path("/no/such/video.avi", &pe) != 0);
        CHECK(nc_media_probe_path(NULL, &pe) != 0);
        CHECK(nc_media_probe_path(ap, NULL) != 0);
    }

    // ── mode video track：mode 格 → source frame range ──
    {
        nc_media_frame_range_t r;

        // frames_mode=0：start_frame 起播到 EOF（frame_ms 唔用）
        CHECK(nc_media_frame_range(4, 10, 0, 0, 0, &r) == NC_MEDIA_RANGE_OK);
        CHECK(r.start_frame == 0 && r.frames == 4 && !r.clamped);
        CHECK(nc_media_frame_range(4, 10, 1, 0, 0, &r) == NC_MEDIA_RANGE_OK);
        CHECK(r.start_frame == 1 && r.frames == 3 && !r.clamped);
        CHECK(nc_media_frame_range(4, 10, 3, 0, 999, &r) == NC_MEDIA_RANGE_OK);
        CHECK(r.frames == 1 && !r.clamped);

        // frames_mode>0：duration_ms = frames_mode * frame_ms；
        // frames = ceil(duration_ms * fps / 1000)，clamp 到 avail-start。
        CHECK(nc_media_frame_range(4, 10, 0, 10, 50, &r) == NC_MEDIA_RANGE_OK);   // 500 ms → 5
        CHECK(r.frames == 4 && r.clamped);                                        // clamp 4
        CHECK(nc_media_frame_range(4, 10, 1, 10, 50, &r) == NC_MEDIA_RANGE_OK);   // avail 3
        CHECK(r.start_frame == 1 && r.frames == 3 && r.clamped);
        CHECK(nc_media_frame_range(4, 10, 2, 5, 40, &r) == NC_MEDIA_RANGE_OK);    // 200 ms → 2
        CHECK(r.frames == 2 && !r.clamped);                                       // == avail
        CHECK(nc_media_frame_range(4, 10, 0, 3, 100, &r) == NC_MEDIA_RANGE_OK);   // 300 ms → 3
        CHECK(r.frames == 3 && !r.clamped);
        CHECK(nc_media_frame_range(4, 10, 0, 4, 100, &r) == NC_MEDIA_RANGE_OK);   // 400 ms → 4
        CHECK(r.frames == 4 && !r.clamped);
        CHECK(nc_media_frame_range(4, 10, 0, 5, 100, &r) == NC_MEDIA_RANGE_OK);   // 500 ms → 5
        CHECK(r.frames == 4 && r.clamped);
        CHECK(nc_media_frame_range(4, 10, 0, 1, 20, &r) == NC_MEDIA_RANGE_OK);    // 20 ms → 0.2
        CHECK(r.frames == 1 && !r.clamped);                                       // ceil → 1

        // 非整除：600 ms × 24 fps = 14.4 → ceil 15（唔係 round 14）
        CHECK(nc_media_frame_range(100, 24, 0, 30, 20, &r) == NC_MEDIA_RANGE_OK);
        CHECK(r.frames == 15 && !r.clamped);
        // 整除：6000 ms × 10 fps = 60
        CHECK(nc_media_frame_range(100, 10, 0, 300, 20, &r) == NC_MEDIA_RANGE_OK);
        CHECK(r.frames == 60 && !r.clamped);
        // example mode：demo.avi 8 格 10 fps，start=1、frames=30 mode 格 × 20 ms
        // → 600 ms × 10 fps = 6 source frames（剩 7 格，唔使 clamp）
        CHECK(nc_media_frame_range(8, 10, 1, 30, 20, &r) == NC_MEDIA_RANGE_OK);
        CHECK(r.start_frame == 1 && r.frames == 6 && !r.clamped);

        // JPEG seq：3 格 12 fps
        CHECK(nc_media_frame_range(3, 12, 1, 1, 20, &r) == NC_MEDIA_RANGE_OK);
        CHECK(r.start_frame == 1 && r.frames == 1 && !r.clamped);
        CHECK(nc_media_frame_range(3, 12, 2, 20, 20, &r) == NC_MEDIA_RANGE_OK);
        CHECK(r.frames == 1 && r.clamped);
        CHECK(nc_media_frame_range(3, 12, 1, 0, 0, &r) == NC_MEDIA_RANGE_OK);
        CHECK(r.frames == 2 && !r.clamped);

        // RAW：1 格 12 fps
        CHECK(nc_media_frame_range(1, 12, 0, 0, 0, &r) == NC_MEDIA_RANGE_OK);
        CHECK(r.frames == 1 && !r.clamped);
        CHECK(nc_media_frame_range(1, 12, 0, 1, 20, &r) == NC_MEDIA_RANGE_OK);
        CHECK(r.frames == 1 && !r.clamped);

        // 無效參數／越界：明確錯誤碼，唔會靜默回 0 格
        CHECK(nc_media_frame_range(4, 10, 4, 0, 0, &r) == NC_MEDIA_RANGE_ERR_RANGE);
        CHECK(nc_media_frame_range(4, 10, 99, 0, 0, &r) == NC_MEDIA_RANGE_ERR_RANGE);
        CHECK(nc_media_frame_range(0, 10, 0, 0, 0, &r) == NC_MEDIA_RANGE_ERR_RANGE);
        CHECK(nc_media_frame_range(4, 0, 0, 0, 0, &r) == NC_MEDIA_RANGE_ERR_ARG);
        CHECK(nc_media_frame_range(4, 10, 0, 1, 0, &r) == NC_MEDIA_RANGE_ERR_ARG);
        CHECK(nc_media_frame_range(4, 10, 0, 0, 0, NULL) == NC_MEDIA_RANGE_ERR_ARG);

        // 極大數：乘法唔可以 overflow 成細數／負數；一律 clamp 到剩餘格數
        CHECK(nc_media_frame_range(4, 10, 0, 0xFFFFFFFFu, 65535u, &r) == NC_MEDIA_RANGE_OK);
        CHECK(r.frames == 4 && r.clamped);
        CHECK(nc_media_frame_range(4, 0xFFFFFFFFu, 0, 0xFFFFFFFFu, 0xFFFFFFFFu, &r) ==
              NC_MEDIA_RANGE_OK);
        CHECK(r.frames == 4 && r.clamped);
        CHECK(nc_media_frame_range(4, 0xFFFFFFFFu, 0, 1, 20, &r) == NC_MEDIA_RANGE_OK);
        CHECK(r.frames == 4 && r.clamped);
    }

    if (fails == 0) {
        puts("media_test ALL PASS");
        return 0;
    }
    fprintf(stderr, "media_test: %d failure(s)\n", fails);
    return 1;
}
