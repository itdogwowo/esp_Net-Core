// nc_media.c — 播放器媒體庫＋輸入 adapter（純 C，host-testable）。
//
// 真實來源：
//   /sd/media/…  （SD 卡）       → uri media://sd/…
//   /data/media/…（Flash /data） → uri media://flash/…
//   一個 folder 有多張 .jpg     → NC_MEDIA_KIND_JPEG_SEQ（frames=count；fps 由
//                                 folder/manifest.json 或 fps.json，預設 10）
//   .avi（只 MJPG/MJPEG）       → NC_MEDIA_KIND_AVI_MJPEG（RIFF 線性掃 movi）
//   .raw + .raw.json            → NC_MEDIA_KIND_RAW_RGB565（sidecar w/h/fps）
//
// 此檔唔用 ESP-IDF API：host test 可直接 cc compile。

#include "nc_media.h"

#include <ctype.h>
#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define NC_MEDIA_SCAN_DEPTH 4

static uint32_t rd32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint16_t rd16be(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] << 8 | p[1]);
}

static bool ends_with_ci(const char *s, const char *ext)
{
    const size_t n = strlen(s);
    const size_t m = strlen(ext);
    return n >= m && strcasecmp(s + n - m, ext) == 0;
}

static const char *base_name(const char *p)
{
    const char *b = strrchr(p, '/');
    return b ? b + 1 : p;
}

const char *nc_media_kind_name(nc_media_kind_t kind)
{
    switch (kind) {
    case NC_MEDIA_KIND_AVI_MJPEG: return "mjpeg_avi";
    case NC_MEDIA_KIND_JPEG_SEQ: return "jpeg_seq";
    case NC_MEDIA_KIND_RAW_RGB565: return "raw_rgb565";
    default: return "none";
    }
}

/* ── JSON sidecar 的整數字（w/h/fps/frames）：唔值得為此拉 cJSON ── */
static bool json_int(const char *s, const char *key, int *out)
{
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(s, pat);
    if (p == NULL) {
        return false;
    }
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        p++;
    }
    if (*p != ':') {
        return false;
    }
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
        p++;
    }
    char *end = NULL;
    const long v = strtol(p, &end, 10);
    if (end == p) {
        return false;
    }
    *out = (int)v;
    return true;
}

static int read_text(const char *path, char *buf, size_t cap)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return -1;
    }
    const size_t n = fread(buf, 1, cap - 1, f);
    fclose(f);
    buf[n] = '\0';
    return (int)n;
}

/* ── JPEG SOF dims ── */
int nc_media_jpeg_size(const char *path, uint16_t *w, uint16_t *h)
{
    if (path == NULL || w == NULL || h == NULL) {
        return -1;
    }
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return -1;
    }
    int c0 = fgetc(f);
    int c1 = fgetc(f);
    if (c0 != 0xFF || c1 != 0xD8) {
        fclose(f);
        return -1;
    }
    for (;;) {
        int c = fgetc(f);
        if (c == EOF) {
            break;
        }
        if (c != 0xFF) {
            continue;
        }
        int code;
        do {
            code = fgetc(f);
        } while (code == 0xFF);
        if (code == EOF) {
            break;
        }
        if (code == 0xD8 || code == 0x01 || (code >= 0xD0 && code <= 0xD7)) {
            continue;
        }
        if (code == 0xD9 || code == 0xDA) {
            break;
        }
        uint8_t lb[2];
        if (fread(lb, 1, 2, f) != 2) {
            break;
        }
        const unsigned len = rd16be(lb);
        if (len < 2) {
            break;
        }
        const bool sof = (code >= 0xC0 && code <= 0xCF) &&
                         code != 0xC4 && code != 0xC8 && code != 0xCC;
        if (sof) {
            uint8_t m[5];
            if (fread(m, 1, sizeof(m), f) == sizeof(m)) {
                *h = rd16be(m + 1);
                *w = rd16be(m + 3);
                fclose(f);
                return (*w != 0 && *h != 0) ? 0 : -1;
            }
            break;
        }
        if (fseek(f, (long)len - 2, SEEK_CUR) != 0) {
            break;
        }
    }
    fclose(f);
    return -1;
}

/* ── MJPEG AVI ── */
static int avi_seek_read(FILE *fp, long off, void *buf, size_t n)
{
    return (fseek(fp, off, SEEK_SET) == 0 && fread(buf, 1, n, fp) == n) ? 0 : -1;
}

