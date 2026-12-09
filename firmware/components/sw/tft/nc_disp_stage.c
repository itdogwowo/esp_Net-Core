// nc_disp_stage.c — 內建顯示效果器：格式、色彩（LUT）、幾何（fill／border／overlay）。
#include "nc_disp_stage.h"

#include <math.h>
#include <string.h>

// ── RGB565 讀寫（尊重 frame fmt）──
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

static void stage_reset(nc_disp_stage_t *st, const char *name,
                        bool (*fn)(nc_disp_stage_t *, nc_disp_frame_t *, uint8_t *))
{
    if (st == NULL) {
        return;
    }
    memset(st, 0, sizeof(*st));
    if (name != NULL) {
        strncpy(st->name, name, sizeof(st->name) - 1);
    }
    st->process = fn;
}

static inline uint16_t scale_u16(uint32_t v, uint32_t maxv)
{
    return (uint16_t)((v > maxv) ? maxv : v);
}

// ── fmt ──
static bool process_fmt(nc_disp_stage_t *st, nc_disp_frame_t *f, uint8_t *payload)
{
    if (st == NULL || f == NULL || payload == NULL ||
        (f->fmt != NC_DISP_FMT_RGB565_LE && f->fmt != NC_DISP_FMT_RGB565_BE) ||
        (st->p.fmt.target_fmt != NC_DISP_FMT_RGB565_LE &&
         st->p.fmt.target_fmt != NC_DISP_FMT_RGB565_BE)) {
        return false;
    }
    if (st->p.fmt.target_fmt == f->fmt) {
        return true;
    }
    const uint32_t px = f->bytes / 2u;
    for (uint32_t i = 0; i < px; i++) {
        const uint8_t t = payload[i * 2u];
        payload[i * 2u] = payload[i * 2u + 1u];
        payload[i * 2u + 1u] = t;
    }
    f->fmt = st->p.fmt.target_fmt;
    return true;
}

void nc_disp_stage_fmt(nc_disp_stage_t *st, nc_disp_fmt_t target)
{
    stage_reset(st, "fmt", process_fmt);
    if (st != NULL) {
        st->p.fmt.target_fmt = (uint8_t)target;
    }
}

// ── 色彩 LUT（brightness／gamma／contrast／gain／posterize 共用）──
// 100% 等於 identity：唔好逐像素跑 LUT（107 KB 一頁 = 一次多餘讀寫）。
static bool process_noop(nc_disp_stage_t *st, nc_disp_frame_t *f, uint8_t *payload)
{
    (void)st;
    (void)f;
    (void)payload;
    return true;
}

static bool process_color(nc_disp_stage_t *st, nc_disp_frame_t *f, uint8_t *payload)
{
    if (st == NULL || f == NULL || payload == NULL ||
        (f->fmt != NC_DISP_FMT_RGB565_LE && f->fmt != NC_DISP_FMT_RGB565_BE)) {
        return false;
    }
    const uint32_t px = f->bytes / 2u;
    for (uint32_t i = 0; i < px; i++) {
        const uint16_t v = rd565(payload + i * 2u, f->fmt);
        const uint8_t r = (uint8_t)((v >> 11) & 0x1F);
        const uint8_t g = (uint8_t)((v >> 5) & 0x3F);
        const uint8_t b = (uint8_t)(v & 0x1F);
        const uint16_t o = (uint16_t)((st->p.color.lut_r[r] << 11) |
                                      (st->p.color.lut_g[g] << 5) |
                                      st->p.color.lut_b[b]);
        wr565(payload + i * 2u, o, f->fmt);
    }
    return true;
}

static void build_lut(nc_disp_stage_t *st, const uint16_t *r, const uint16_t *g,
                      const uint16_t *b)
{
    memcpy(st->p.color.lut_r, r, sizeof(st->p.color.lut_r));
    memcpy(st->p.color.lut_g, g, sizeof(st->p.color.lut_g));
    memcpy(st->p.color.lut_b, b, sizeof(st->p.color.lut_b));
}

