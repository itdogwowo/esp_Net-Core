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
#include "jerror.h"
#include "jpeglib.h"
#include "jpeg_decoder.h"
#include "nc_tft.h"
#include "nc_media.h"
#include "nc_player.h"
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
    static uint8_t buf[8192];
    size_t n;
    bool ok = true;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) {
            ok = false;
            break;
        }
    }
    fclose(in);
    fclose(out);
    if (!ok) {
        (void)remove(RAWSD_DST);
    }
    return ok;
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
};

NC_ACTION_TABLE_DEF(nc_jpeg_bench_table, "jpeg_bench", k_actions);