static int avi_parse_strl(FILE *fp, long s, long e, nc_media_avi_t *a,
                          int stream_i, bool *is_video)
{
    int w = 0, h = 0;
    unsigned fps_num = 0, fps_den = 0, length = 0;
    char handler[5] = {0};

    for (long p = s; p + 8 <= e;) {
        uint8_t hd[8];
        if (avi_seek_read(fp, p, hd, sizeof(hd)) != 0) {
            return -1;
        }
        const uint32_t sz = rd32le(hd + 4);
        if (p + 8 + (long)sz > e) {
            return -1;
        }
        if (memcmp(hd, "strh", 4) == 0 && sz >= 48) {
            uint8_t b[48];
            if (avi_seek_read(fp, p + 8, b, sizeof(b)) != 0) {
                return -1;
            }
            if (memcmp(b, "vids", 4) == 0) {
                memcpy(handler, b + 4, 4);
                handler[4] = '\0';
                fps_den = rd32le(b + 20);     // dwScale
                fps_num = rd32le(b + 24);     // dwRate
                length = rd32le(b + 32);      // dwLength
                *is_video = true;
            }
        } else if (memcmp(hd, "strf", 4) == 0 && sz >= 20) {
            uint8_t b[20];
            if (avi_seek_read(fp, p + 8, b, sizeof(b)) != 0) {
                return -1;
            }
            w = (int)rd32le(b + 4);        // biWidth (positive)
            const int32_t hh = (int32_t)rd32le(b + 8);
            h = hh < 0 ? -hh : hh;
        }
        p += 8 + (long)sz + (long)(sz & 1u);
    }
    if (!*is_video) {
        return 0;
    }
    // 只支援 MJPEG（fccHandler 必須 MJPG/mjpg；其他 codec 明示唔支援）。
    if (strncasecmp(handler, "MJPG", 4) != 0 && strncasecmp(handler, "mjpg", 4) != 0) {
        return -2;
    }
    if (w <= 0 || h <= 0 || fps_num == 0 || fps_den == 0) {
        return -2;
    }
    a->w = (uint32_t)w;
    a->h = (uint32_t)h;
    a->fps = (uint32_t)((fps_num + fps_den / 2u) / fps_den);
    if (a->fps == 0) {
        a->fps = 1;
    }
    a->frames = length;
    if (stream_i < 0 || stream_i > 99) {
        return -2;
    }
    a->chunk[0] = (char)('0' + stream_i / 10);
    a->chunk[1] = (char)('0' + stream_i % 10);
    a->chunk[2] = 'd';
    a->chunk[3] = 'c';
    return 0;
}

int nc_media_avi_open(nc_media_avi_t *a, const char *path)
{
    if (a == NULL || path == NULL) {
        return -1;
    }
    memset(a, 0, sizeof(*a));
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return -1;
    }
    a->fp = fp;
    uint8_t riff[12];
    if (fread(riff, 1, 12, fp) != 12 || memcmp(riff, "RIFF", 4) != 0 ||
        memcmp(riff + 8, "AVI ", 4) != 0) {
        goto fail;
    }
    const long riff_size = (long)rd32le(riff + 4) + 8;
    if (fseek(fp, 0, SEEK_END) != 0) {
        goto fail;
    }
    const long file_size = ftell(fp);
    const long top_end = (file_size < riff_size) ? file_size : riff_size;

    long hdrl_start = -1, hdrl_end = -1;
    long movi_start = -1, movi_end = -1;
    for (long p = 12; p + 8 <= top_end;) {
        uint8_t hd[12];
        if (avi_seek_read(fp, p, hd, 8) != 0) {
            goto fail;
        }
        const uint32_t sz = rd32le(hd + 4);
        if (p + 8 + (long)sz > top_end) {
            break;
        }
        if (memcmp(hd, "LIST", 4) == 0 && sz >= 4) {
            if (avi_seek_read(fp, p + 8, hd + 8, 4) != 0) {
                goto fail;
            }
            if (memcmp(hd + 8, "hdrl", 4) == 0) {
                hdrl_start = p + 12;
                hdrl_end = p + 8 + (long)sz;
            } else if (memcmp(hd + 8, "movi", 4) == 0) {
                movi_start = p + 12;
                movi_end = p + 8 + (long)sz;
                break;
            }
        }
        p += 8 + (long)sz + (long)(sz & 1u);
    }
    if (hdrl_start < 0) {
        goto fail;
    }

    int stream_i = 0;
    int video_i = -1;
    uint32_t avih_us = 0;
    for (long p = hdrl_start; p + 8 <= hdrl_end;) {
        uint8_t hd[12];
        if (avi_seek_read(fp, p, hd, 8) != 0) {
            goto fail;
        }
        const uint32_t sz = rd32le(hd + 4);
        if (p + 8 + (long)sz > hdrl_end) {
            break;
        }
        if (memcmp(hd, "LIST", 4) == 0 && sz >= 4 &&
            avi_seek_read(fp, p + 8, hd + 8, 4) == 0 &&
            memcmp(hd + 8, "strl", 4) == 0) {
            bool is_video = false;
            const int r = avi_parse_strl(fp, p + 12, p + 8 + (long)sz, a, stream_i,
                                          &is_video);
            if (r < 0) {
                goto fail;
            }
            if (is_video && video_i < 0) {
                video_i = stream_i;
            }
            stream_i++;
        } else if (memcmp(hd, "avih", 4) == 0 && sz >= 4) {
            uint8_t b[4];
            if (avi_seek_read(fp, p + 8, b, sizeof(b)) == 0) {
                avih_us = rd32le(b);
            }
        }
        p += 8 + (long)sz + (long)(sz & 1u);
    }
    if (video_i < 0) {
        goto fail;
    }
    if (a->fps == 0 && avih_us > 0) {
        a->fps = (uint32_t)((1000000u + avih_us / 2u) / avih_us);
    }
    if (movi_start < 0) {
        goto fail;
    }
    a->movi_start = movi_start;
    a->movi_end = movi_end;
    a->pos = movi_start;
    a->ok = true;
    return 0;