void nc_disp_stage_brightness(nc_disp_stage_t *st, uint8_t percent)
{
    stage_reset(st, "brightness", process_color);
    if (st == NULL) {
        return;
    }
    const uint32_t p100 = (percent > 100u) ? 100u : percent;
    uint16_t r[32], g[64], b[32];
    for (uint16_t i = 0; i < 32; i++) {
        r[i] = b[i] = (uint16_t)(((uint32_t)i * p100 + 50u) / 100u);
    }
    for (uint16_t i = 0; i < 64; i++) {
        g[i] = (uint16_t)(((uint32_t)i * p100 + 50u) / 100u);
    }
    build_lut(st, r, g, b);
    if (p100 == 100u) {
        // 全鏈最常見的預設：brightness 100 = 唔使做（省一整 pass 的 PSRAM 讀寫）。
        st->process = process_noop;
    }
}

void nc_disp_stage_gamma(nc_disp_stage_t *st, uint8_t gamma_x100, uint8_t brightness)
{
    stage_reset(st, "gamma", process_color);
    if (st == NULL) {
        return;
    }
    const double gamma = (gamma_x100 < 20) ? 0.2 : ((double)gamma_x100 / 100.0);
    const uint32_t p100 = (brightness > 100u) ? 100u : brightness;
    uint16_t r[32], g[64], b[32];
    for (uint16_t i = 0; i < 32; i++) {
        const double v = pow((double)i / 31.0, gamma) * 31.0;
        r[i] = b[i] = scale_u16((uint32_t)((v * (double)p100) / 100.0 + 0.5), 31);
    }
    for (uint16_t i = 0; i < 64; i++) {
        const double v = pow((double)i / 63.0, gamma) * 63.0;
        g[i] = scale_u16((uint32_t)((v * (double)p100) / 100.0 + 0.5), 63);
    }
    build_lut(st, r, g, b);
}

void nc_disp_stage_contrast(nc_disp_stage_t *st, uint8_t percent)
{
    stage_reset(st, "contrast", process_color);
    if (st == NULL) {
        return;
    }
    const int32_t p = percent;
    uint16_t r[32], g[64], b[32];
    for (int i = 0; i < 32; i++) {
        const int32_t o = ((i - 16) * p) / 100 + 16;
        r[i] = b[i] = (uint16_t)((o < 0) ? 0 : (o > 31 ? 31 : o));
    }
    for (int i = 0; i < 64; i++) {
        const int32_t o = ((i - 32) * p) / 100 + 32;
        g[i] = (uint16_t)((o < 0) ? 0 : (o > 63 ? 63 : o));
    }
    build_lut(st, r, g, b);
}

void nc_disp_stage_gain(nc_disp_stage_t *st, uint8_t r_percent, uint8_t g_percent,
                        uint8_t b_percent)
{
    stage_reset(st, "gain", process_color);
    if (st == NULL) {
        return;
    }
    uint16_t r[32], g[64], b[32];
    for (uint16_t i = 0; i < 32; i++) {
        r[i] = (uint16_t)(((uint32_t)i * r_percent + 50u) / 100u);
        b[i] = (uint16_t)(((uint32_t)i * b_percent + 50u) / 100u);
    }
    for (uint16_t i = 0; i < 64; i++) {
        g[i] = (uint16_t)(((uint32_t)i * g_percent + 50u) / 100u);
    }
    build_lut(st, r, g, b);
}

void nc_disp_stage_posterize(nc_disp_stage_t *st, uint8_t step)
{
    stage_reset(st, "posterize", process_color);
    if (st == NULL) {
        return;
    }
    const uint16_t s = (step == 0) ? 1 : step;
    uint16_t r[32], g[64], b[32];
    for (uint16_t i = 0; i < 32; i++) {
        r[i] = b[i] = (uint16_t)((i / s) * s);
    }
    for (uint16_t i = 0; i < 64; i++) {
        g[i] = (uint16_t)((i / s) * s);
    }
    build_lut(st, r, g, b);
}

