// jpeg_bench — 0xF090 JPEGBENCH：JPEG 解碼速度對比（/data/jpeg_bench/*.jpg）
//               0xF094 RAWSDBENCH：SD raw RGB565_BE 直上 TFT（跳過 decode），回覆 0xF091。
//
// 只作量測（--tests 映像）。三種 decoder：
//   decoder 0 = esp_new_jpeg 1.0.2（官方新 decoder，SIMD；ESP_NEW_JPEG）
//   decoder 1 = esp_jpeg 1.3.2（TJpgDec backend；S3 預設可能走 ROM）
//   decoder 2 = libjpeg-turbo 3.2.0~1（portable C，JCS_RGB565）
//
// payload：[reps:u16 LE]（可省，預設 5, 1..64）＋ [decoder:u8]（可省，預設 0）。
// 回覆 0xF091 JSON：每張圖 reps 次 fresh handle，全部輸出 RGB565_LE；
//   med/avg/min = 「完整 decode call」時間（見 timing），另列 c* = decode 核心；
//   chk = FNV-1a（每次 output 要一樣，stable=1）。
//
// 為什麼用 esp_new_jpeg：2026-12-24 用家指定官方新的 decoder，唔用舊 tjpgd／nanojpeg。
// component dependency 喺 jpeg_bench/idf_component.yml（release 唔會拉到）。

#include "sdkconfig.h"

#include <dirent.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "esp_task_wdt.h"
#include "esp_jpeg_dec.h"
#include "esp_jpeg_version.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/idf_additions.h"
#include "jerror.h"
#include "jpeglib.h"
#include "jpeg_decoder.h"
#include "nc_tft.h"
#include "nc_media.h"
#include "nc_player.h"
#include "esp_audio_dec.h"
#include "esp_mp3_dec.h"
#include "esp_h264_dec.h"
#include "esp_h264_dec_sw.h"
#include "esp_player.h"
#include "esp_player_advance.h"
#include "esp_video_render.h"
#include "esp_video_render_backend.h"
#include "esp_extractor_defaults.h"
#include "esp_video_dec_default.h"
#include "media_lib_adapter.h"
#include "esp_gmf_pool.h"
#include "nc_action.h"
#include "nc_task.h"
#include "nc4.h"

#define NC4_CMD_JPEG_BENCH   0xF090
#define NC4_CMD_JPEG_RSP     0xF091
#define NC4_CMD_RAWSD_BENCH  0xF094
#define NC4_CMD_RAWSD_PIPE   0xF096
#define NC4_CMD_MEDIASCAN    0xF098
#define NC4_CMD_PPLAY        0xF099
#define NC4_CMD_PSTOP        0xF09A
#define NC4_CMD_PSTATUS      0xF09B
#define NC4_CMD_H264BENCH    0xF09C
#define NC4_CMD_MP4BENCH     0xF09D
#define NC4_CMD_MP4STAGE     0xF09E
#define NC4_CMD_MP3BENCH     0xF09F
#define NC4_CMD_MIXBENCH     0xF0A0
#define NC4_CMD_DISPPIPE     0xF0A1
#define NC4_CMD_SDCOPY       0xF0A2
extern size_t nc_display_bench_json(int count, char *out, size_t cap) __attribute__((weak));
extern void nc_render_set_serial_mode(int on) __attribute__((weak));
#define JPEG_BENCH_DIR       "/data/jpeg_bench"
#define JPEG_BENCH_MAX_FILES 12
#define JPEG_BENCH_MAX_REPS  64
#define JPEG_BENCH_MAX_BYTES (1024 * 1024)
#define JPEG_BENCH_MAX_OUT   (640 * 480 * 2)

enum {
    JB_DEC_NEW = 0,
    JB_DEC_ESP_JPEG = 1,
    JB_DEC_LJT = 2,
};

static char     s_json[NC4_REPLY_JSON_MAX];
static char     s_names[JPEG_BENCH_MAX_FILES][64];
static uint32_t s_tot[JPEG_BENCH_MAX_REPS];
static uint32_t s_core[JPEG_BENCH_MAX_REPS];
static uint8_t *s_outbuf;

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

