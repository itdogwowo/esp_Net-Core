// media_test：nc_media 的 host test（媒體庫 scan、JPEG SOF、MJPEG AVI parser）。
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
        n++;
    }
    CHECK(n == 4);
    printf("avi frames: %d\n", n);
    nc_media_avi_close(&a);

    if (fails == 0) {
        puts("media_test ALL PASS");
        return 0;
    }
    fprintf(stderr, "media_test: %d failure(s)\n", fails);
    return 1;
}