// ── invert ──
static bool process_invert(nc_disp_stage_t *st, nc_disp_frame_t *f, uint8_t *payload)
{
    (void)st;
    if (f == NULL || payload == NULL ||
        (f->fmt != NC_DISP_FMT_RGB565_LE && f->fmt != NC_DISP_FMT_RGB565_BE)) {
        return false;
    }
    const uint32_t px = f->bytes / 2u;
    for (uint32_t i = 0; i < px; i++) {
        wr565(payload + i * 2u, (uint16_t)~rd565(payload + i * 2u, f->fmt), f->fmt);
    }
    return true;
}

void nc_disp_stage_invert(nc_disp_stage_t *st)
{
    stage_reset(st, "invert", process_invert);
}

// ── fill ──
static bool process_fill(nc_disp_stage_t *st, nc_disp_frame_t *f, uint8_t *payload)
{
    if (st == NULL || f == NULL || payload == NULL) {
        return false;
    }
    const uint32_t px = f->bytes / 2u;
    for (uint32_t i = 0; i < px; i++) {
        wr565(payload + i * 2u, st->p.fill.color, f->fmt);
    }
    return true;
}

void nc_disp_stage_fill(nc_disp_stage_t *st, uint16_t color)
{
    stage_reset(st, "fill", process_fill);
    if (st != NULL) {
        st->p.fill.color = color;
    }
}

// ── border：只畫「畫面邊緣」；frame 座標係 view space ──
static bool process_border(nc_disp_stage_t *st, nc_disp_frame_t *f, uint8_t *payload)
{
    if (st == NULL || f == NULL || payload == NULL || f->w == 0 || f->h == 0) {
        return false;
    }
    const uint16_t bw = st->p.border.width ? st->p.border.width : 1;
    const uint16_t sw = st->p.border.screen_w;
    const uint16_t sh = st->p.border.screen_h;
    if (sw == 0 || sh == 0) {
        return false;
    }
    for (uint32_t ty = 0; ty < f->h; ty++) {
        for (uint32_t tx = 0; tx < f->w; tx++) {
            const uint32_t vx = f->x + tx;
            const uint32_t vy = f->y + ty;
            const bool edge = (vx < bw) || (vy < bw) ||
                              (vx + bw >= sw) || (vy + bw >= sh);
            if (edge) {
                wr565(payload + (ty * f->w + tx) * 2u, st->p.border.color, f->fmt);
            }
        }
    }
    return true;
}

void nc_disp_stage_border(nc_disp_stage_t *st, uint16_t color, uint8_t width,
                          uint16_t screen_w, uint16_t screen_h)
{
    stage_reset(st, "border", process_border);
    if (st != NULL) {
        st->p.border.color = color;
        st->p.border.width = (width == 0) ? 1 : width;
        st->p.border.screen_w = screen_w;
        st->p.border.screen_h = screen_h;
    }
}