fail:
    fclose(fp);
    a->fp = NULL;
    a->ok = false;
    return -1;
}

int nc_media_avi_next(nc_media_avi_t *a, void *buf, size_t cap, size_t *len)
{
    if (a == NULL || !a->ok || a->fp == NULL) {
        return -1;
    }
    while (a->pos + 8 <= a->movi_end) {
        uint8_t hd[8];
        if (avi_seek_read(a->fp, a->pos, hd, sizeof(hd)) != 0) {
            return -1;
        }
        const uint32_t sz = rd32le(hd + 4);
        const long data = a->pos + 8;
        const long next = data + (long)sz + (long)(sz & 1u);
        if (next > a->movi_end + 1) {
            return -1;
        }
        a->pos = next;
        if (memcmp(hd, a->chunk, 4) != 0) {
            continue;   // audio/其他 stream／JUNK
        }
        if (sz == 0 || sz > cap) {
            return -2;
        }
        if (avi_seek_read(a->fp, data, buf, sz) != 0) {
            return -1;
        }
        const uint8_t *bp = (const uint8_t *)buf;
        if (sz < 2 || bp[0] != 0xFF || bp[1] != 0xD8) {
            return -3;   // 唔係 JPEG（可能 codec 唔對；唔靜默）
        }
        if (len != NULL) {
            *len = sz;
        }
        return 1;
    }
    return 0;
}

int nc_media_avi_skip(nc_media_avi_t *a, uint32_t frames)
{
    if (a == NULL || !a->ok || a->fp == NULL) {
        return -1;
    }
    while (frames > 0) {
        if (a->pos + 8 > a->movi_end) {
            return -2;   // EOF：唔夠 frame 可以 skip
        }
        uint8_t hd[8];
        if (avi_seek_read(a->fp, a->pos, hd, sizeof(hd)) != 0) {
            return -1;
        }
        const uint32_t sz = rd32le(hd + 4);
        const long data = a->pos + 8;
        const long next = data + (long)sz + (long)(sz & 1u);
        if (next > a->movi_end + 1) {
            return -1;
        }
        a->pos = next;
        if (memcmp(hd, a->chunk, 4) != 0) {
            continue;   // audio／其他 stream／JUNK
        }
        if (sz == 0) {
            return -1;
        }
        frames--;
    }
    return 0;
}

void nc_media_avi_close(nc_media_avi_t *a)
{
    if (a != NULL && a->fp != NULL) {
        fclose(a->fp);
        a->fp = NULL;
    }
    if (a != NULL) {
        a->ok = false;
    }
}