static void jb_stats(const uint32_t *src, int n, uint32_t *min, uint32_t *med, uint32_t *avg)
{
    uint32_t a[JPEG_BENCH_MAX_REPS];
    uint64_t sum = 0;
    uint32_t lo = 0xFFFFFFFFu;
    for (int i = 0; i < n; i++) {
        a[i] = src[i];
        sum += src[i];
        if (src[i] < lo) {
            lo = src[i];
        }
    }
    qsort(a, (size_t)n, sizeof(a[0]), cmp_u32);
    *min = lo;
    *med = a[n / 2];
    *avg = (uint32_t)(sum / (uint64_t)n);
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

/* ── decoder 2：libjpeg-turbo 3.x（classic libjpeg C API，JCS_RGB565） ── */
struct jb_jerr {
    struct jpeg_error_mgr pub;
    jmp_buf jb;
};

static void jb_ljt_error_exit(j_common_ptr cinfo)
{
    struct jb_jerr *e = (struct jb_jerr *)cinfo->err;
    longjmp(e->jb, 1);
}

static bool jb_ljt_once(const uint8_t *in, size_t inlen, int *ow, int *oh,
                        int *olen, uint32_t *core_us, uint32_t *tot_us, int *errcode)
{
    struct jpeg_decompress_struct cinfo;
    struct jb_jerr jerr;
    memset(&cinfo, 0, sizeof(cinfo));
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = jb_ljt_error_exit;
    *errcode = 0;

    if (setjmp(jerr.jb)) {
        jpeg_destroy_decompress(&cinfo);
        *errcode = -1;
        return false;
    }
    const int64_t t0 = esp_timer_get_time();
    jpeg_create_decompress(&cinfo);
    jpeg_mem_src(&cinfo, (unsigned char *)in, (unsigned long)inlen);
    (void)jpeg_read_header(&cinfo, TRUE);
    cinfo.out_color_space = JCS_RGB565;   // espressif libjpeg-turbo extension
    const int64_t c0 = esp_timer_get_time();
    (void)jpeg_start_decompress(&cinfo);
    const int w = (int)cinfo.output_width;
    const int h = (int)cinfo.output_height;
    if (w <= 0 || h <= 0 || (uint64_t)w * (uint64_t)h * 2u > (uint64_t)JPEG_BENCH_MAX_OUT) {
        jpeg_destroy_decompress(&cinfo);
        *errcode = -2;
        return false;
    }
    while (cinfo.output_scanline < cinfo.output_height) {
        const uint32_t y = cinfo.output_scanline;
        JSAMPROW row = s_outbuf + (size_t)y * (size_t)w * 2u;
        (void)jpeg_read_scanlines(&cinfo, &row, 1);
    }
    (void)jpeg_finish_decompress(&cinfo);
    const int64_t c1 = esp_timer_get_time();
    jpeg_destroy_decompress(&cinfo);
    const int64_t t1 = esp_timer_get_time();

    *ow = w;
    *oh = h;
    *olen = w * h * 2;
    *core_us = (uint32_t)(c1 - c0);
    *tot_us = (uint32_t)(t1 - t0);
    return true;
}

/* ── 0xF090 handler ── */
static void on_jpeg_bench(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    int reps = 5;
    int dec = JB_DEC_NEW;
    if (f->len >= 2) {
        reps = (int)((unsigned)f->data[0] | ((unsigned)f->data[1] << 8));
    }
    if (f->len >= 3) {
        dec = f->data[2];
    }
    if (reps < 1) {
        reps = 1;
    }
    if (reps > JPEG_BENCH_MAX_REPS) {
        reps = JPEG_BENCH_MAX_REPS;
    }
    if (dec < JB_DEC_NEW || dec > JB_DEC_LJT) {
        snprintf(s_json, sizeof(s_json), "{\"err\":\"decoder\"}");
        bench_reply(ctx);
        return;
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

    if (s_outbuf == NULL) {
        s_outbuf = jpeg_calloc_align(JPEG_BENCH_MAX_OUT, 16);
        if (s_outbuf == NULL) {
            snprintf(s_json, sizeof(s_json), "{\"err\":\"no_mem_out\"}");
            bench_reply(ctx);
            return;
        }
    }

    static const char *k_dec_name[] = { "esp_new_jpeg", "esp_jpeg", "libjpeg-turbo" };
    static const char *k_dec_ver[]  = { ESP_JPEG_VERION, "1.3.2", "3.2.0~1" };
    static const char *k_timing[] = {
        "tot=open+parse+process+close;core=jpeg_dec_process",
        "tot=core=esp_jpeg_decode",
        "tot=create+read_header+decode+destroy;core=start_decompress..finish",
    };
    // esp_jpeg(TJpgDec) 解 100% 雪花 q100 4:4:4 可以單次 >5 s：decode0 有 task WDT
    // （5 s，唔會喺 decoder 入面 reset）→ 量測期間暫時退訂，完先重新訂返。
    const bool wdt_subscribed = (esp_task_wdt_status(NULL) == ESP_OK);
    if (wdt_subscribed) {
        (void)esp_task_wdt_delete(NULL);
    }

    size_t off = 0;
    json_add(&off, "{\"dec\":\"%s\",\"ver\":\"%s\",\"reps\":%d,\"timing\":\"%s\",\"items\":[",
             k_dec_name[dec], k_dec_ver[dec], reps, k_timing[dec]);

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

        int got = 0, err = 0, w = 0, h = 0, outlen = 0;
        uint32_t chk = 0;
        bool stable = true;

        for (int r = 0; r < reps; r++) {
            uint32_t core_us = 0, tot_us = 0;
            int ow = 0, oh = 0, olen = 0;
            int e = 0;

            if (dec == JB_DEC_NEW) {
                jpeg_dec_config_t cfg = DEFAULT_JPEG_DEC_CONFIG();
                cfg.output_type = JPEG_PIXEL_FORMAT_RGB565_LE;
                jpeg_dec_handle_t dh = NULL;
                jpeg_dec_io_t io;
                jpeg_dec_header_info_t info;
                memset(&io, 0, sizeof(io));
                memset(&info, 0, sizeof(info));

                const int64_t t0 = esp_timer_get_time();
                jpeg_error_t je = jpeg_dec_open(&cfg, &dh);
                if (je == JPEG_ERR_OK) {
                    io.inbuf = inbuf;
                    io.inbuf_len = (int)fsize;
                    je = jpeg_dec_parse_header(dh, &io, &info);
                    if (je == JPEG_ERR_OK) {
                        ow = (int)info.width;
                        oh = (int)info.height;
                        olen = ow * oh * 2;
                        if (olen <= 0 || olen > JPEG_BENCH_MAX_OUT) {
                            je = JPEG_ERR_INVALID_PARAM;
                        } else {
                            io.outbuf = s_outbuf;
                            io.out_size = olen;
                            const int64_t c0 = esp_timer_get_time();
                            je = jpeg_dec_process(dh, &io);
                            core_us = (uint32_t)(esp_timer_get_time() - c0);
                        }
                    }
                    (void)jpeg_dec_close(dh);
                }
                tot_us = (uint32_t)(esp_timer_get_time() - t0);
                e = (int)je;
            } else if (dec == JB_DEC_ESP_JPEG) {
                esp_jpeg_image_cfg_t cfg;
                esp_jpeg_image_output_t outimg;
                memset(&cfg, 0, sizeof(cfg));
                memset(&outimg, 0, sizeof(outimg));
                cfg.indata = inbuf;
                cfg.indata_size = (uint32_t)fsize;
                cfg.out_format = JPEG_IMAGE_FORMAT_RGB565;
                cfg.out_scale = JPEG_IMAGE_SCALE_0;
                cfg.flags.swap_color_bytes = 1;   // 同 RGB565_LE 對齊
                cfg.outbuf = s_outbuf;
                cfg.outbuf_size = JPEG_BENCH_MAX_OUT;

                const int64_t t0 = esp_timer_get_time();
                const esp_err_t se = esp_jpeg_decode(&cfg, &outimg);
                tot_us = (uint32_t)(esp_timer_get_time() - t0);
                core_us = tot_us;
                if (se == ESP_OK) {
                    ow = (int)outimg.width;
                    oh = (int)outimg.height;
                    olen = (int)outimg.output_len;
                } else {
                    e = (int)se;
                }
            } else { // JB_DEC_LJT
                if (!jb_ljt_once(inbuf, (size_t)fsize, &ow, &oh, &olen,
                                 &core_us, &tot_us, &e)) {
                    e = e ? e : -1;
                }
            }

            nc_task_beat();
            if (e != 0) {
                err = e;
                break;
            }
            w = ow;
            h = oh;
            outlen = olen;
            s_tot[got] = tot_us;
            s_core[got] = core_us;
            const uint32_t c = fnv1a32(s_outbuf, (size_t)olen);
            if (got == 0) {
                chk = c;
            } else if (c != chk) {
                stable = false;
            }
            got++;
        }
        jpeg_free_align(inbuf);

        if (got == 0) {
            json_add(&off, "%s{\"f\":\"%s\",\"err\":%d,\"in\":%ld}",
                     i ? "," : "", s_names[i], err, fsize);
            continue;
        }
        uint32_t tmin, tmed, tavg, cmin, cmed, cavg;
        jb_stats(s_tot, got, &tmin, &tmed, &tavg);
        jb_stats(s_core, got, &cmin, &cmed, &cavg);
        json_add(&off,
                 "%s{\"f\":\"%s\",\"w\":%d,\"h\":%d,\"in\":%ld,\"out\":%d,\"n\":%d,"
                 "\"min\":%u,\"med\":%u,\"avg\":%u,"
                 "\"cmin\":%u,\"cmed\":%u,\"cavg\":%u,"
                 "\"fps\":%.1f,\"chk\":\"%08x\",\"stable\":%d}",
                 i ? "," : "", s_names[i], w, h, fsize, outlen, got,
                 (unsigned)tmin, (unsigned)tmed, (unsigned)tavg,
                 (unsigned)cmin, (unsigned)cmed, (unsigned)cavg,
                 tmed ? 1e6 / (double)tmed : 0.0,
                 (unsigned)chk, stable ? 1 : 0);
    }

    if (wdt_subscribed) {
        (void)esp_task_wdt_add(NULL);
    }
    json_add(&off, "]}");
    bench_reply(ctx);
}


/* ── 0xF094 RAWSDBENCH：SD 卡 raw RGB565_BE 直上 ST7789（跳過 decode） ──
 *
 * 檔案：/sd/raw_snow_320x240_rgb565be.bin（4 個 153,600 B frame，全部 random）。
 * 冇就由 /data 同名檔 copy 過去（NC4 FILE 上傳去 /data 用）。
 * payload：[frames:u16]（預設 20，1..64）。
 * 先 read-only 量 fread（FAT），再 nc_task_enable("lvgl_task",false)＋等 200 ms
 * → nc_task_stop("render_task",2000)（只有 lcd_out 一個 loop）→ 對每個 frame：
 * fread → nc_tft_submit(RGB565_BE)（單 writer）→ 量 read/submit/all；完
 * nc_task_start("render_task")＋nc_task_enable("lvgl_task",true) 還原。
 * 完之後畫面係最後一張 raw；叫一叫 reboot 回 UI。
 */
#define RAWSD_SRC   "/data/raw_snow_320x240_rgb565be.bin"
#define RAWSD_DST   "/sd/raw_snow_320x240_rgb565be.bin"
#define RAWSD_W     320
#define RAWSD_H     240
#define RAWSD_BYTES (RAWSD_W * RAWSD_H * 2)
#define RAWSD_MAX   64
#define RSD_NBUF_MAX 8

static uint32_t s_rsd_rdo_us[RAWSD_MAX];
static uint32_t s_rsd_read_us[RAWSD_MAX];
static uint32_t s_rsd_sub_us[RAWSD_MAX];
static uint32_t s_rsd_all_us[RAWSD_MAX];

static bool raw_sd_copy(void)
{
    FILE *in = fopen(RAWSD_SRC, "rb");
    if (in == NULL) {
        return false;
    }
    FILE *out = fopen(RAWSD_DST, "wb");
    if (out == NULL) {
        fclose(in);
        return false;
    }
    // 測試 build 的 static BSS 本身佔好多 internal SRAM（jpeg_bench 合共 ~17KB）；
    // 呢個 8KB copy buffer 只係 raw->SD 搬檔用，搬去 PSRAM 唔影響量測。
    uint8_t *buf = heap_caps_malloc(8192, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        fclose(in);
        fclose(out);
        return false;
    }
    size_t n;
    bool ok = true;
    while ((n = fread(buf, 1, 8192, in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) {
            ok = false;
            break;
        }
    }
    fclose(in);
    fclose(out);
    heap_caps_free(buf);
    if (!ok) {
        (void)remove(RAWSD_DST);
    }
    return ok;
}

// ── 0xF0A2 SDCOPY：8KB copy buffer internal vs PSRAM A/B ──
// raw_sd_copy 用嘅 buffer 喺 tests build 由 static .bss 搬咗去 PSRAM。呢個 test
// 同一來源（/data raw 圖）→ /sd，兩個 8KB buffer 交替做 Fread/Fwrite，量時間。
#define SDCOPY_BUF 8192
#define SDCOPY_DST "/sd/sdcopy_dst.bin"
static void on_sdcopy(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    int reps = 3;
    if (f != NULL && f->len >= 1) reps = (int)f->data[0];
    if (reps < 1) reps = 1;
    if (reps > 8) reps = 8;
    FILE *in = fopen(RAWSD_SRC, "rb");
    if (in == NULL) {
        snprintf(s_json, sizeof(s_json), "{\"err\":\"no_src\",\"path\":\"%s\"}", RAWSD_SRC);
        bench_reply(ctx);
        return;
    }
    fseek(in, 0, SEEK_END);
    const long size = ftell(in);
    fseek(in, 0, SEEK_SET);
    uint8_t *bi = heap_caps_malloc(SDCOPY_BUF, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    uint8_t *bp = heap_caps_malloc(SDCOPY_BUF, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (size <= 0 || bi == NULL || bp == NULL) {
        fclose(in);
        if (bi) heap_caps_free(bi);
        if (bp) heap_caps_free(bp);
        snprintf(s_json, sizeof(s_json), "{\"err\":\"alloc\",\"size\":%ld,\"int\":%d,\"ps\":%d}",
                 size, bi != NULL, bp != NULL);
        bench_reply(ctx);
        return;
    }
    uint32_t ius[8] = {0}, pus[8] = {0};
    bool ok = true;
    for (int r = 0; r < reps && ok; r++) {
        for (int mode = 0; mode < 2 && ok; mode++) {
            uint8_t *buf = (mode == 0) ? bi : bp;
            FILE *out = fopen(SDCOPY_DST, "wb");
            if (out == NULL) { ok = false; break; }
            fseek(in, 0, SEEK_SET);
            const int64_t t0 = esp_timer_get_time();
            size_t total = 0;
            for (;;) {
                const size_t n = fread(buf, 1, SDCOPY_BUF, in);
                if (n == 0) break;
                if (fwrite(buf, 1, n, out) != n) { ok = false; break; }
                total += n;
            }
            fclose(out);
            const int64_t t1 = esp_timer_get_time();
            if (ok && total != (size_t)size) ok = false;
            if (mode == 0) ius[r] = (uint32_t)(t1 - t0);
            else pus[r] = (uint32_t)(t1 - t0);
            nc_task_beat();
        }
    }
    fclose(in);
    heap_caps_free(bi);
    heap_caps_free(bp);
    (void)remove(SDCOPY_DST);
    size_t off = 0;
    s_json[0] = '\0';
    json_add(&off, "{\"ok\":%d,\"bytes\":%ld,\"reps\":%d,\"internal_us\":[", ok ? 1 : 0,
             size, reps);
    for (int r = 0; r < reps; r++) json_add(&off, "%s%u", r ? "," : "", (unsigned)ius[r]);
    json_add(&off, "],\"psram_us\":[");
    for (int r = 0; r < reps; r++) json_add(&off, "%s%u", r ? "," : "", (unsigned)pus[r]);
    json_add(&off, "]}");
    bench_reply(ctx);
}

static void on_rawsd(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    int frames = 20;
    if (f->len >= 2) {
        frames = (int)((unsigned)f->data[0] | ((unsigned)f->data[1] << 8));
    }
    if (frames < 1) {
        frames = 1;
    }
    if (frames > RAWSD_MAX) {
        frames = RAWSD_MAX;
    }
    if (!nc_tft_ready() || nc_tft_view_width() != RAWSD_W || nc_tft_view_height() != RAWSD_H
        || nc_tft_color_format() != NC_TFT_FMT_RGB565_BE) {
        snprintf(s_json, sizeof(s_json), "{\"err\":\"tft\",\"w\":%u,\"h\":%u,\"fmt\":%u}",
                 (unsigned)nc_tft_view_width(), (unsigned)nc_tft_view_height(),
                 (unsigned)nc_tft_color_format());
        bench_reply(ctx);
        return;
    }

    struct stat st;
    if (stat(RAWSD_DST, &st) != 0 || st.st_size < RAWSD_BYTES) {
        if (!raw_sd_copy()) {
            snprintf(s_json, sizeof(s_json), "{\"err\":\"copy\",\"src\":\"%s\"}", RAWSD_SRC);
            bench_reply(ctx);
            return;
        }
        if (stat(RAWSD_DST, &st) != 0) {
            snprintf(s_json, sizeof(s_json), "{\"err\":\"stat_sd\"}");
            bench_reply(ctx);
            return;
        }
    }
    const int nf = (int)(st.st_size / RAWSD_BYTES);
    if (nf < 1) {
        snprintf(s_json, sizeof(s_json), "{\"err\":\"small\"}");
        bench_reply(ctx);
        return;
    }
    FILE *fp = fopen(RAWSD_DST, "rb");
    if (fp == NULL) {
        snprintf(s_json, sizeof(s_json), "{\"err\":\"open_sd\"}");
        bench_reply(ctx);
        return;
    }
    uint8_t *buf = heap_caps_malloc(RAWSD_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        fclose(fp);
        snprintf(s_json, sizeof(s_json), "{\"err\":\"no_mem\"}");
        bench_reply(ctx);
        return;
    }

    const bool wdt_subscribed = (esp_task_wdt_status(NULL) == ESP_OK);
    if (wdt_subscribed) {
        (void)esp_task_wdt_delete(NULL);
    }

    int nread = 0, ndisp = 0, err = 0;
    for (int i = 0; i < frames; i++) {
        fseek(fp, (long)(i % nf) * RAWSD_BYTES, SEEK_SET);
        const int64_t t0 = esp_timer_get_time();
        const size_t n = fread(buf, 1, RAWSD_BYTES, fp);
        const int64_t t1 = esp_timer_get_time();
        nc_task_beat();
        if (n != RAWSD_BYTES) {
            err = 1;
            break;
        }
        s_rsd_rdo_us[i] = (uint32_t)(t1 - t0);
        nread++;
    }

    const uint32_t draws0 = nc_tft_draws();
    const uint32_t fail0 = nc_tft_fail();
    bool restored = false;
    esp_err_t stp = ESP_ERR_INVALID_STATE;
    if (err == 0) {
        if (nc_task_enable("lvgl_task", false) != ESP_OK) {
            err = 2;
        } else {
            vTaskDelay(pdMS_TO_TICKS(200));   // 等 lcd_out 收尾最後一張 LVGL 頁
            stp = nc_task_stop("render_task", 2000);
            if (stp != ESP_OK) {
                err = 3;
            } else {
                nc_tft_frame_t fr = {
                    .pixels = buf, .x = 0, .y = 0, .w = RAWSD_W, .h = RAWSD_H,
                    .format = NC_TFT_FMT_RGB565_BE,
                };
                for (int i = 0; i < frames; i++) {
                    fseek(fp, (long)(i % nf) * RAWSD_BYTES, SEEK_SET);
                    const int64_t t0 = esp_timer_get_time();
                    const size_t n = fread(buf, 1, RAWSD_BYTES, fp);
                    const int64_t t1 = esp_timer_get_time();
                    if (n != RAWSD_BYTES) {
                        err = 4;
                        break;
                    }
                    const esp_err_t se = nc_tft_submit(&fr);
                    const int64_t t2 = esp_timer_get_time();
                    if (se != ESP_OK) {
                        err = 5;
                        break;
                    }
                    s_rsd_read_us[i] = (uint32_t)(t1 - t0);
                    s_rsd_sub_us[i] = (uint32_t)(t2 - t1);
                    s_rsd_all_us[i] = (uint32_t)(t2 - t0);
                    ndisp++;
                    nc_task_beat();
                }
                if (nc_task_start("render_task") == ESP_OK) {
                    restored = true;
                }
            }
            (void)nc_task_enable("lvgl_task", true);
        }
    }
    if (wdt_subscribed) {
        (void)esp_task_wdt_add(NULL);
    }
    fclose(fp);
    heap_caps_free(buf);

    if (ndisp == 0) {
        snprintf(s_json, sizeof(s_json),
                 "{\"err\":%d,\"stp\":%d,\"nread\":%d,\"restored\":%d}",
                 err, (int)stp, nread, restored ? 1 : 0);
        bench_reply(ctx);
        return;
    }
    size_t off = 0;
    s_json[0] = '\0';
    uint32_t rmin, rmed, ravg, smin, smed, savg, amin, amed, aavg;
    jb_stats(s_rsd_rdo_us, nread, &rmin, &rmed, &ravg);
    jb_stats(s_rsd_sub_us, ndisp, &smin, &smed, &savg);
    jb_stats(s_rsd_all_us, ndisp, &amin, &amed, &aavg);
    json_add(&off,
             "{\"ok\":1,\"w\":%d,\"h\":%d,\"bytes\":%d,\"frames\":%d,\"src_frames\":%d,"
             "\"read_min\":%u,\"read_med\":%u,\"read_avg\":%u,\"read_fps\":%.1f,"
             "\"sub_min\":%u,\"sub_med\":%u,\"sub_avg\":%u,"
             "\"all_min\":%u,\"all_med\":%u,\"all_avg\":%u,\"fps\":%.1f,"
             "\"draws\":[%u,%u],\"fail\":[%u,%u],\"restored\":%d}",
             RAWSD_W, RAWSD_H, RAWSD_BYTES, ndisp, nf,
             (unsigned)rmin, (unsigned)rmed, (unsigned)ravg,
             rmed ? 1e6 / (double)rmed : 0.0,
             (unsigned)smin, (unsigned)smed, (unsigned)savg,
             (unsigned)amin, (unsigned)amed, (unsigned)aavg,
             amed ? 1e6 / (double)amed : 0.0,
             (unsigned)draws0, (unsigned)nc_tft_draws(),
             (unsigned)fail0, (unsigned)nc_tft_fail(),
             restored ? 1 : 0);
    bench_reply(ctx);
}


/* ── 0xF096 RAWSDPIPE：PSRAM 多 buffer 重疊 SD read 同 SPI submit ──
 *
 * payload：[frames:u16]（預設 20）＋[nbuf:u8]（預設 4，2..8）。
 * reader task（core1）由 /sd fread 入 nbuf 個 PSRAM buffer；
 * decode0 handler（core0）由 ready queue 取 buffer 做 nc_tft_submit（core1 的
 * lcd_out 已停）。同步方式：free queue（空 buffer）/ ready queue（已讀 buffer）。
 * 過程中 lvgl_task 停、render_task 停（唯一 writer）；完再開返。
 * 期望：per-frame ≈ max(read 19.8ms, submit 18.0ms)≈19.8ms → ~50fps
 *       （若 PSRAM/匯流排爭用唔嚴重）。n=1 就係序列版（唔支援，最少 2）。
 */
typedef struct {
    QueueHandle_t freeq;
    QueueHandle_t readyq;
    uint8_t      *bufs[RSD_NBUF_MAX];
    int           nbuf;
    int           frames;
    int           nf;
    uint32_t      read_us[RAWSD_MAX];
    uint32_t      seek_us[RAWSD_MAX];
    uint32_t      wait_us[RAWSD_MAX];
    uint32_t      freewait_us[RAWSD_MAX];
    uint32_t      send_us[RAWSD_MAX];
    uint32_t      first_ready_us;
    volatile int  err;
    volatile bool done;
} rsd_pipe_t;

static rsd_pipe_t s_rsd_pipe;

static void rsd_reader_task(void *arg)
{
    rsd_pipe_t *c = (rsd_pipe_t *)arg;
    FILE *fp = fopen(RAWSD_DST, "rb");
    if (fp == NULL) {
        c->err = 1;
        c->done = true;
        vTaskDelete(NULL);
        return;
    }
    for (int i = 0; i < c->frames; i++) {
        uint8_t slot = 0;
        const int64_t tf0 = esp_timer_get_time();
        if (xQueueReceive(c->freeq, &slot, portMAX_DELAY) != pdTRUE) {
            break;
        }
        const int64_t tf1 = esp_timer_get_time();
        c->freewait_us[i] = (uint32_t)(tf1 - tf0);
        const int64_t ts0 = esp_timer_get_time();
        fseek(fp, (long)(i % c->nf) * RAWSD_BYTES, SEEK_SET);
        const int64_t t0 = esp_timer_get_time();
        const size_t n = fread(c->bufs[slot], 1, RAWSD_BYTES, fp);
        const int64_t t1 = esp_timer_get_time();
        if (n != RAWSD_BYTES) {
            c->err = 2;
            break;
        }
        c->seek_us[i] = (uint32_t)(t0 - ts0);
        c->read_us[i] = (uint32_t)(t1 - t0);
        const int64_t tq0 = esp_timer_get_time();
        if (xQueueSend(c->readyq, &slot, portMAX_DELAY) != pdTRUE) {
            break;
        }
        c->send_us[i] = (uint32_t)(esp_timer_get_time() - tq0);
    }
    fclose(fp);
    c->done = true;
    vTaskDelete(NULL);
}

static void on_rawsd_pipe(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    int frames = 20;
    int nbuf = 4;
    if (f->len >= 2) {
        frames = (int)((unsigned)f->data[0] | ((unsigned)f->data[1] << 8));
    }
    if (f->len >= 3) {
        nbuf = (int)f->data[2];
    }
    if (frames < 1) frames = 1;
    if (frames > RAWSD_MAX) frames = RAWSD_MAX;
    if (nbuf < 2) nbuf = 2;
    if (nbuf > RSD_NBUF_MAX) nbuf = RSD_NBUF_MAX;
    if (!nc_tft_ready() || nc_tft_view_width() != RAWSD_W ||
        nc_tft_view_height() != RAWSD_H ||
        nc_tft_color_format() != NC_TFT_FMT_RGB565_BE) {
        snprintf(s_json, sizeof(s_json), "{\"err\":\"tft\"}");
        bench_reply(ctx);
        return;
    }
    struct stat st;
    if (stat(RAWSD_DST, &st) != 0 || st.st_size < RAWSD_BYTES) {
        if (!raw_sd_copy() || stat(RAWSD_DST, &st) != 0) {
            snprintf(s_json, sizeof(s_json), "{\"err\":\"copy\"}");
            bench_reply(ctx);
            return;
        }
    }
    const int nf = (int)(st.st_size / RAWSD_BYTES);
    if (nf < 1) {
        snprintf(s_json, sizeof(s_json), "{\"err\":\"small\"}");
        bench_reply(ctx);
        return;
    }

    rsd_pipe_t *c = &s_rsd_pipe;
    memset(c, 0, sizeof(*c));
    c->nbuf = nbuf;
    c->frames = frames;
    c->nf = nf;
    bool alloc_ok = true;
    for (int i = 0; i < nbuf; i++) {
        c->bufs[i] = heap_caps_malloc(RAWSD_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (c->bufs[i] == NULL) {
            alloc_ok = false;
            break;
        }
    }
    if (!alloc_ok) {
        for (int i = 0; i < nbuf; i++) {
            if (c->bufs[i] != NULL) heap_caps_free(c->bufs[i]);
            c->bufs[i] = NULL;
        }
        snprintf(s_json, sizeof(s_json), "{\"err\":\"no_mem\"}");
        bench_reply(ctx);
        return;
    }
    c->freeq = xQueueCreate((UBaseType_t)nbuf, sizeof(uint8_t));
    c->readyq = xQueueCreate((UBaseType_t)nbuf, sizeof(uint8_t));
    if (c->freeq == NULL || c->readyq == NULL) {
        if (c->freeq) vQueueDelete(c->freeq);
        if (c->readyq) vQueueDelete(c->readyq);
        for (int i = 0; i < nbuf; i++) heap_caps_free(c->bufs[i]);
        snprintf(s_json, sizeof(s_json), "{\"err\":\"queue\"}");
        bench_reply(ctx);
        return;
    }
    for (uint8_t i = 0; i < nbuf; i++) {
        (void)xQueueSend(c->freeq, &i, 0);
    }

    const bool wdt_subscribed = (esp_task_wdt_status(NULL) == ESP_OK);
    if (wdt_subscribed) {
        (void)esp_task_wdt_delete(NULL);
    }
    bool lvgl_off = false, render_stopped = false;
    int got = 0, err = 0;
    TaskHandle_t reader = NULL;
    int64_t t_start = 0;
    int64_t t_after_first = 0;

    if (nc_task_enable("lvgl_task", false) == ESP_OK) {
        lvgl_off = true;
    } else {
        err = 1;
    }
    if (err == 0) {
        vTaskDelay(pdMS_TO_TICKS(200));   // 等 lcd_out 收尾
        if (nc_task_stop("render_task", 2000) == ESP_OK) {
            render_stopped = true;
        } else {
            err = 2;
        }
    }
    if (err == 0) {
        if (xTaskCreatePinnedToCore(rsd_reader_task, "rsd_reader", 4096, c, 5,
                                    &reader, 1) != pdPASS) {
            err = 3;
        }
    }
    if (err == 0) {
        t_start = esp_timer_get_time();
        for (int i = 0; i < frames; i++) {
            uint8_t slot = 0;
            const int64_t tw0 = esp_timer_get_time();
            if (xQueueReceive(c->readyq, &slot, pdMS_TO_TICKS(5000)) != pdTRUE) {
                err = 4;
                break;
            }
            const int64_t tw1 = esp_timer_get_time();
            c->wait_us[i] = (uint32_t)(tw1 - tw0);
            if (i == 0) {
                t_after_first = tw1;
                c->first_ready_us = (uint32_t)(tw1 - t_start);
            }
            nc_tft_frame_t fr = {
                .pixels = c->bufs[slot], .x = 0, .y = 0, .w = RAWSD_W, .h = RAWSD_H,
                .format = NC_TFT_FMT_RGB565_BE,
            };
            const int64_t t0 = esp_timer_get_time();
            const esp_err_t se = nc_tft_submit(&fr);
            const int64_t t1 = esp_timer_get_time();
            if (se != ESP_OK) {
                err = 5;
                break;
            }
            s_rsd_sub_us[got] = (uint32_t)(t1 - t0);
            (void)xQueueSend(c->freeq, &slot, 0);
            got++;
        }
    }
    const int64_t t_end = esp_timer_get_time();
    const int64_t steady_us = (got > 1 && t_after_first > 0) ? (t_end - t_after_first) : 0;
    if (reader != NULL) {
        if (got < frames) {
            if (!c->done) {
                vTaskDelete(reader);
            }
        } else {
            for (int i = 0; i < 500 && !c->done; i++) {
                vTaskDelay(1);
            }
        }
    }
    if (render_stopped) {
        (void)nc_task_start("render_task");
    }
    if (lvgl_off) {
        (void)nc_task_enable("lvgl_task", true);
    }
    if (wdt_subscribed) {
        (void)esp_task_wdt_add(NULL);
    }
    vQueueDelete(c->freeq);
    vQueueDelete(c->readyq);
    for (int i = 0; i < nbuf; i++) {
        heap_caps_free(c->bufs[i]);
        c->bufs[i] = NULL;
    }

    if (got == 0) {
        snprintf(s_json, sizeof(s_json),
                 "{\"err\":%d,\"nbuf\":%d,\"frames\":%d,\"read_err\":%d}",
                 err, nbuf, frames, (int)c->err);
        bench_reply(ctx);
        return;
    }
    uint32_t smin, smed, savg;
    uint32_t rmin, rmed, ravg;
    uint32_t xmin, xmed, xavg;   // seek
    uint32_t wmin, wmed, wavg;   // wait (consumer xQueueReceive)
    uint32_t fwmin, fwmed, fwavg; // reader wait for free buffer
    uint32_t snmin, snmed, snavg; // reader xQueueSend(ready)
    jb_stats(s_rsd_sub_us, got, &smin, &smed, &savg);
    jb_stats(c->read_us, got, &rmin, &rmed, &ravg);
    jb_stats(c->seek_us, got, &xmin, &xmed, &xavg);
    jb_stats(c->wait_us, got, &wmin, &wmed, &wavg);
    jb_stats(c->freewait_us, got, &fwmin, &fwmed, &fwavg);
    jb_stats(c->send_us, got, &snmin, &snmed, &snavg);
    const int64_t dt = t_end - t_start;
    size_t off = 0;
    s_json[0] = '\0';
    json_add(&off,
             "{\"ok\":%d,\"kind\":\"pipe\",\"nbuf\":%d,\"frames\":%d,\"got\":%d,"
             "\"w\":%d,\"h\":%d,\"bytes\":%d,\"src_frames\":%d,"
             "\"read_min\":%u,\"read_med\":%u,\"read_avg\":%u,"
             "\"sub_min\":%u,\"sub_med\":%u,\"sub_avg\":%u,"
             "\"seek_min\":%u,\"seek_med\":%u,\"seek_avg\":%u,"
             "\"wait_min\":%u,\"wait_med\":%u,\"wait_avg\":%u,"
             "\"freewait_min\":%u,\"freewait_med\":%u,\"freewait_avg\":%u,"
             "\"send_min\":%u,\"send_med\":%u,\"send_avg\":%u,"
             "\"first_ready_us\":%u,\"steady_us\":%lld,\"steady_fps\":%.1f,"
             "\"total_us\":%lld,\"fps\":%.1f,\"read_err\":%d}",
             (err == 0 && got == frames) ? 1 : 0, nbuf, frames, got,
             RAWSD_W, RAWSD_H, RAWSD_BYTES, nf,
             (unsigned)rmin, (unsigned)rmed, (unsigned)ravg,
             (unsigned)smin, (unsigned)smed, (unsigned)savg,
             (unsigned)xmin, (unsigned)xmed, (unsigned)xavg,
             (unsigned)wmin, (unsigned)wmed, (unsigned)wavg,
             (unsigned)fwmin, (unsigned)fwmed, (unsigned)fwavg,
             (unsigned)snmin, (unsigned)snmed, (unsigned)snavg,
             (unsigned)c->first_ready_us, (long long)steady_us,
             steady_us > 0 ? (double)(got - 1) * 1e6 / (double)steady_us : 0.0,
             (long long)dt, dt > 0 ? (double)got * 1e6 / (double)dt : 0.0,
             (int)c->err);
    bench_reply(ctx);
}


/* ── 0xF098 MEDIASCAN：lab 用，量 /sd/media + /data/media 掃到的媒體列表 ── */
static void on_mediascan(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    nc_media_list_t *l = heap_caps_malloc(sizeof(*l),
                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (l == NULL) {
        snprintf(s_json, sizeof(s_json), "{\"err\":\"no_mem\"}");
        bench_reply(ctx);
        return;
    }
    static const char *const roots[] = { "/sd/media", "/data/media" };
    static const uint8_t srcs[] = { 0, 1 };
    if (nc_media_scan_roots(roots, srcs, 2, l) != 0) {
        heap_caps_free(l);
        snprintf(s_json, sizeof(s_json), "{\"err\":\"scan\"}");
        bench_reply(ctx);
        return;
    }
    size_t off = 0;
    s_json[0] = '\0';
    json_add(&off, "{\"n\":%d,\"skipped\":%d,\"items\":[", l->count, l->skipped);
    const int cap = (l->count > 8) ? 8 : l->count;
    for (int i = 0; i < cap; i++) {
        const nc_media_entry_t *e = &l->items[i];
        json_add(&off, "%s{\"u\":\"%s\",\"k\":\"%s\",\"w\":%u,\"h\":%u,\"fps\":%u,"
                 "\"frames\":%u,\"bytes\":%u}",
                 i ? "," : "", e->uri, nc_media_kind_name(e->kind),
                 (unsigned)e->w, (unsigned)e->h, (unsigned)e->fps,
                 (unsigned)e->frames, (unsigned)e->bytes);
    }
    json_add(&off, "],\"more\":%d}", l->count > cap ? 1 : 0);
    heap_caps_free(l);
    bench_reply(ctx);
}


/* ── 0xF099 PPLAY / 0xF09A PSTOP / 0xF09B PSTATUS：player_task 功能驗證 ──
 * PPLAY payload = media URI ASCII（例如 media://flash/clip.avi），fullscreen。
 * 立即回 {queued:1}；之後 poll PSTATUS 睇 busy/done/err。
 */
static void on_pplay(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    static char uri[NC_MEDIA_URI_MAX + 1];
    if (f->len == 0 || f->len >= sizeof(uri)) {
        snprintf(s_json, sizeof(s_json), "{\"err\":\"args\"}");
        bench_reply(ctx);
        return;
    }
    memcpy(uri, f->data, f->len);
    uri[f->len] = '\0';
    const esp_err_t e = nc_player_play_uri(uri, NC_PLAYER_MODE_FULLSCREEN);
    snprintf(s_json, sizeof(s_json),
             "{\"queued\":%d,\"err\":%d}", e == ESP_OK ? 1 : 0, (int)e);
    bench_reply(ctx);
}

static void on_pstop(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    (void)nc_player_stop();
    snprintf(s_json, sizeof(s_json), "{\"ok\":1}");
    bench_reply(ctx);
}

static void on_pstatus(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    (void)nc_player_status_json(s_json, sizeof(s_json));
    bench_reply(ctx);
}


/* ── 0xF09C H264BENCH：esp_h264 SW decoder decode-only（320×240 H.264 AnnexB） ──
 * payload: [reps:u16] 1..3；src /data/h264_bench/snow320_30.h264。
 * 計 total（由第一個 process 到完）／out_frames；fps = frames*1e6/total。
 */
#define H264_SRC "/data/h264_bench/snow320_30.h264"
static void on_h264bench(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    int reps = 1;
    if (f->len >= 2) reps = (int)((unsigned)f->data[0] | ((unsigned)f->data[1] << 8));
    if (reps < 1) reps = 1;
    if (reps > 3) reps = 3;

    FILE *fp = fopen(H264_SRC, "rb");
    if (fp == NULL) {
        snprintf(s_json, sizeof(s_json), "{\"err\":\"open\"}");
        bench_reply(ctx);
        return;
    }
    fseek(fp, 0, SEEK_END);
    const long fsz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (fsz <= 0) {
        fclose(fp);
        snprintf(s_json, sizeof(s_json), "{\"err\":\"size\"}");
        bench_reply(ctx);
        return;
    }
    uint8_t *buf = heap_caps_malloc((size_t)fsz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        fclose(fp);
        snprintf(s_json, sizeof(s_json), "{\"err\":\"no_mem\"}");
        bench_reply(ctx);
        return;
    }
    if (fread(buf, 1, (size_t)fsz, fp) != (size_t)fsz) {
        fclose(fp);
        heap_caps_free(buf);
        snprintf(s_json, sizeof(s_json), "{\"err\":\"read\"}");
        bench_reply(ctx);
        return;
    }
    fclose(fp);

    const bool wdt_subscribed = (esp_task_wdt_status(NULL) == ESP_OK);
    if (wdt_subscribed) {
        (void)esp_task_wdt_delete(NULL);
    }

    int out_frames = 0, calls = 0, bad = 0, er = 0;
    int64_t total_us = 0;
    for (int r = 0; r < reps && er == 0; r++) {
        esp_h264_dec_cfg_sw_t cfg = {0};
        cfg.pic_type = ESP_H264_RAW_FMT_I420;
        esp_h264_dec_handle_t dec = NULL;
        esp_h264_err_t e = esp_h264_dec_sw_new(&cfg, &dec);
        if (e != ESP_H264_ERR_OK || dec == NULL) {
            er = (int)e;
            break;
        }
        e = esp_h264_dec_open(dec);
        if (e != ESP_H264_ERR_OK) {
            (void)dec->del(dec);
            er = (int)e;
            break;
        }
        esp_h264_dec_in_frame_t in = {0};
        in.raw_data.buffer = buf;
        in.raw_data.len = (uint32_t)fsz;
        const int64_t t0 = esp_timer_get_time();
        while (in.raw_data.len > 0) {
            esp_h264_dec_out_frame_t out = {0};
            const esp_h264_err_t pe = esp_h264_dec_process(dec, &in, &out);
            calls++;
            if (pe != ESP_H264_ERR_OK) {
                bad = (int)pe;
                break;
            }
            if (out.out_size > 0) {
                out_frames++;
            }
            if (in.consume == 0) {
                bad = -999;
                break;
            }
            in.raw_data.buffer += in.consume;
            in.raw_data.len -= in.consume;
            nc_task_beat();
        }
        total_us += esp_timer_get_time() - t0;
        (void)esp_h264_dec_close(dec);
        (void)dec->del(dec);
        if (bad != 0) er = bad;
    }

    if (wdt_subscribed) {
        (void)esp_task_wdt_add(NULL);
    }
    heap_caps_free(buf);

    size_t off = 0;
    s_json[0] = '\0';
    json_add(&off,
             "{\"ok\":%d,\"reps\":%d,\"file_bytes\":%ld,\"frames\":%d,\"calls\":%d,"
             "\"total_us\":%lld,\"fps\":%.1f,\"avg_us\":%u,\"err\":%d,\"bad\":%d}",
             (er == 0 && out_frames > 0) ? 1 : 0, reps, fsz, out_frames, calls,
             (long long)total_us,
             total_us > 0 ? (double)out_frames * 1e6 / (double)total_us : 0.0,
             out_frames > 0 ? (unsigned)(total_us / out_frames) : 0u,
             er, bad);
    bench_reply(ctx);
}


/* ── 0xF09D MP4BENCH：esp_player 端到端 demo（MP4 H264 → 自定 video_render backend）──
 * 目的：量 esp_player 全套（demux→H264 decode→video_render→write_fb）喺 CP-F 嘅地板，
 * 只計 write_fb frame↑；backend 只 count（output YUV420P，唔轉 RGB、唔上 TFT）。
 * 資料來源 /data/h264_bench/snow320_30.h264.mp4 (320×240 30fps 60 frames)。
 */
typedef struct {
    esp_video_render_fb_t fb;
    SemaphoreHandle_t     lock;
    volatile uint32_t     frames;
} mp4be_t;
static mp4be_t *s_mp4be_last;

static esp_video_render_err_t mp4be_init(void *cfg, int cfg_size,
                                         esp_video_render_backend_handle_t *out)
{
    if (cfg == NULL || out == NULL || cfg_size != (int)sizeof(esp_video_render_disp_info_t)) {
        return ESP_VIDEO_RENDER_ERR_INVALID_ARG;
    }
    const esp_video_render_disp_info_t *c = (const esp_video_render_disp_info_t *)cfg;
    mp4be_t *b = calloc(1, sizeof(*b));
    if (b == NULL) return ESP_VIDEO_RENDER_ERR_NO_MEM;
    b->lock = xSemaphoreCreateMutex();
    b->fb.info.format = c->format;
    b->fb.info.width = c->width;
    b->fb.info.height = c->height;
    const uint32_t sz = (uint32_t)c->width * c->height * 3u / 2u;
    b->fb.size = sz;
    b->fb.data = heap_caps_malloc(sz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (b->lock == NULL || b->fb.data == NULL) {
        if (b->lock) vSemaphoreDelete(b->lock);
        if (b->fb.data) heap_caps_free(b->fb.data);
        free(b);
        return ESP_VIDEO_RENDER_ERR_NO_MEM;
    }
    memset(b->fb.data, 0, sz);
    s_mp4be_last = b;
    *out = (esp_video_render_backend_handle_t)b;
    return ESP_VIDEO_RENDER_ERR_OK;
}

static bool mp4be_with_gram(esp_video_render_backend_handle_t h) { (void)h; return true; }

static esp_video_render_err_t mp4be_get_info(esp_video_render_backend_handle_t h,
                                            esp_video_render_disp_info_t *info)
{
    mp4be_t *b = (mp4be_t *)h;
    if (b == NULL || info == NULL) return ESP_VIDEO_RENDER_ERR_INVALID_ARG;
    info->format = b->fb.info.format;
    info->width = b->fb.info.width;
    info->height = b->fb.info.height;
    return ESP_VIDEO_RENDER_ERR_OK;
}

static esp_video_render_err_t mp4be_get_fb(esp_video_render_backend_handle_t h,
                                          esp_video_render_fb_t *fb)
{
    mp4be_t *b = (mp4be_t *)h;
    if (b == NULL || fb == NULL) return ESP_VIDEO_RENDER_ERR_INVALID_ARG;
    *fb = b->fb;
    return ESP_VIDEO_RENDER_ERR_OK;
}

static esp_video_render_err_t mp4be_lock_fb(esp_video_render_backend_handle_t h,
                                           esp_video_render_fb_t *fb, bool lock)
{
    (void)fb;
    mp4be_t *b = (mp4be_t *)h;
    if (b == NULL) return ESP_VIDEO_RENDER_ERR_INVALID_ARG;
    if (lock) {
        (void)xSemaphoreTake(b->lock, pdMS_TO_TICKS(2000));
    } else {
        xSemaphoreGive(b->lock);
    }
    return ESP_VIDEO_RENDER_ERR_OK;
}

static uint8_t s_mp4_mode;
static int s_mp4_tcfg_rc;
static volatile int64_t s_mp4_first_us;
static volatile int64_t s_mp4_last_us;

static esp_video_render_err_t mp4be_write_fb(esp_video_render_backend_handle_t h,
                                            esp_video_render_fb_t *fb,
                                            const esp_video_render_rect_t *r,
                                            const esp_video_render_pos_t *pos)
{
    (void)r; (void)pos;
    mp4be_t *b = (mp4be_t *)h;
    if (b == NULL || fb == NULL) return ESP_VIDEO_RENDER_ERR_INVALID_ARG;
    const int64_t now = esp_timer_get_time();
    if (b->frames == 0) s_mp4_first_us = now;
    s_mp4_last_us = now;
    b->frames++;
    return ESP_VIDEO_RENDER_ERR_OK;
}

static esp_video_render_err_t mp4be_deinit(esp_video_render_backend_handle_t h)
{
    mp4be_t *b = (mp4be_t *)h;
    if (b == NULL) return ESP_VIDEO_RENDER_ERR_INVALID_ARG;
    if (b->lock) vSemaphoreDelete(b->lock);
    if (b->fb.data) heap_caps_free(b->fb.data);
    free(b);
    return ESP_VIDEO_RENDER_ERR_OK;
}

static const esp_video_render_backend_ops_t s_mp4be_ops = {
    .init = mp4be_init,
    .with_gram = mp4be_with_gram,
    .get_display_info = mp4be_get_info,
    .get_fb = mp4be_get_fb,
    .lock_fb = mp4be_lock_fb,
    .write_fb = mp4be_write_fb,
    .deinit = mp4be_deinit,
};

/* 必須放 SD：esp_player 的 GMF tasks stack_in_ext=1（PSRAM stack）；
 * 若讀 /data（flash FAT），spi_flash_disable_interrupts_caches_and_other_cpu
 * 會 assert esp_task_stack_is_sane_cache_disabled()。實測 2026-12-25。 */
#define MP4_SRC "/sd/h264_bench/snow320_30.h264.mp4"
static RTC_NOINIT_ATTR uint32_t s_mp4_stage;
static RTC_NOINIT_ATTR uint32_t s_mp4_evt;
static RTC_NOINIT_ATTR int32_t s_mp4_evtdata;
static RTC_NOINIT_ATTR uint32_t s_mp4_heap4;
static esp_player_err_t mp4_event_cb(esp_player_event_msg_t *m, void *ctx)
{
    (void)ctx;
    if (m != NULL) {
        s_mp4_evt = (uint32_t)m->event_type + 1u;
        if (m->event_type == ESP_PLAYER_EVENT_ERROR && m->data != NULL && m->data_len >= 4) {
            s_mp4_evtdata = (int32_t)(*(const uint32_t *)m->data);
        }
    }
    return ESP_PLAYER_ERR_OK;
}

static void mp4bench_impl(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    static bool s_media_ready;
    if (!s_media_ready) {
        media_lib_add_default_adapter();
        esp_extractor_register_default();
        esp_video_dec_register_default();
        s_media_ready = true;
    }

    s_mp4_stage = 0;
    s_mp4_evt = 0;
    s_mp4_evtdata = 0;
    s_mp4_heap4 = 0;
    s_mp4be_last = NULL;

    esp_gmf_pool_handle_t pool = NULL;
    esp_gmf_err_t ge = esp_gmf_pool_init(&pool);
    if (ge != ESP_GMF_ERR_OK || pool == NULL) {
        snprintf(s_json, sizeof(s_json), "{\"err\":\"pool_init\",\"rc\":%d}", (int)ge);
        bench_reply(ctx);
        return;
    }
    esp_video_render_cfg_t rcfg = { .pool = pool, .fps = 255 };
    esp_video_render_handle_t render = NULL;
    esp_video_render_err_t r = esp_video_render_create(&rcfg, &render);
    s_mp4_stage = 1;
    if (r != ESP_VIDEO_RENDER_ERR_OK) {
        snprintf(s_json, sizeof(s_json), "{\"err\":\"render_create\",\"rc\":%d}", (int)r);
        esp_gmf_pool_deinit(pool);
        bench_reply(ctx);
        return;
    }
    esp_video_render_disp_info_t di = {
        .format = ESP_VIDEO_RENDER_FORMAT_YUV420P, .width = 320, .height = 240,
    };
    esp_video_render_backend_cfg_t bc = {
        .ops = &s_mp4be_ops, .cfg = &di, .cfg_size = (int)sizeof(di),
    };
    r = esp_video_render_set_display(render, &bc);
    s_mp4_stage = 2;
    if (r != ESP_VIDEO_RENDER_ERR_OK) {
        snprintf(s_json, sizeof(s_json), "{\"err\":\"render_display\",\"rc\":%d}", (int)r);
        esp_video_render_destroy(render);
        esp_gmf_pool_deinit(pool);
        bench_reply(ctx);
        return;
    }
    esp_player_config_t pcf = { .audio_render_hd = NULL, .video_render_hd = render };
    esp_player_handle_t ph = NULL;
    esp_player_err_t pe = esp_player_init(&pcf, &ph);
    s_mp4_stage = 3;
    if (pe != ESP_PLAYER_ERR_OK) {
        snprintf(s_json, sizeof(s_json), "{\"err\":\"player_init\",\"rc\":%d}", (int)pe);
        esp_video_render_destroy(render);
        esp_gmf_pool_deinit(pool);
        bench_reply(ctx);
        return;
    }
    (void)esp_player_set_event_cb(ph, mp4_event_cb, NULL);
    s_mp4_tcfg_rc = 0;
    if (s_mp4_mode >= 1 && s_mp4_mode <= 4) {
        esp_player_task_config_t tc = {0};
        tc.extractor = (esp_gmf_task_config_t){ .stack = 5120, .prio = 5, .core = 0, .stack_in_ext = 1 };
        tc.video_decoder = (esp_gmf_task_config_t){ .stack = 5120, .prio = 5, .core = 0, .stack_in_ext = 1 };
        tc.video_render = (esp_gmf_task_config_t){ .stack = 5120, .prio = 5, .core = 1, .stack_in_ext = 1 };
        if (s_mp4_mode == 1) {              /* extractor + render 同一核，decoder 獨立 core0 */
            tc.extractor.core = 1; tc.video_decoder.core = 0; tc.video_render.core = 1;
        } else if (s_mp4_mode == 2) {       /* extractor core1；decoder + render core0 */
            tc.extractor.core = 1; tc.video_decoder.core = 0; tc.video_render.core = 0;
        } else if (s_mp4_mode == 3) {       /* decoder 獨立 core1；extractor + render core0 */
            tc.extractor.core = 0; tc.video_decoder.core = 1; tc.video_render.core = 0;
        } else {                            /* 全部 core0（baseline） */
            tc.extractor.core = 0; tc.video_decoder.core = 0; tc.video_render.core = 0;
        }
        s_mp4_tcfg_rc = (int)esp_player_set_task_config(ph, &tc);
    }
    esp_player_data_src_t src = ESP_PLAYER_DATA_SRC("file://" MP4_SRC, ESP_PLAYER_MASK_VIDEO);
    src.sync_mode = ESP_PLAYER_SYNC_MODE_NONE;
    pe = esp_player_set_data_src(ph, &src);
    s_mp4_stage = 4;
    if (pe != ESP_PLAYER_ERR_OK) {
        snprintf(s_json, sizeof(s_json), "{\"err\":\"src\",\"rc\":%d}", (int)pe);
        (void)esp_player_deinit(ph);
        esp_video_render_destroy(render);
        esp_gmf_pool_deinit(pool);
        bench_reply(ctx);
        return;
    }

    bool lvgl_off = false, render_stopped = false;
    if (nc_task_enable("lvgl_task", false) == ESP_OK) {
        lvgl_off = true;
        vTaskDelay(pdMS_TO_TICKS(200));
        if (nc_task_stop("render_task", 2000) == ESP_OK) {
            render_stopped = true;
        }
    }
    s_mp4_heap4 = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const bool wdt_subscribed = (esp_task_wdt_status(NULL) == ESP_OK);
    if (wdt_subscribed) (void)esp_task_wdt_delete(NULL);
    s_mp4_first_us = 0;
    s_mp4_last_us = 0;
    s_mp4_stage = 5;
    const int64_t t0 = esp_timer_get_time();
    pe = esp_player_run_to_end(ph);
    s_mp4_stage = 6;
    const int64_t total = esp_timer_get_time() - t0;
    if (wdt_subscribed) (void)esp_task_wdt_add(NULL);
    if (render_stopped) (void)nc_task_start("render_task");
    if (lvgl_off) (void)nc_task_enable("lvgl_task", true);

    const uint32_t nframes = (s_mp4be_last != NULL) ? s_mp4be_last->frames : 0;
    const int64_t first_us = (s_mp4_first_us > 0) ? s_mp4_first_us - t0 : 0;
    const int64_t steady_us = (s_mp4_first_us > 0 && s_mp4_last_us >= s_mp4_first_us)
                                  ? s_mp4_last_us - s_mp4_first_us : 0;
    const double steady_fps = (nframes > 1 && steady_us > 0)
                                  ? (double)(nframes - 1) * 1e6 / (double)steady_us : 0.0;
    s_mp4_stage = 7;
    (void)esp_player_deinit(ph);
    s_mp4_stage = 8;
    esp_video_render_destroy(render);
    s_mp4_stage = 9;
    (void)esp_gmf_pool_deinit(pool);
    s_mp4_stage = 10;

    snprintf(s_json, sizeof(s_json),
             "{\"ok\":%d,\"err\":%d,\"frames\":%u,\"total_us\":%lld,"
             "\"fps\":%.1f,\"avg_us\":%u,\"first_us\":%lld,\"steady_us\":%lld,"
             "\"steady_fps\":%.1f,\"mode\":%u,\"tcfg_rc\":%d}",
             (pe == ESP_PLAYER_ERR_OK && nframes > 0) ? 1 : 0, (int)pe,
             (unsigned)nframes, (long long)total,
             total > 0 ? (double)nframes * 1e6 / (double)total : 0.0,
             nframes > 0 ? (unsigned)(total / nframes) : 0u,
             (long long)first_us, (long long)steady_us, steady_fps,
             (unsigned)s_mp4_mode, s_mp4_tcfg_rc);
    bench_reply(ctx);
}

static volatile bool s_mp4_worker_done;
static void mp4_worker(void *arg)
{
    mp4bench_impl((nc4_ctx_t *)arg, NULL);
    s_mp4_worker_done = true;
    vTaskDelete(NULL);
}

static void on_mp4bench(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    s_mp4_mode = (f != NULL && f->len > 0) ? f->data[0] : 0;
    s_mp4_worker_done = false;
    TaskHandle_t th = NULL;
    if (xTaskCreatePinnedToCore(mp4_worker, "mp4bench", 8192, (void *)ctx, 5, &th, 0) != pdPASS) {
        snprintf(s_json, sizeof(s_json), "{\"err\":\"worker\"}");
        bench_reply(ctx);
        return;
    }
    while (!s_mp4_worker_done) {
        vTaskDelay(pdMS_TO_TICKS(20));
        nc_task_beat();
    }
}


static void on_mp4stage(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    snprintf(s_json, sizeof(s_json),
             "{\"stage\":%u,\"evt\":%u,\"evtdata\":%d,\"heap4\":%u}",
             (unsigned)s_mp4_stage, (unsigned)s_mp4_evt, (int)s_mp4_evtdata,
             (unsigned)s_mp4_heap4);
    bench_reply(ctx);
}


/* ── 0xF09F MP3BENCH：esp_mp3_dec 解碼、兩路順序+mix、兩路並行（audio-only，無 I2S） ──
 * payload [mode:u8]：
 *   0 = 單一路 MP3 decode-only（A，1150 frames／30.04s）
 *   1 = 同一 task 順序 decode A、B + 16-bit saturating mix（模擬同一個 audio path 兩段聲）
 *   2 = 兩路並行：worker A→core0、worker B→core1
 * 只計 decode loop / mix；唔計 file load（先 load 入 PSRAM），冇 I2S／audio_render。
 * Worker 用 PSRAM stack 24576 B（official：task stack ~20K）；關 lvgl/render 後量。
 */
#define MP3_A_PATH "/data/audio_bench/a_44k_st_128k_30s.mp3"
#define MP3_B_PATH "/data/audio_bench/b_44k_st_128k_30s.mp3"
#define MP3_OUT_CAP 16384
#define MP3_TASK_STACK 24576
#define MP3_FRAME_PCM_BYTES 4608  /* MPEG1 L3 1152 samples x 2ch x 16-bit */

typedef struct { uint32_t off; uint16_t len; } mp3_frame_t;

typedef struct {
    const uint8_t *buf;
    uint32_t fsz;
    const mp3_frame_t *frames;
    uint32_t nframes;
    TaskHandle_t task;
    volatile int done;
    int ok, err, last_err;
    uint32_t pcm_bytes, consumed_total;
    int64_t decode_us, open_us, wall_us;
    uint32_t sr, ch, bits, bitrate;
    uint32_t ps_before, ps_after_open, int_before, int_after_open;
} mp3_dec_res_t;

typedef struct {
    int64_t mix_us;
    uint32_t mix_frames, mix_err;
    int64_t wall_us;
} mp3_mix_res_t;

#define MP3_MULTI_MAX 5
typedef struct {
    int n;
    int err;
    uint32_t frames_ok;
    uint64_t mix_samples;
    int64_t decode_us, mix_us, wall_us;
    uint32_t sr, ch, bits, bitrate;
} mp3_multi_res_t;

static mp3_dec_res_t s_mp3_res[2];
static mp3_mix_res_t s_mp3_mix;
static mp3_multi_res_t s_mp3_multi;
static volatile int s_mp3_go;
static volatile int s_mp3_done_cnt;
static TaskHandle_t s_mp3_mix_task;

static inline int16_t mix_clamp16(int32_t v)
{
    if (v > 32767) return 32767;
    if (v < -32768) return -32768;
    return (int16_t)v;
}

/* 16-bit saturating mix（unrolled 2/3/4/5）；src[k] 都係 1152 stereo samples = 2304 int16 */
static void mix_n_s16(int16_t *dst, int16_t **src, int n, int ns)
{
    if (n == 4) {
        const int16_t *a = src[0], *b = src[1], *c = src[2], *d = src[3];
        for (int j = 0; j < ns; j++) dst[j] = mix_clamp16((int32_t)a[j] + b[j] + c[j] + d[j]);
    } else if (n == 5) {
        const int16_t *a = src[0], *b = src[1], *c = src[2], *d = src[3], *e = src[4];
        for (int j = 0; j < ns; j++) dst[j] = mix_clamp16((int32_t)a[j] + b[j] + c[j] + d[j] + e[j]);
    } else if (n == 3) {
        const int16_t *a = src[0], *b = src[1], *c = src[2];
        for (int j = 0; j < ns; j++) dst[j] = mix_clamp16((int32_t)a[j] + b[j] + c[j]);
    } else {
        const int16_t *a = src[0], *b = src[1];
        for (int j = 0; j < ns; j++) dst[j] = mix_clamp16((int32_t)a[j] + b[j]);
    }
}

static uint32_t mp3_scan_frames(const uint8_t *b, uint32_t n, mp3_frame_t *out, uint32_t cap)
{
    static const uint16_t br_tab[15] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320};
    static const uint32_t sr_tab[3] = {44100, 48000, 32000};
    uint32_t pos = 0, cnt = 0;
    while (pos + 4 <= n) {
        const uint8_t *h = b + pos;
        if (h[0] == 0xFF && (h[1] & 0xE0) == 0xE0 && ((h[1] >> 3) & 3) == 3 && ((h[1] >> 1) & 3) == 1) {
            uint32_t bi = (h[2] >> 4) & 15;
            uint32_t si = (h[2] >> 2) & 3;
            if (bi >= 1 && bi <= 14 && si < 3) {
                uint32_t br = (uint32_t)br_tab[bi] * 1000u;
                uint32_t fl = 144u * br / sr_tab[si] + ((h[2] >> 1) & 1);
                if (fl >= 24 && pos + fl <= n) {
                    if (cnt < cap) {
                        out[cnt].off = pos;
                        out[cnt].len = (uint16_t)fl;
                    }
                    cnt++;
                    pos += fl;
                    continue;
                }
            }
        }
        pos++;
    }
    return cnt;
}

static uint8_t *mp3_load_file(const char *path, uint32_t *out_sz)
{
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long fsz = ftell(fp);
    if (fsz <= 0) { fclose(fp); return NULL; }
    rewind(fp);
    uint8_t *buf = heap_caps_malloc((size_t)fsz, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) { fclose(fp); return NULL; }
    if (fread(buf, 1, (size_t)fsz, fp) != (size_t)fsz) {
        heap_caps_free(buf);
        fclose(fp);
        return NULL;
    }
    fclose(fp);
    *out_sz = (uint32_t)fsz;
    return buf;
}

static esp_audio_err_t mp3_decode_at(void *dec, uint8_t *out, const uint8_t *buf,
                                    const mp3_frame_t *fr, esp_audio_dec_info_t *info,
                                    int64_t *decode_us, uint32_t *decoded_size, uint32_t out_cap)
{
    esp_audio_dec_in_raw_t raw = {0};
    raw.buffer = (uint8_t *)(buf + fr->off);
    raw.len = fr->len;
    esp_audio_dec_out_frame_t of = {0};
    of.buffer = out;
    of.len = out_cap;
    const int64_t t0 = esp_timer_get_time();
    esp_audio_err_t e = esp_mp3_dec_decode(dec, &raw, &of, info);
    *decode_us += esp_timer_get_time() - t0;
    *decoded_size = of.decoded_size;
    return e;
}

static void mp3_decode_stream(mp3_dec_res_t *r)
{
    uint8_t *out = heap_caps_malloc(MP3_OUT_CAP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (out == NULL) { r->last_err = -1001; return; }
    void *dec = NULL;
    r->ps_before = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    r->int_before = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const int64_t t_open = esp_timer_get_time();
    esp_audio_err_t e = esp_mp3_dec_open(NULL, 0, &dec);
    r->open_us = esp_timer_get_time() - t_open;
    r->ps_after_open = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    r->int_after_open = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    if (e != ESP_AUDIO_ERR_OK || dec == NULL) {
        r->last_err = (int)e;
        heap_caps_free(out);
        return;
    }
    const int64_t t_wall = esp_timer_get_time();
    for (uint32_t i = 0; i < r->nframes; i++) {
        esp_audio_dec_info_t info = {0};
        uint32_t ds = 0;
        e = mp3_decode_at(dec, out, r->buf, &r->frames[i], &info, &r->decode_us, &ds, MP3_OUT_CAP);
        if (e == ESP_AUDIO_ERR_OK) {
            r->ok++;
            r->pcm_bytes += ds;
            if (info.sample_rate) r->sr = info.sample_rate;
            if (info.channel) r->ch = info.channel;
            if (info.bits_per_sample) r->bits = info.bits_per_sample;
            if (info.bitrate) r->bitrate = info.bitrate;
        } else {
            r->err++;
            r->last_err = (int)e;
            if (r->err >= 4) break;
        }
        if ((i & 31u) == 31u) vTaskDelay(1);   /* 讓 idle 有機會 reset task WDT（預設 5s） */
    }
    r->wall_us = esp_timer_get_time() - t_wall;
    (void)esp_mp3_dec_close(dec);
    heap_caps_free(out);
}

static void mp3_worker(void *arg)
{
    mp3_dec_res_t *r = (mp3_dec_res_t *)arg;
    while (!__atomic_load_n(&s_mp3_go, __ATOMIC_ACQUIRE)) vTaskDelay(1);
    mp3_decode_stream(r);
    r->done = 1;
    __atomic_fetch_add(&s_mp3_done_cnt, 1, __ATOMIC_SEQ_CST);
    vTaskSuspend(NULL);
}

static void mp3_mix_worker(void *arg)
{
    (void)arg;
    mp3_dec_res_t *a = &s_mp3_res[0];
    mp3_dec_res_t *b = &s_mp3_res[1];
    uint8_t *oa = heap_caps_malloc(MP3_FRAME_PCM_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *ob = heap_caps_malloc(MP3_FRAME_PCM_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *om = heap_caps_malloc(MP3_FRAME_PCM_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    void *da = NULL, *db = NULL;
    while (!__atomic_load_n(&s_mp3_go, __ATOMIC_ACQUIRE)) vTaskDelay(1);
    if (oa == NULL || ob == NULL || om == NULL) {
        a->last_err = b->last_err = -1002;
        goto done;
    }
    a->ps_before = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    a->int_before = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    int64_t t_open = esp_timer_get_time();
    esp_audio_err_t ea = esp_mp3_dec_open(NULL, 0, &da);
    a->open_us = esp_timer_get_time() - t_open;
    a->ps_after_open = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    a->int_after_open = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    t_open = esp_timer_get_time();
    esp_audio_err_t eb = esp_mp3_dec_open(NULL, 0, &db);
    b->open_us = esp_timer_get_time() - t_open;
    b->ps_after_open = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    b->int_after_open = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    if (ea != ESP_AUDIO_ERR_OK || eb != ESP_AUDIO_ERR_OK || da == NULL || db == NULL) {
        a->last_err = (int)ea;
        b->last_err = (int)eb;
        goto done;
    }
    uint32_t n = a->nframes < b->nframes ? a->nframes : b->nframes;
    int64_t tw = esp_timer_get_time();
    for (uint32_t i = 0; i < n; i++) {
        esp_audio_dec_info_t ia = {0}, ib = {0};
        uint32_t dsa = 0, dsb = 0;
        esp_audio_err_t e1 = mp3_decode_at(da, oa, a->buf, &a->frames[i], &ia, &a->decode_us, &dsa, MP3_FRAME_PCM_BYTES);
        esp_audio_err_t e2 = mp3_decode_at(db, ob, b->buf, &b->frames[i], &ib, &b->decode_us, &dsb, MP3_FRAME_PCM_BYTES);
        if (e1 == ESP_AUDIO_ERR_OK) {
            a->ok++;
            a->pcm_bytes += dsa;
            if (ia.sample_rate) a->sr = ia.sample_rate;
            if (ia.channel) a->ch = ia.channel;
            if (ia.bits_per_sample) a->bits = ia.bits_per_sample;
            if (ia.bitrate) a->bitrate = ia.bitrate;
        } else { a->err++; a->last_err = (int)e1; }
        if (e2 == ESP_AUDIO_ERR_OK) {
            b->ok++;
            b->pcm_bytes += dsb;
            if (ib.sample_rate) b->sr = ib.sample_rate;
            if (ib.channel) b->ch = ib.channel;
            if (ib.bits_per_sample) b->bits = ib.bits_per_sample;
            if (ib.bitrate) b->bitrate = ib.bitrate;
        } else { b->err++; b->last_err = (int)e2; }
        if (e1 != ESP_AUDIO_ERR_OK || e2 != ESP_AUDIO_ERR_OK) continue;
        /* mix：每次兩邊 decode 完都係 4608 bytes（MPEG1 Layer3 stereo 16-bit） */
        if (a->bits == 16 && b->bits == 16) {
            uint32_t nb_min = dsa < dsb ? dsa : dsb;
            const int32_t ns = (int32_t)(nb_min / 2u);
            const int16_t *pa = (const int16_t *)oa;
            const int16_t *pb = (const int16_t *)ob;
            int16_t *pm = (int16_t *)om;
            const int64_t m0 = esp_timer_get_time();
            for (int32_t j = 0; j < ns; j++) {
                int32_t v = (int32_t)pa[j] + (int32_t)pb[j];
                if (v > 32767) v = 32767;
                if (v < -32768) v = -32768;
                pm[j] = (int16_t)v;
            }
            s_mp3_mix.mix_us += esp_timer_get_time() - m0;
            s_mp3_mix.mix_frames++;
        } else {
            s_mp3_mix.mix_err++;
        }
        if ((i & 31u) == 31u) vTaskDelay(1);   /* 讓 idle 有機會 reset task WDT（預設 5s） */
    }
    s_mp3_mix.wall_us = esp_timer_get_time() - tw;
done:
    if (da) (void)esp_mp3_dec_close(da);
    if (db) (void)esp_mp3_dec_close(db);
    if (oa) heap_caps_free(oa);
    if (ob) heap_caps_free(ob);
    if (om) heap_caps_free(om);
    a->done = b->done = 1;
    __atomic_fetch_add(&s_mp3_done_cnt, 1, __ATOMIC_SEQ_CST);
    vTaskSuspend(NULL);
}

static void mp3_multimix_worker(void *arg)
{
    (void)arg;
    const int n = s_mp3_multi.n;
    uint8_t *outs[MP3_MULTI_MAX] = {0};
    void *decs[MP3_MULTI_MAX] = {0};
    uint8_t *om = NULL;
    while (!__atomic_load_n(&s_mp3_go, __ATOMIC_ACQUIRE)) vTaskDelay(1);
    if (n < 2 || n > MP3_MULTI_MAX) { s_mp3_multi.err = -1100; goto done; }
    om = heap_caps_malloc(MP3_FRAME_PCM_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (om == NULL) { s_mp3_multi.err = -1101; goto done; }
    for (int k = 0; k < n; k++) {
        outs[k] = heap_caps_malloc(MP3_FRAME_PCM_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (outs[k] == NULL) { s_mp3_multi.err = -1102; goto done; }
        esp_audio_err_t oe = esp_mp3_dec_open(NULL, 0, &decs[k]);
        if (oe != ESP_AUDIO_ERR_OK || decs[k] == NULL) { s_mp3_multi.err = (int)oe; goto done; }
    }
    uint32_t nf = s_mp3_res[0].nframes < s_mp3_res[1].nframes ? s_mp3_res[0].nframes : s_mp3_res[1].nframes;
    const int64_t tw = esp_timer_get_time();
    for (uint32_t i = 0; i < nf; i++) {
        uint32_t ds[MP3_MULTI_MAX] = {0};
        bool all_ok = true;
        for (int k = 0; k < n; k++) {
            mp3_dec_res_t *sr = &s_mp3_res[k & 1];
            esp_audio_dec_info_t info = {0};
            int64_t du = 0;
            uint32_t got = 0;
            esp_audio_err_t e = mp3_decode_at(decs[k], outs[k], sr->buf, &sr->frames[i], &info, &du, &got, MP3_FRAME_PCM_BYTES);
            s_mp3_multi.decode_us += du;
            ds[k] = got;
            if (e == ESP_AUDIO_ERR_OK) {
                if (k == 0) {
                    if (info.sample_rate) s_mp3_multi.sr = info.sample_rate;
                    if (info.channel) s_mp3_multi.ch = info.channel;
                    if (info.bits_per_sample) s_mp3_multi.bits = info.bits_per_sample;
                    if (info.bitrate) s_mp3_multi.bitrate = info.bitrate;
                }
            } else {
                s_mp3_multi.err++;
                all_ok = false;
                if (s_mp3_multi.err >= 8) break;
            }
        }
        if (all_ok) {
            uint32_t minb = ds[0];
            for (int k = 1; k < n; k++) if (ds[k] < minb) minb = ds[k];
            if (minb > 0) {
                int16_t *src[MP3_MULTI_MAX];
                for (int k = 0; k < n; k++) src[k] = (int16_t *)outs[k];
                int64_t m0 = esp_timer_get_time();
                mix_n_s16((int16_t *)om, src, n, (int)(minb / 2u));
                s_mp3_multi.mix_us += esp_timer_get_time() - m0;
                s_mp3_multi.mix_samples += (uint64_t)(minb / 2u);
                s_mp3_multi.frames_ok++;
            }
        }
        if ((i & 31u) == 31u) vTaskDelay(1);   /* 讓 idle reset task WDT */
    }
    s_mp3_multi.wall_us = esp_timer_get_time() - tw;
done:
    for (int k = 0; k < n && k < MP3_MULTI_MAX; k++) {
        if (decs[k]) (void)esp_mp3_dec_close(decs[k]);
        if (outs[k]) heap_caps_free(outs[k]);
    }
    if (om) heap_caps_free(om);
    __atomic_fetch_add(&s_mp3_done_cnt, 1, __ATOMIC_SEQ_CST);
    vTaskSuspend(NULL);
}

static bool mp3_has_arg(const nc4_frame_t *f) { return f != NULL && f->len > 0; }

static void on_mp3bench(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    int mode = mp3_has_arg(f) ? (int)f->data[0] : 0;
    if (mode != 0 && mode != 1 && mode != 2 && mode != 4 && mode != 5) mode = 0;

    uint32_t sz_a = 0, sz_b = 0;
    uint8_t *buf_a = mp3_load_file(MP3_A_PATH, &sz_a);
    uint8_t *buf_b = (mode == 0) ? NULL : mp3_load_file(MP3_B_PATH, &sz_b);
    if (buf_a == NULL || (mode != 0 && buf_b == NULL)) {
        snprintf(s_json, sizeof(s_json), "{\"err\":\"load\",\"mode\":%d}", mode);
        if (buf_a) heap_caps_free(buf_a);
        if (buf_b) heap_caps_free(buf_b);
        bench_reply(ctx);
        return;
    }
    mp3_frame_t *fa = NULL, *fb = NULL;
    uint32_t na = mp3_scan_frames(buf_a, sz_a, NULL, 0);
    uint32_t nb = (mode == 0) ? 0 : mp3_scan_frames(buf_b, sz_b, NULL, 0);
    if (na == 0 || (mode != 0 && nb == 0)) {
        snprintf(s_json, sizeof(s_json), "{\"err\":\"scan\",\"na\":%u,\"nb\":%u}", (unsigned)na, (unsigned)nb);
        heap_caps_free(buf_a); if (buf_b) heap_caps_free(buf_b);
        bench_reply(ctx); return;
    }
    fa = heap_caps_malloc(sizeof(mp3_frame_t) * na, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (mode != 0) fb = heap_caps_malloc(sizeof(mp3_frame_t) * nb, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (fa == NULL || (mode != 0 && fb == NULL)) {
        snprintf(s_json, sizeof(s_json), "{\"err\":\"frames_mem\"}");
        goto mp3_fail;
    }
    mp3_scan_frames(buf_a, sz_a, fa, na);
    if (mode != 0) mp3_scan_frames(buf_b, sz_b, fb, nb);

    memset(s_mp3_res, 0, sizeof(s_mp3_res));
    memset(&s_mp3_mix, 0, sizeof(s_mp3_mix));
    memset(&s_mp3_multi, 0, sizeof(s_mp3_multi));
    if (mode == 4 || mode == 5) s_mp3_multi.n = mode;
    s_mp3_res[0].buf = buf_a; s_mp3_res[0].fsz = sz_a; s_mp3_res[0].frames = fa; s_mp3_res[0].nframes = na;
    if (mode != 0) { s_mp3_res[1].buf = buf_b; s_mp3_res[1].fsz = sz_b; s_mp3_res[1].frames = fb; s_mp3_res[1].nframes = nb; }

    bool lvgl_off = false, render_stopped = false;
    if (nc_task_enable("lvgl_task", false) == ESP_OK) {
        lvgl_off = true; vTaskDelay(pdMS_TO_TICKS(200));
        if (nc_task_stop("render_task", 2000) == ESP_OK) render_stopped = true;
    }

    int nworkers = (mode == 2) ? 2 : 1;
    __atomic_store_n(&s_mp3_go, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&s_mp3_done_cnt, 0, __ATOMIC_RELEASE);
    s_mp3_mix_task = NULL;
    BaseType_t cr = pdFAIL;
    if (mode == 1) {
        cr = xTaskCreatePinnedToCoreWithCaps(mp3_mix_worker, "mp3mix", MP3_TASK_STACK, NULL, 5, &s_mp3_mix_task, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    } else if (mode == 4 || mode == 5) {
        cr = xTaskCreatePinnedToCoreWithCaps(mp3_multimix_worker, "mp3multi", MP3_TASK_STACK, NULL, 5, &s_mp3_mix_task, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    } else if (mode == 2) {
        BaseType_t a = xTaskCreatePinnedToCoreWithCaps(mp3_worker, "mp3a", MP3_TASK_STACK, &s_mp3_res[0], 5, &s_mp3_res[0].task, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        BaseType_t b = xTaskCreatePinnedToCoreWithCaps(mp3_worker, "mp3b", MP3_TASK_STACK, &s_mp3_res[1], 5, &s_mp3_res[1].task, 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        cr = (a == pdPASS && b == pdPASS) ? pdPASS : pdFAIL;
    } else {
        cr = xTaskCreatePinnedToCoreWithCaps(mp3_worker, "mp3a", MP3_TASK_STACK, &s_mp3_res[0], 5, &s_mp3_res[0].task, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (cr != pdPASS) {
        if (render_stopped) (void)nc_task_start("render_task");
        if (lvgl_off) (void)nc_task_enable("lvgl_task", true);
        snprintf(s_json, sizeof(s_json), "{\"err\":\"task_create\",\"mode\":%d}", mode);
        goto mp3_fail;
    }
    const int64_t t0 = esp_timer_get_time();
    __atomic_store_n(&s_mp3_go, 1, __ATOMIC_RELEASE);
    while (__atomic_load_n(&s_mp3_done_cnt, __ATOMIC_ACQUIRE) < nworkers) {
        vTaskDelay(pdMS_TO_TICKS(20));
        nc_task_beat();
    }
    const int64_t wall_us = esp_timer_get_time() - t0;
    vTaskDelay(pdMS_TO_TICKS(20));
    if (mode == 1 || mode == 4 || mode == 5) {
        if (s_mp3_mix_task) vTaskDeleteWithCaps(s_mp3_mix_task);
    } else if (mode == 2) {
        if (s_mp3_res[0].task) vTaskDeleteWithCaps(s_mp3_res[0].task);
        if (s_mp3_res[1].task) vTaskDeleteWithCaps(s_mp3_res[1].task);
    } else {
        if (s_mp3_res[0].task) vTaskDeleteWithCaps(s_mp3_res[0].task);
    }
    if (render_stopped) (void)nc_task_start("render_task");
    if (lvgl_off) (void)nc_task_enable("lvgl_task", true);

    mp3_dec_res_t *a = &s_mp3_res[0], *b = &s_mp3_res[1];
    uint32_t frames_ok;
    double audio_s, sum_us, cpu_pct, x_rt;
    if (mode == 0) {
        frames_ok = a->ok;
        audio_s = (double)a->ok * 1152.0 / 44100.0;
        sum_us = (double)a->decode_us;
    } else if (mode == 1) {
        frames_ok = s_mp3_mix.mix_frames;
        audio_s = (double)frames_ok * 1152.0 / 44100.0;
        sum_us = (double)a->decode_us + (double)b->decode_us + (double)s_mp3_mix.mix_us;
    } else if (mode == 2) {
        frames_ok = a->ok < b->ok ? a->ok : b->ok;
        audio_s = (double)frames_ok * 1152.0 / 44100.0;
        sum_us = (double)a->decode_us + (double)b->decode_us;
    } else {
        frames_ok = s_mp3_multi.frames_ok;
        audio_s = (double)frames_ok * 1152.0 / 44100.0;
        sum_us = (double)s_mp3_multi.decode_us + (double)s_mp3_multi.mix_us;
    }
    cpu_pct = audio_s > 0.0 ? sum_us / (audio_s * 1e6) * 100.0 : 0.0;
    x_rt = sum_us > 0.0 ? audio_s * 1e6 / sum_us : 0.0;

    if (mode == 0) {
        snprintf(s_json, sizeof(s_json),
                 "{\"ok\":%d,\"mode\":0,\"frames\":%u,\"ok_frames\":%d,\"err\":%d,\"last_err\":%d,"
                 "\"file_bytes\":%u,\"decode_us\":%lld,\"wall_us\":%lld,\"open_us\":%lld,"
                 "\"pcm_bytes\":%u,\"audio_s\":%.3f,\"cpu_pct\":%.2f,\"x_rt\":%.1f,"
                 "\"sr\":%u,\"ch\":%u,\"bits\":%u,\"bitrate\":%u,"
                 "\"ps_before\":%u,\"ps_after_open\":%u,\"int_before\":%u,\"int_after_open\":%u}",
                 (a->err == 0 && a->ok > 0) ? 1 : 0, (unsigned)na, a->ok, a->err, a->last_err,
                 (unsigned)sz_a, (long long)a->decode_us, (long long)wall_us, (long long)a->open_us,
                 (unsigned)a->pcm_bytes, audio_s, cpu_pct, x_rt, (unsigned)a->sr, (unsigned)a->ch, (unsigned)a->bits, (unsigned)a->bitrate,
                 (unsigned)a->ps_before, (unsigned)a->ps_after_open, (unsigned)a->int_before, (unsigned)a->int_after_open);
    } else if (mode == 1) {
        snprintf(s_json, sizeof(s_json),
                 "{\"ok\":%d,\"mode\":1,\"frames\":%u,\"ok_frames\":%u,"
                 "\"a_ok\":%d,\"a_err\":%d,\"a_decode_us\":%lld,"
                 "\"b_ok\":%d,\"b_err\":%d,\"b_decode_us\":%lld,"
                 "\"mix_frames\":%u,\"mix_err\":%u,\"mix_us\":%lld,"
                 "\"wall_us\":%lld,\"audio_s\":%.3f,\"cpu_pct\":%.2f,\"x_rt\":%.1f,"
                 "\"sr\":%u,\"ch\":%u,\"bits\":%u,\"bitrate\":%u}",
                 (a->err == 0 && b->err == 0 && s_mp3_mix.mix_err == 0 && s_mp3_mix.mix_frames > 0) ? 1 : 0,
                 (unsigned)na, (unsigned)s_mp3_mix.mix_frames,
                 a->ok, a->err, (long long)a->decode_us,
                 b->ok, b->err, (long long)b->decode_us,
                 (unsigned)s_mp3_mix.mix_frames, (unsigned)s_mp3_mix.mix_err, (long long)s_mp3_mix.mix_us,
                 (long long)wall_us, audio_s, cpu_pct, x_rt,
                 (unsigned)a->sr, (unsigned)a->ch, (unsigned)a->bits, (unsigned)a->bitrate);
    } else if (mode == 2) {
        snprintf(s_json, sizeof(s_json),
                 "{\"ok\":%d,\"mode\":%d,\"frames\":%u,\"ok_frames\":%u,"
                 "\"a_ok\":%d,\"a_err\":%d,\"a_decode_us\":%lld,\"a_wall_us\":%lld,"
                 "\"b_ok\":%d,\"b_err\":%d,\"b_decode_us\":%lld,\"b_wall_us\":%lld,"
                 "\"wall_us\":%lld,\"audio_s\":%.3f,\"cpu_pct\":%.2f,\"x_rt\":%.1f,"
                 "\"sr\":%u,\"ch\":%u,\"bits\":%u,\"bitrate\":%u}",
                 (a->err == 0 && b->err == 0 && a->ok > 0 && b->ok > 0) ? 1 : 0,
                 mode, (unsigned)na, (unsigned)frames_ok,
                 a->ok, a->err, (long long)a->decode_us, (long long)a->wall_us,
                 b->ok, b->err, (long long)b->decode_us, (long long)b->wall_us,
                 (long long)wall_us, audio_s, cpu_pct, x_rt,
                 (unsigned)a->sr, (unsigned)a->ch, (unsigned)a->bits, (unsigned)a->bitrate);
    } else {
        snprintf(s_json, sizeof(s_json),
                 "{\"ok\":%d,\"mode\":%d,\"n\":%d,\"frames\":%u,\"ok_frames\":%u,\"err\":%d,"
                 "\"decode_us\":%lld,\"mix_us\":%lld,\"mix_samples\":%llu,\"wall_us\":%lld,"
                 "\"audio_s\":%.3f,\"cpu_pct\":%.2f,\"x_rt\":%.1f,"
                 "\"sr\":%u,\"ch\":%u,\"bits\":%u,\"bitrate\":%u}",
                 (s_mp3_multi.err == 0 && s_mp3_multi.frames_ok > 0) ? 1 : 0,
                 mode, s_mp3_multi.n, (unsigned)na, (unsigned)frames_ok, s_mp3_multi.err,
                 (long long)s_mp3_multi.decode_us, (long long)s_mp3_multi.mix_us,
                 (unsigned long long)s_mp3_multi.mix_samples, (long long)s_mp3_multi.wall_us,
                 audio_s, cpu_pct, x_rt,
                 (unsigned)s_mp3_multi.sr, (unsigned)s_mp3_multi.ch,
                 (unsigned)s_mp3_multi.bits, (unsigned)s_mp3_multi.bitrate);
    }
    bench_reply(ctx);
    goto mp3_free;

mp3_fail:
    snprintf(s_json, sizeof(s_json), "{\"err\":\"bench_fail\"}");
    bench_reply(ctx);
mp3_free:
    if (fa) heap_caps_free(fa);
    if (fb) heap_caps_free(fb);
    heap_caps_free(buf_a);
    if (buf_b) heap_caps_free(buf_b);
}


/* ── 0xF0A0 MIXBENCH：純 16-bit saturating mix，冇 decode（N=2/3/4/5） ──
 * payload [n:u8]（default 4，2..5）。用 2304 samples/frame × 1150 frames = 30.041s 音訊長度；
 * 三個 reps 各自計時。輸入係 deterministic xorshift int16（唔經 MP3 decoder）。
 */
#define MIXBENCH_FRAMES 1150
#define MIXBENCH_NSAMP  2304
#define MIXBENCH_MAX_N  5
#define MIXBENCH_REPS   3

static void mixbench_measure(int n, int16_t **src, int16_t *dst, int64_t ts[MIXBENCH_REPS])
{
    for (int r = 0; r < MIXBENCH_REPS; r++) {
        const int64_t t0 = esp_timer_get_time();
        for (int fr = 0; fr < MIXBENCH_FRAMES; fr++) {
            mix_n_s16(dst, src, n, MIXBENCH_NSAMP);
        }
        ts[r] = esp_timer_get_time() - t0;
        nc_task_beat();
    }
}

typedef struct {
    int n;
    int16_t **src;
    int16_t *dst;
    int64_t ts[MIXBENCH_REPS];
    volatile int done;
} mixbench_psram_ctx_t;
static mixbench_psram_ctx_t s_mixb_psram;
static void mixbench_psram_worker(void *arg)
{
    (void)arg;
    mixbench_measure(s_mixb_psram.n, s_mixb_psram.src, s_mixb_psram.dst, s_mixb_psram.ts);
    s_mixb_psram.done = 1;
    __atomic_fetch_add(&s_mp3_done_cnt, 1, __ATOMIC_SEQ_CST);
    vTaskSuspend(NULL);
}

static void on_disppipe(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    int count = 100;
    int serial = 0;
    if (f != NULL && f->len >= 2) {
        count = (int)((uint16_t)f->data[0] | ((uint16_t)f->data[1] << 8));
    }
    if (f != NULL && f->len >= 3) {
        serial = (f->data[2] != 0);
    }
    if (count < 1 || count > 4000) count = 100;
    if (nc_display_bench_json == NULL) {
        snprintf(s_json, sizeof(s_json), "{\"ok\":0,\"err\":\"no_display\"}");
        bench_reply(ctx);
        return;
    }
    if (nc_render_set_serial_mode != NULL) nc_render_set_serial_mode(serial);
    const int has_json = (nc_display_bench_json(count, s_json, sizeof(s_json)) > 0);
    if (nc_render_set_serial_mode != NULL) nc_render_set_serial_mode(0);
    if (!has_json) {
        snprintf(s_json, sizeof(s_json), "{\"ok\":0,\"err\":\"json\"}");
    }
    bench_reply(ctx);
}

static void on_mixbench(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    int n = (f != NULL && f->len > 0) ? (int)f->data[0] : 4;
    if (n < 2 || n > MIXBENCH_MAX_N) n = 4;
    int16_t *src[MIXBENCH_MAX_N] = {0};
    int16_t *dst = (int16_t *)heap_caps_malloc(MIXBENCH_NSAMP * 2u, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    bool memok = (dst != NULL);
    for (int k = 0; k < n; k++) {
        src[k] = (int16_t *)heap_caps_malloc(MIXBENCH_NSAMP * 2u, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (src[k] == NULL) memok = false;
    }
    if (!memok) {
        snprintf(s_json, sizeof(s_json), "{\"err\":\"nomem\"}");
        bench_reply(ctx);
        goto mix_free;
    }
    for (int k = 0; k < n; k++) {
        uint32_t x = 0x9E3779B9u + (uint32_t)(k + 1) * 0x7F4A7C15u;
        for (int j = 0; j < MIXBENCH_NSAMP; j++) {
            x ^= x << 13; x ^= x >> 17; x ^= x << 5;
            src[k][j] = (int16_t)(x >> 16);
        }
    }

    bool lvgl_off = false, render_stopped = false;
    if (nc_task_enable("lvgl_task", false) == ESP_OK) {
        lvgl_off = true; vTaskDelay(pdMS_TO_TICKS(200));
        if (nc_task_stop("render_task", 2000) == ESP_OK) render_stopped = true;
    }
    int64_t ts[MIXBENCH_REPS];
    const int where = (f != NULL && f->len > 1) ? (int)f->data[1] : 0;
    if (where == 1) {
        s_mixb_psram.n = n; s_mixb_psram.src = src; s_mixb_psram.dst = dst;
        s_mixb_psram.done = 0;
        __atomic_store_n(&s_mp3_done_cnt, 0, __ATOMIC_RELEASE);
        TaskHandle_t mth = NULL;
        BaseType_t cr = xTaskCreatePinnedToCoreWithCaps(mixbench_psram_worker, "mixps", MP3_TASK_STACK, NULL, 5, &mth, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (cr != pdPASS) {
            if (render_stopped) (void)nc_task_start("render_task");
            if (lvgl_off) (void)nc_task_enable("lvgl_task", true);
            snprintf(s_json, sizeof(s_json), "{\"err\":\"worker\"}");
            bench_reply(ctx);
            goto mix_free;
        }
        while (__atomic_load_n(&s_mixb_psram.done, __ATOMIC_ACQUIRE) == 0) {
            vTaskDelay(pdMS_TO_TICKS(20));
            nc_task_beat();
        }
        vTaskDelay(pdMS_TO_TICKS(20));
        vTaskDeleteWithCaps(mth);
        for (int r = 0; r < MIXBENCH_REPS; r++) ts[r] = s_mixb_psram.ts[r];
    } else {
        mixbench_measure(n, src, dst, ts);
    }
    if (render_stopped) (void)nc_task_start("render_task");
    if (lvgl_off) (void)nc_task_enable("lvgl_task", true);

    uint32_t chk = 2166136261u;
    for (int j = 0; j < MIXBENCH_NSAMP; j++) {
        chk = (chk ^ (uint16_t)dst[j]) * 16777619u;
    }
    int64_t mn = ts[0], sum = 0;
    for (int r = 0; r < MIXBENCH_REPS; r++) { if (ts[r] < mn) mn = ts[r]; sum += ts[r]; }
    const int64_t avg = sum / MIXBENCH_REPS;
    const double audio_s = (double)MIXBENCH_FRAMES * 1152.0 / 44100.0;
    const double cpu_pct = (double)avg / (audio_s * 1e6) * 100.0;
    snprintf(s_json, sizeof(s_json),
             "{\"ok\":1,\"n\":%d,\"where\":%d,\"reps\":%d,\"frames\":%d,\"samples_per_frame\":%d,"
             "\"audio_s\":%.3f,\"timings_us\":[%lld,%lld,%lld],\"min_us\":%lld,\"avg_us\":%lld,"
             "\"ms_per_frame\":%.3f,\"cpu_pct\":%.2f,\"checksum\":%u}",
             n, where, MIXBENCH_REPS, MIXBENCH_FRAMES, MIXBENCH_NSAMP, audio_s,
             (long long)ts[0], (long long)ts[1], (long long)ts[2],
             (long long)mn, (long long)avg,
             (double)avg / MIXBENCH_FRAMES / 1000.0, cpu_pct, (unsigned)chk);
    bench_reply(ctx);

mix_free:
    for (int k = 0; k < n; k++) if (src[k]) heap_caps_free(src[k]);
    if (dst) heap_caps_free(dst);
}

static const nc_action_t k_actions[] = {
    { NC4_CMD_JPEG_BENCH, on_jpeg_bench, "jpeg_bench" },
    { NC4_CMD_RAWSD_BENCH, on_rawsd, "jpeg_bench" },
    { NC4_CMD_RAWSD_PIPE, on_rawsd_pipe, "jpeg_bench" },
    { NC4_CMD_MEDIASCAN, on_mediascan, "jpeg_bench" },
    { NC4_CMD_PPLAY, on_pplay, "jpeg_bench" },
    { NC4_CMD_PSTOP, on_pstop, "jpeg_bench" },
    { NC4_CMD_PSTATUS, on_pstatus, "jpeg_bench" },
    { NC4_CMD_H264BENCH, on_h264bench, "jpeg_bench" },
    { NC4_CMD_MP4BENCH, on_mp4bench, "jpeg_bench" },
    { NC4_CMD_MP4STAGE, on_mp4stage, "jpeg_bench" },
    { NC4_CMD_MP3BENCH, on_mp3bench, "jpeg_bench" },
    { NC4_CMD_MIXBENCH, on_mixbench, "jpeg_bench" },
    { NC4_CMD_DISPPIPE, on_disppipe, "jpeg_bench" },
    { NC4_CMD_SDCOPY, on_sdcopy, "jpeg_bench" },
};

NC_ACTION_TABLE_DEF(nc_jpeg_bench_table, "jpeg_bench", k_actions);
