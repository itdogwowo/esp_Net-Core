// jpeg_bench — 0xF090 JPEGBENCH：用官方 esp_new_jpeg（ESP_NEW_JPEG）解 /data/jpeg_bench/*.jpg
//
// 只作量測（--tests 映像）。讀取一張 JPEG，loop reps 次：每次 fresh decoder handle
// （open → parse header → process → close），只計 jpeg_dec_process 時間；
// 輸出 RGB565_LE（同 CP-F ST7789 的顯示格式對齊）並用 FNV-1a 檢查每次 output 一樣。
//
// 為什麼用 esp_new_jpeg：2026-12-24 用家指定官方新的 decoder，唔用舊 tjpgd／nanojpeg。
// component dependency 喺 jpeg_bench/idf_component.yml（release 唔會拉到）。
//
// payload：[reps:u16 LE]（可省，預設 5, 1..64）。回覆 0xF091 JSON。

#include "sdkconfig.h"

#include <dirent.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "esp_jpeg_dec.h"
#include "esp_jpeg_version.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nc_action.h"
#include "nc_task.h"
#include "nc4.h"

#define NC4_CMD_JPEG_BENCH   0xF090
#define NC4_CMD_JPEG_RSP     0xF091
#define JPEG_BENCH_DIR       "/data/jpeg_bench"
#define JPEG_BENCH_MAX_FILES 8
#define JPEG_BENCH_MAX_REPS  64
#define JPEG_BENCH_MAX_BYTES (1024 * 1024)

static char     s_json[NC4_REPLY_JSON_MAX];
static char     s_names[JPEG_BENCH_MAX_FILES][64];
static uint32_t s_samples[JPEG_BENCH_MAX_REPS];