/* ── JPEG sequence folder ── */
static int seq_fps(const char *dir)
{
    char p[NC_MEDIA_PATH_MAX + 32];
    char buf[512];
    static const char *const candidates[] = { "manifest.json", "fps.json" };
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        snprintf(p, sizeof(p), "%s/%s", dir, candidates[i]);
        if (read_text(p, buf, sizeof(buf)) > 0) {
            int fps;
            if (json_int(buf, "fps", &fps) && fps > 0 && fps <= 240) {
                return fps;
            }
        }
    }
    return 10;
}

static int probe_jpeg_seq(const char *dir, nc_media_entry_t *out)
{
    DIR *d = opendir(dir);
    if (d == NULL) {
        return -1;
    }
    char first[NC_MEDIA_NAME_MAX] = "";
    int count = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') {
            continue;
        }
        if (!(ends_with_ci(de->d_name, ".jpg") || ends_with_ci(de->d_name, ".jpeg"))) {
            continue;
        }
        if (strlen(de->d_name) >= NC_MEDIA_NAME_MAX) {
            continue;   // player_read_task 只讀 < NC_MEDIA_NAME_MAX 嘅名
        }
        count++;
        if (first[0] == '\0' || strcmp(de->d_name, first) < 0) {
            const size_t dl = strlen(de->d_name);
            memcpy(first, de->d_name, dl + 1);   // dl < NC_MEDIA_NAME_MAX
        }
        if (count >= NC_MEDIA_SEQ_MAX) {
            break;
        }
    }
    closedir(d);
    if (count == 0) {
        return -1;
    }
    char p[NC_MEDIA_PATH_MAX + NC_MEDIA_NAME_MAX + 4];
    snprintf(p, sizeof(p), "%s/%s", dir, first);
    uint16_t w = 0, h = 0;
    if (nc_media_jpeg_size(p, &w, &h) != 0) {
        return -1;
    }
    out->kind = NC_MEDIA_KIND_JPEG_SEQ;
    out->w = w;
    out->h = h;
    out->fps = (uint16_t)seq_fps(dir);
    out->frames = (uint32_t)count;
    return 0;
}

int nc_media_probe_path(const char *path, nc_media_entry_t *out)
{
    if (path == NULL || out == NULL) {
        return -1;
    }
    struct stat st;
    if (stat(path, &st) != 0) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    snprintf(out->path, sizeof(out->path), "%s", path);
    snprintf(out->name, sizeof(out->name), "%s", base_name(path));
    out->bytes = (uint32_t)st.st_size;

    if (S_ISDIR(st.st_mode)) {
        return probe_jpeg_seq(path, out);
    }
    if (ends_with_ci(path, ".avi")) {
        nc_media_avi_t avi;
        if (nc_media_avi_open(&avi, path) != 0) {
            return -1;
        }
        out->kind = NC_MEDIA_KIND_AVI_MJPEG;
        out->w = (uint16_t)avi.w;
        out->h = (uint16_t)avi.h;
        out->fps = (uint16_t)avi.fps;
        out->frames = avi.frames;
        nc_media_avi_close(&avi);
        return 0;
    }
    if (ends_with_ci(path, ".raw")) {
        char sp[NC_MEDIA_PATH_MAX + 16];
        char buf[512];
        snprintf(sp, sizeof(sp), "%.*s.json", (int)sizeof(sp) - 6, path);
        if (read_text(sp, buf, sizeof(buf)) <= 0) {
            return -1;
        }
        int w = 0, h = 0, fps = 0, frames = 0;
        if (!json_int(buf, "w", &w) || !json_int(buf, "h", &h) ||
            !json_int(buf, "fps", &fps) || w <= 0 || h <= 0 || fps <= 0) {
            return -1;
        }
        const uint64_t unit = (uint64_t)w * (uint64_t)h * 2u;
        if (st.st_size < (off_t)unit) {
            return -1;
        }
        if (!json_int(buf, "frames", &frames) || frames <= 0) {
            frames = (int)((uint64_t)st.st_size / unit);
        }
        out->kind = NC_MEDIA_KIND_RAW_RGB565;
        out->w = (uint16_t)w;
        out->h = (uint16_t)h;
        out->fps = (uint16_t)fps;
        out->frames = (uint32_t)frames;
        return 0;
    }
    return -1;
}

