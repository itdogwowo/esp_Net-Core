// nc_media.h — 播放器媒體庫＋輸入 adapter（純 C；host test 可 compile）。
//
// 支援（2026-12-24 用家定案）：
//   · MJPEG AVI（RIFF/MJPG；一個 00dc chunk = 一張 JPEG）
//   · 一個 folder 內排序好的 *.jpg sequence
//   · 純 raw RGB565（+ <file>.raw.json sidecar：w/h/fps）
// 唔支援 H.264／MPEG-4／audio；AVI 唔等於 JPEG（只係 MJPG 先係）。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NC_MEDIA_MAX        32
#define NC_MEDIA_PATH_MAX   192
#define NC_MEDIA_URI_MAX    208
#define NC_MEDIA_NAME_MAX   64

typedef enum {
    NC_MEDIA_KIND_NONE = 0,
    NC_MEDIA_KIND_AVI_MJPEG,
    NC_MEDIA_KIND_JPEG_SEQ,
    NC_MEDIA_KIND_RAW_RGB565,
} nc_media_kind_t;

typedef struct {
    char     path[NC_MEDIA_PATH_MAX];   // 真實 FS path（fopen 用）
    char     uri[NC_MEDIA_URI_MAX];     // media://sd/… 或 media://flash/…
    char     name[NC_MEDIA_NAME_MAX];
    uint8_t  source;                    // 0 = SD，1 = flash (/data)
    nc_media_kind_t kind;
    uint16_t w, h;
    uint16_t fps;
    uint32_t frames;
    uint32_t bytes;
} nc_media_entry_t;

typedef struct {
    int count;
    int skipped;                       // 唔識／壞 metadata 嘅 entry 數
    nc_media_entry_t items[NC_MEDIA_MAX];
} nc_media_list_t;

const char *nc_media_kind_name(nc_media_kind_t kind);

// 掃描多個 root（roots[i] 例如 "/sd/media"、"/data/media"）。source 0/1 對應 uri 前綴。
// 會遞歸子目錄（depth 4）；folder 有 .jpg → 當一個 JPEG_SEQ entry，唔再入去。
// 順序：root 次序 → 名（case-insens sort）。
int nc_media_scan_roots(const char *const *roots, const uint8_t *sources,
                        int nroots, nc_media_list_t *out);

// 單一路徑 probe（file→avi/raw，dir→jpeg sequence）。成功回 0。
int nc_media_probe_path(const char *path, nc_media_entry_t *out);

// 由 JPEG 檔讀 SOF width/height。
int nc_media_jpeg_size(const char *path, uint16_t *w, uint16_t *h);

// ── MJPEG AVI parser（線性掃 movi；idx1 唔用；OpenDML AVIX 未支援）──
typedef struct {
    FILE    *fp;
    uint32_t w, h;
    uint32_t fps;          // strh dwRate / dwScale（取整）
    uint32_t frames;       // strh dwLength
    long     movi_start;   // 第一個 chunk offset
    long     movi_end;     // LIST 結束
    long     pos;
    char     chunk[4];     // "00dc"
    bool     ok;
} nc_media_avi_t;

int  nc_media_avi_open(nc_media_avi_t *a, const char *path);
// >0 = 一張 JPEG（len 回傳）；0 = EOF；<0 = error（-2 = buf 太細）
int  nc_media_avi_next(nc_media_avi_t *a, void *buf, size_t cap, size_t *len);
void nc_media_avi_close(nc_media_avi_t *a);

#ifdef __cplusplus
}
#endif