static uint32_t fnv1a32(const uint8_t *p, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

static int cmp_str(const void *a, const void *b)
{
    return strcmp((const char *)a, (const char *)b);
}

static int cmp_u32(const void *a, const void *b)
{
    const uint32_t x = *(const uint32_t *)a;
    const uint32_t y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

static void json_add(size_t *off, const char *fmt, ...)
{
    if (*off >= sizeof(s_json) - 1) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(s_json + *off, sizeof(s_json) - *off, fmt, ap);
    va_end(ap);
    if (n > 0) {
        *off += (size_t)n;
        if (*off > sizeof(s_json) - 1) {
            *off = sizeof(s_json) - 1;
        }
    }
}

static void bench_reply(nc4_ctx_t *ctx)
{
    if (ctx == NULL || ctx->send == NULL) {
        return;
    }
    static uint8_t frame[NC4_REPLY_FRAME_MAX];
    const size_t n = strnlen(s_json, sizeof(s_json));
    if (n > NC4_REPLY_JSON_MAX) {
        return; // 唔應該發生：build 時每個 item 都有界。
    }
    const int total = nc4_pack_into(frame, sizeof(frame), NC4_CMD_JPEG_RSP,
                                    nc4_reply_addr(ctx), (const uint8_t *)s_json, n);
    if (total > 0) {
        ctx->send(ctx->send_arg, frame, (size_t)total);
    }
}

static void on_jpeg_bench(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    int reps = 5;
    if (f->len >= 2) {
        reps = (int)((unsigned)f->data[0] | ((unsigned)f->data[1] << 8));
    }
    if (reps < 1) {
        reps = 1;
    }
    if (reps > JPEG_BENCH_MAX_REPS) {
        reps = JPEG_BENCH_MAX_REPS;
    }

    DIR *d = opendir(JPEG_BENCH_DIR);
    if (d == NULL) {
        snprintf(s_json, sizeof(s_json),
                 "{\"err\":\"opendir\",\"dir\":\"%s\"}", JPEG_BENCH_DIR);
        bench_reply(ctx);
        return;
    }
    int nf = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && nf < JPEG_BENCH_MAX_FILES) {
        const size_t l = strlen(de->d_name);
        if (l < 5 || strcasecmp(de->d_name + l - 4, ".jpg") != 0) {
            continue;
        }
        if (l >= sizeof(s_names[0])) {
            continue;
        }
        snprintf(s_names[nf], sizeof(s_names[0]), "%s", de->d_name);
        nf++;
    }
    closedir(d);
    if (nf == 0) {
        snprintf(s_json, sizeof(s_json),
                 "{\"err\":\"no_jpg\",\"dir\":\"%s\"}", JPEG_BENCH_DIR);
        bench_reply(ctx);
        return;
    }
    qsort(s_names, (size_t)nf, sizeof(s_names[0]), cmp_str);

    size_t off = 0;
    json_add(&off, "{\"dec\":\"esp_new_jpeg\",\"ver\":\"%s\",\"reps\":%d,\"items\":[",
             ESP_JPEG_VERION, reps);

    for (int i = 0; i < nf; i++) {
        char path[128];
        snprintf(path, sizeof(path), "%s/%.63s", JPEG_BENCH_DIR, s_names[i]);
        FILE *fp = fopen(path, "rb");
        if (fp == NULL) {
            json_add(&off, "%s{\"f\":\"%s\",\"err\":\"open\"}", i ? "," : "", s_names[i]);
            continue;
        }
        fseek(fp, 0, SEEK_END);
        const long fsize = ftell(fp);
        fseek(fp, 0, SEEK_SET);
        if (fsize <= 0 || fsize > JPEG_BENCH_MAX_BYTES) {
            fclose(fp);
            json_add(&off, "%s{\"f\":\"%s\",\"err\":\"size\",\"in\":%ld}",
                     i ? "," : "", s_names[i], fsize);
            continue;
        }
        uint8_t *inbuf = jpeg_calloc_align((size_t)fsize, 16);
        if (inbuf == NULL) {
            fclose(fp);
            json_add(&off, "%s{\"f\":\"%s\",\"err\":\"no_mem_in\"}", i ? "," : "", s_names[i]);
            continue;
        }
        const size_t rd = fread(inbuf, 1, (size_t)fsize, fp);
        fclose(fp);
        if (rd != (size_t)fsize) {
            jpeg_free_align(inbuf);
            json_add(&off, "%s{\"f\":\"%s\",\"err\":\"read\"}", i ? "," : "", s_names[i]);
            continue;
        }

        uint8_t *outbuf = NULL;
        int outcap = 0;
        int w = 0, h = 0, outlen = 0, got = 0, err = 0;
        uint32_t chk = 0;
        uint64_t sum_us = 0;
        uint32_t min_us = 0xFFFFFFFFu;
        bool stable = true;

        for (int r = 0; r < reps; r++) {
            jpeg_dec_config_t cfg = DEFAULT_JPEG_DEC_CONFIG();
            cfg.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
            jpeg_dec_handle_t dec = NULL;
            jpeg_error_t er = jpeg_dec_open(&cfg, &dec);
            if (er != JPEG_ERR_OK) {
                err = (int)er;
                break;
            }
            jpeg_dec_io_t io;
            memset(&io, 0, sizeof(io));
            jpeg_dec_header_info_t info;
            memset(&info, 0, sizeof(info));
            io.inbuf = inbuf;
            io.inbuf_len = (int)fsize;

            er = jpeg_dec_parse_header(dec, &io, &info);
            if (er != JPEG_ERR_OK) {
                err = (int)er;
                jpeg_dec_close(dec);
                break;
            }
            const int need = (int)info.width * (int)info.height * 2;
            if (need <= 0) {
                err = (int)JPEG_ERR_BAD_DATA;
                jpeg_dec_close(dec);
                break;
            }
            if (need > outcap) {
                if (outbuf != NULL) {
                    jpeg_free_align(outbuf);
                    outbuf = NULL;
                    outcap = 0;
                }
                outbuf = jpeg_calloc_align((size_t)need, 16);
                if (outbuf == NULL) {
                    err = (int)JPEG_ERR_NO_MEM;
                    jpeg_dec_close(dec);
                    break;
                }
                outcap = need;
            }
            w = info.width;
            h = info.height;
            outlen = need;
            io.outbuf = outbuf;
            io.out_size = need;

            const int64_t t0 = esp_timer_get_time();
            er = jpeg_dec_process(dec, &io);
            const int64_t t1 = esp_timer_get_time();
            jpeg_dec_close(dec);
            nc_task_beat();

            if (er != JPEG_ERR_OK) {
                err = (int)er;
                break;
            }
            const uint32_t dt = (uint32_t)(t1 - t0);
            s_samples[r] = dt;
            sum_us += dt;
            if (dt < min_us) {
                min_us = dt;
            }
            const uint32_t c = fnv1a32(outbuf, (size_t)need);
            if (r == 0) {
                chk = c;
            } else if (c != chk) {
                stable = false;
            }
            got++;
        }
        if (outbuf != NULL) {
            jpeg_free_align(outbuf);
        }
        jpeg_free_align(inbuf);

        if (got == 0) {
            json_add(&off, "%s{\"f\":\"%s\",\"err\":%d,\"in\":%ld}",
                     i ? "," : "", s_names[i], err, fsize);
            continue;
        }
        qsort(s_samples, (size_t)got, sizeof(s_samples[0]), cmp_u32);
        const uint32_t med_us = s_samples[got / 2];
        const uint32_t avg_us = (uint32_t)(sum_us / (uint64_t)got);
        json_add(&off,
                 "%s{\"f\":\"%s\",\"w\":%d,\"h\":%d,\"in\":%ld,\"out\":%d,\"n\":%d,"
                 "\"min\":%u,\"med\":%u,\"avg\":%u,\"fps\":%.1f,\"chk\":\"%08x\",\"stable\":%d}",
                 i ? "," : "", s_names[i], w, h, fsize, outlen, got,
                 (unsigned)min_us, (unsigned)med_us, (unsigned)avg_us,
                 med_us ? 1e6 / (double)med_us : 0.0,
                 (unsigned)chk, stable ? 1 : 0);
    }

    json_add(&off, "]}");
    bench_reply(ctx);
}

static const nc_action_t k_actions[] = {
    { NC4_CMD_JPEG_BENCH, on_jpeg_bench, "jpeg_bench" },
};

NC_ACTION_TABLE_DEF(nc_jpeg_bench_table, "jpeg_bench", k_actions);