/* ── 遞歸掃兩個 root ── */
static int scan_one(const char *dir, const char *rel, uint8_t source,
                    nc_media_list_t *out, int depth)
{
    DIR *d = opendir(dir);
    if (d == NULL) {
        return 0;
    }
    nc_media_entry_t *e = malloc(sizeof(*e));
    if (e == NULL) {
        closedir(d);
        return -1;
    }
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') {
            continue;
        }
        char p[NC_MEDIA_PATH_MAX];
        char r[NC_MEDIA_URI_MAX];
        if (snprintf(p, sizeof(p), "%s/%s", dir, de->d_name) >= (int)sizeof(p)) {
            out->skipped++;
            continue;
        }
        const int nr = (rel[0] != '\0')
                           ? snprintf(r, sizeof(r), "%s/%s", rel, de->d_name)
                           : snprintf(r, sizeof(r), "%s", de->d_name);
        if (nr <= 0 || nr >= (int)sizeof(r)) {
            out->skipped++;
            continue;
        }
        struct stat st;
        if (stat(p, &st) != 0) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            if (nc_media_probe_path(p, e) == 0 && e->kind == NC_MEDIA_KIND_JPEG_SEQ) {
                /* fallthrough add below */
            } else if (depth < NC_MEDIA_SCAN_DEPTH) {
                (void)scan_one(p, r, source, out, depth + 1);
                continue;
            } else {
                continue;
            }
        } else if (nc_media_probe_path(p, e) != 0) {
            if (ends_with_ci(p, ".avi") || ends_with_ci(p, ".raw") ||
                ends_with_ci(p, ".jpg") || ends_with_ci(p, ".jpeg")) {
                out->skipped++;
            }
            continue;
        }
        if (e->kind == NC_MEDIA_KIND_NONE || e->kind == NC_MEDIA_KIND_JPEG_SEQ
            || e->kind == NC_MEDIA_KIND_AVI_MJPEG || e->kind == NC_MEDIA_KIND_RAW_RGB565) {
            if (out->count >= NC_MEDIA_MAX) {
                out->skipped++;
                continue;
            }
            e->source = source;
            const char *pref = (source == 0) ? "media://sd/" : "media://flash/";
            const size_t pl = strlen(pref);
            const size_t rl = strlen(r);
            if (pl + rl + 1 > sizeof(e->uri)) {
                out->skipped++;
                continue;
            }
            memcpy(e->uri, pref, pl);
            memcpy(e->uri + pl, r, rl + 1);
            out->items[out->count++] = *e;
        }
    }
    closedir(d);
    free(e);
    return 0;
}

static int cmp_entry(const void *a, const void *b)
{
    const nc_media_entry_t *x = (const nc_media_entry_t *)a;
    const nc_media_entry_t *y = (const nc_media_entry_t *)b;
    return strcmp(x->uri, y->uri);
}

int nc_media_scan_roots(const char *const *roots, const uint8_t *sources,
                        int nroots, nc_media_list_t *out)
{
    if (roots == NULL || sources == NULL || out == NULL || nroots <= 0) {
        return -1;
    }
    memset(out, 0, sizeof(*out));
    for (int i = 0; i < nroots; i++) {
        (void)scan_one(roots[i], "", sources[i], out, 0);
    }
    qsort(out->items, (size_t)out->count, sizeof(out->items[0]), cmp_entry);
    return 0;
}

int nc_media_frame_range(uint32_t avail_frames, uint32_t fps, uint32_t start_frame,
                         uint32_t frames_mode, uint32_t frame_ms,
                         nc_media_frame_range_t *out)
{
    if (out == NULL || fps == 0) {
        return NC_MEDIA_RANGE_ERR_ARG;
    }
    if (frames_mode > 0 && frame_ms == 0) {
        return NC_MEDIA_RANGE_ERR_ARG;
    }
    if (start_frame >= avail_frames) {
        return NC_MEDIA_RANGE_ERR_RANGE;
    }
    const uint32_t avail = avail_frames - start_frame;
    uint32_t frames = avail;
    bool clamped = false;
    if (frames_mode > 0) {
        const uint64_t dur_ms = (uint64_t)frames_mode * (uint64_t)frame_ms;
        uint64_t need;
        if (dur_ms > UINT64_MAX / (uint64_t)fps) {
            need = UINT64_MAX;
        } else {
            const uint64_t num = dur_ms * (uint64_t)fps;
            need = num / 1000u + ((num % 1000u) != 0 ? 1u : 0u);
        }
        if (need >= (uint64_t)avail) {
            frames = avail;
            clamped = (need > (uint64_t)avail);
        } else {
            frames = (uint32_t)need;
        }
    }
    out->start_frame = start_frame;
    out->frames = frames;
    out->clamped = clamped;
    return NC_MEDIA_RANGE_OK;
}