// ── overlay：alpha 混合 RGB565 layer（view 座標，自動 clip）──
static uint16_t blend565(uint16_t dst, uint16_t src, uint8_t alpha)
{
    const uint32_t a = alpha;
    const uint32_t r = (((src >> 11) & 0x1F) * a + ((dst >> 11) & 0x1F) * (255u - a)) / 255u;
    const uint32_t g = (((src >> 5) & 0x3F) * a + ((dst >> 5) & 0x3F) * (255u - a)) / 255u;
    const uint32_t b = ((src & 0x1F) * a + (dst & 0x1F) * (255u - a)) / 255u;
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static bool process_overlay(nc_disp_stage_t *st, nc_disp_frame_t *f, uint8_t *payload)
{
    if (st == NULL || f == NULL || payload == NULL) {
        return false;
    }
    // alpha 0 或 src NULL = OSD 關閉：no-op（唔可以回 false，否則 pipeline 會當失敗）。
    if (st->p.overlay.src == NULL || st->p.overlay.alpha == 0 ||
        st->p.overlay.w == 0 || st->p.overlay.h == 0) {
        return true;
    }
    const int32_t ox = st->p.overlay.x;
    const int32_t oy = st->p.overlay.y;
    // 先計交集（tile 座標），只掃有 overlap 的像素；大部分 tile 完全唔重疊 → 近乎零成本。
    int32_t x0 = 0, y0 = 0;
    int32_t x1 = (int32_t)f->w, y1 = (int32_t)f->h;
    const int32_t lx0 = ox - (int32_t)f->x;            // overlay 左上喺 tile 座標
    const int32_t ly0 = oy - (int32_t)f->y;
    const int32_t lx1 = lx0 + (int32_t)st->p.overlay.w;
    const int32_t ly1 = ly0 + (int32_t)st->p.overlay.h;
    if (lx0 > x0) {
        x0 = lx0;
    }
    if (ly0 > y0) {
        y0 = ly0;
    }
    if (lx1 < x1) {
        x1 = lx1;
    }
    if (ly1 < y1) {
        y1 = ly1;
    }
    if (x0 >= x1 || y0 >= y1) {
        return true;        // 完全唔重疊
    }
    for (int32_t ty = y0; ty < y1; ty++) {
        for (int32_t tx = x0; tx < x1; tx++) {
            const int32_t sx = tx - lx0;
            const int32_t sy = ty - ly0;
            uint8_t *d = payload + ((uint32_t)ty * f->w + (uint32_t)tx) * 2u;
            const uint16_t s = rd565(st->p.overlay.src +
                                     ((uint32_t)sy * st->p.overlay.w + (uint32_t)sx) * 2u,
                                     st->p.overlay.fmt);
            const uint16_t dv = rd565(d, f->fmt);
            wr565(d, blend565(dv, s, st->p.overlay.alpha), f->fmt);
        }
    }
    return true;
}

void nc_disp_stage_overlay(nc_disp_stage_t *st, const uint8_t *src, uint16_t w, uint16_t h,
                           int16_t x, int16_t y, nc_disp_fmt_t fmt, uint8_t alpha)
{
    stage_reset(st, "overlay", process_overlay);
    if (st != NULL) {
        st->p.overlay.src = src;
        st->p.overlay.w = w;
        st->p.overlay.h = h;
        st->p.overlay.x = x;
        st->p.overlay.y = y;
        st->p.overlay.fmt = (uint8_t)fmt;
        st->p.overlay.alpha = alpha;
    }
}

// ── checksum（逐 byte 加總；debug／驗 buffer）──
static bool process_checksum(nc_disp_stage_t *st, nc_disp_frame_t *f, uint8_t *payload)
{
    if (st == NULL || f == NULL || payload == NULL) {
        return false;
    }
    uint32_t sum = 0;
    for (uint32_t i = 0; i < f->bytes; i++) {
        sum += payload[i];
    }
    st->p.checksum.sum = sum;
    st->p.checksum.frames++;
    return true;
}

void nc_disp_stage_checksum(nc_disp_stage_t *st)
{
    stage_reset(st, "checksum", process_checksum);
}

bool nc_disp_stage_run(nc_disp_stage_t *st, nc_disp_frame_t *f, uint8_t *payload)
{
    if (st == NULL || st->process == NULL) {
        return false;
    }
    return st->process(st, f, payload);
}

uint32_t nc_disp_stage_checksum_value(const nc_disp_stage_t *st)
{
    if (st == NULL) {
        return 0;
    }
    return st->p.checksum.sum;
}

const char *nc_disp_stage_name(const nc_disp_stage_t *st)
{
    return (st != NULL) ? st->name : "?";
}
