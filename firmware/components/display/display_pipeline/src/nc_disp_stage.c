// nc_disp_stage.c — 內建 stage：格式轉換、亮度/γ LUT。
#include "nc_disp_stage.h"

#include <string.h>

static inline uint16_t rd565(const uint8_t *p, uint8_t fmt)
{
    if (fmt == NC_DISP_FMT_RGB565_BE) {
        return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
    }
    return (uint16_t)(((uint16_t)p[1] << 8) | p[0]);
}

static inline void wr565(uint8_t *p, uint16_t v, uint8_t fmt)
{
    if (fmt == NC_DISP_FMT_RGB565_BE) {
        p[0] = (uint8_t)(v >> 8);
        p[1] = (uint8_t)v;
    } else {
        p[0] = (uint8_t)v;
        p[1] = (uint8_t)(v >> 8);
    }
}

static bool stage_fmt_process(nc_disp_stage_t *st, nc_disp_frame_t *f, uint8_t *payload)
{
    if (st == NULL || f == NULL || payload == NULL ||
        (f->fmt != NC_DISP_FMT_RGB565_LE && f->fmt != NC_DISP_FMT_RGB565_BE) ||
        (st->target_fmt != NC_DISP_FMT_RGB565_LE &&
         st->target_fmt != NC_DISP_FMT_RGB565_BE)) {
        return false;
    }
    if (st->target_fmt == f->fmt) {
        return true;              // 同格式：no-op（最常見路徑）
    }
    const uint32_t px = f->bytes / 2u;
    for (uint32_t i = 0; i < px; i++) {
        const uint8_t t = payload[i * 2u];
        payload[i * 2u] = payload[i * 2u + 1u];
        payload[i * 2u + 1u] = t;
    }
    f->fmt = st->target_fmt;
    return true;
}

static bool stage_bright_process(nc_disp_stage_t *st, nc_disp_frame_t *f, uint8_t *payload)
{
    if (st == NULL || f == NULL || payload == NULL ||
        (f->fmt != NC_DISP_FMT_RGB565_LE && f->fmt != NC_DISP_FMT_RGB565_BE)) {
        return false;
    }
    if (st->brightness == 100u) {
        return true;              // no-op fast path（預設）
    }
    const uint32_t px = f->bytes / 2u;
    for (uint32_t i = 0; i < px; i++) {
        const uint16_t v = rd565(payload + i * 2u, f->fmt);
        const uint8_t r = (uint8_t)((v >> 11) & 0x1F);
        const uint8_t g = (uint8_t)((v >> 5) & 0x3F);
        const uint8_t b = (uint8_t)(v & 0x1F);
        const uint16_t o = (uint16_t)((st->lut_r[r] << 11) | (st->lut_g[g] << 5) | st->lut_b[b]);
        wr565(payload + i * 2u, o, f->fmt);
    }
    return true;
}

void nc_disp_stage_fmt(nc_disp_stage_t *st, nc_disp_fmt_t target)
{
    if (st == NULL) {
        return;
    }
    memset(st, 0, sizeof(*st));
    st->name = "fmt";
    st->process = stage_fmt_process;
    st->target_fmt = (uint8_t)target;
}

static uint16_t scale_ch(uint16_t v, uint16_t maxv, uint8_t percent)
{
    const uint32_t out = ((uint32_t)v * percent + 50u) / 100u;
    return (uint16_t)((out > maxv) ? maxv : out);
}

void nc_disp_stage_brightness(nc_disp_stage_t *st, uint8_t percent)
{
    if (st == NULL) {
        return;
    }
    memset(st, 0, sizeof(*st));
    st->name = "brightness";
    st->process = stage_bright_process;
    st->brightness = (percent > 100u) ? 100u : percent;
    for (uint16_t i = 0; i < 32; i++) {
        st->lut_r[i] = scale_ch(i, 31, st->brightness);
        st->lut_b[i] = scale_ch(i, 31, st->brightness);
    }
    for (uint16_t i = 0; i < 64; i++) {
        st->lut_g[i] = scale_ch(i, 63, st->brightness);
    }
}

bool nc_disp_stage_run(nc_disp_stage_t *st, nc_disp_frame_t *f, uint8_t *payload)
{
    if (st == NULL || st->process == NULL) {
        return false;
    }
    return st->process(st, f, payload);
}
