// comp_test.c — player compositor 核心（nc_player_comp.c）host test。
//
// 純 C17、零 IDF／LVGL。覆蓋：
//   1) init／channel table／owner／kind／snapshot flags
//   2) 單一 fullscreen opaque video → DIRECT（LE／BE、零 copy、input 未改）
//   3) 單一 partial opaque → DIRECT 原 rect；stride>w*2／負座標 clip → BLEND
//   4) 單一半透明 → BLEND：背景＋alpha blend 逐 pixel
//   5) 2 層 z-order／z 反轉／full-canvas opaque 遮擋（UI 蓋 video、video 蓋 UI）
//   6) 3 層混合：BE／LE、stride>w*2、負座標＋超界 clip、buffer guard
//   7) hidden：alpha=0／完全喺畫布外／手動無效 layer
//   8) 多個唔重疊 → BLEND（背景＋兩層）
//   9) error paths：out_cap 太細、canvas 0／太大、channel_set 無效 layer
//  10) 自訂背景色、build 重用 buffer 清舊內容
//  11) snapshot／plan counts、layers z order、seq、packed inputs
//  12) 頂層 full-canvas opaque 上面再加 partial overlay（低層 hidden）
#include "nc_player_comp.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

static int g_checks;
static int g_fail;

static void check(bool cond, const char *name)
{
    g_checks++;
    if (cond) {
        printf("  PASS %s\n", name);
    } else {
        g_fail++;
        printf("  FAIL %s\n", name);
    }
}

static void section(const char *name)
{
    printf("\n[%s]\n", name);
}

// ── 細工具 ───────────────────────────────────────────────────────────

#define COL_RED   0xF800u
#define COL_GREEN 0x07E0u
#define COL_BLUE  0x001Fu
#define COL_WHITE 0xFFFFu
#define COL_BLACK 0x0000u
#define COL_BG    0x1234u

static void put_le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

static void put_be(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFu);
}

static uint16_t get_le(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint16_t get_be(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint16_t out_px(const uint8_t *buf, int w, int x, int y)
{
    return get_le(buf + ((size_t)y * (size_t)w + (size_t)x) * 2u);
}

static uint16_t ref_blend(uint16_t dst, uint16_t src, uint8_t alpha)
{
    const uint32_t a = alpha;
    const uint32_t ia = 255u - a;
    const uint32_t r = ((((uint32_t)(src >> 11) & 0x1Fu) * a +
                         ((uint32_t)(dst >> 11) & 0x1Fu) * ia) / 255u);
    const uint32_t g = ((((uint32_t)(src >> 5) & 0x3Fu) * a +
                         ((uint32_t)(dst >> 5) & 0x3Fu) * ia) / 255u);
    const uint32_t b = ((((uint32_t)src & 0x1Fu) * a +
                         ((uint32_t)dst & 0x1Fu) * ia) / 255u);
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static nc_comp_layer_t mk_layer(const uint8_t *px, uint16_t w, uint16_t h, uint16_t stride,
                                int16_t x, int16_t y, uint8_t fmt, uint8_t alpha, uint8_t z)
{
    nc_comp_layer_t l;
    memset(&l, 0, sizeof(l));
    l.px = px;
    l.w = w;
    l.h = h;
    l.stride = stride;
    l.x = x;
    l.y = y;
    l.fmt = fmt;
    l.alpha = alpha;
    l.z = z;
    return l;
}

static void fill_le(uint8_t *buf, int w, int h, uint16_t stride, uint16_t color)
{
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            put_le(buf + (size_t)y * stride + (size_t)x * 2u, color);
        }
    }
}

static bool guard_ok(const uint8_t *lo, size_t lo_n, const uint8_t *hi, size_t hi_n,
                     uint8_t val)
{
    for (size_t i = 0; i < lo_n; i++) {
        if (lo[i] != val) {
            return false;
        }
    }
    for (size_t i = 0; i < hi_n; i++) {
        if (hi[i] != val) {
            return false;
        }
    }
    return true;
}

static int count_not_color(const uint8_t *buf, int w, int h, uint16_t color)
{
    int n = 0;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            if (out_px(buf, w, x, y) != color) {
                n++;
            }
        }
    }
    return n;
}

static int count_color(const uint8_t *buf, int w, int h, uint16_t color)
{
    int n = 0;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            if (out_px(buf, w, x, y) == color) {
                n++;
            }
        }
    }
    return n;
}

// guarded buffer types：前後 16-byte canary，中間係精確 data 長度。
typedef struct {
    uint8_t lo[16];
    uint8_t data[20];
    uint8_t hi[16];
} guard20_t;

typedef struct {
    uint8_t lo[16];
    uint8_t data[24];
    uint8_t hi[16];
} guard24_t;

typedef struct {
    uint8_t lo[16];
    uint8_t data[30];
    uint8_t hi[16];
} guard30_t;

typedef struct {
    uint8_t lo[16];
    uint8_t data[32];
    uint8_t hi[16];
} guard32_t;

typedef struct {
    uint8_t lo[16];
    uint8_t data[60];
    uint8_t hi[16];
} guard60_t;

int main(void)
{
    // ════════════════════════════════════════════════════════════════
    section("1) init／channel table／owner／kind／snapshot flags");
    {
        nc_player_comp_t c0;
        memset(&c0, 0xAA, sizeof(c0));
        nc_player_comp_init(&c0);
        check(nc_player_comp_channel_count(&c0) == 0 &&
              nc_player_comp_resource_count(&c0) == 0 && c0.next_seq == 0u,
              "init：清空（counts=0、next_seq=0）");
        check(nc_player_comp_channel_count(NULL) == 0 &&
              nc_player_comp_resource_count(NULL) == 0,
              "NULL comp：counts=0");
        nc_comp_plan_t p0;
        check(nc_player_comp_plan(&c0, 4, 4, &p0) && p0.mode == NC_COMP_MODE_NONE &&
              p0.n_channels == 0 && p0.n_resources == 0 && p0.n_visible == 0 &&
              p0.n_hidden == 0 && p0.n_layers == 0 && p0.out_px == NULL &&
              p0.out_bytes == 0 && p0.out_w == 0 && p0.out_h == 0 &&
              p0.canvas_w == 4 && p0.canvas_h == 4 && p0.bg565 == 0,
              "init：空 comp plan → NONE（out 欄位零）");

        check(nc_player_comp_channel_request(NULL, NC_COMP_KIND_VIDEO, "x") == -1,
              "request(NULL c) = -1");
        check(nc_player_comp_channel_request(&c0, NC_COMP_KIND_NONE, "x") == -1,
              "request(kind=0) 拒絕");
        check(nc_player_comp_channel_request(&c0, NC_COMP_KIND_MAX, "x") == -1,
              "request(kind=MAX) 拒絕");
        check(nc_player_comp_channel_request(&c0, 0xFF, "x") == -1,
              "request(kind=255) 拒絕");

        nc_player_comp_t c;
        nc_player_comp_init(&c);
        int ch0 = nc_player_comp_channel_request(&c, NC_COMP_KIND_VIDEO, "video");
        int ch1 = nc_player_comp_channel_request(&c, NC_COMP_KIND_UI, "lvgl-ui");
        int ch2 = nc_player_comp_channel_request(&c, NC_COMP_KIND_PIXEL, "pixel");
        int ch3 = nc_player_comp_channel_request(&c, NC_COMP_KIND_EXTRA, "extra");
        check(ch0 == 0 && ch1 == 1 && ch2 == 2 && ch3 == 3,
              "request 順序 0..3");
        check(nc_player_comp_channel_count(&c) == 4 &&
              nc_player_comp_resource_count(&c) == 0,
              "counts：4 channels／0 resources");
        int ch4 = nc_player_comp_channel_request(&c, NC_COMP_KIND_EXTRA,
                                                 "0123456789ABCDEFGHIJ");
        int ch5 = nc_player_comp_channel_request(&c, NC_COMP_KIND_EXTRA, NULL);
        check(ch4 == 4 && ch5 == 5, "request 到第 5／6 slot");
        check(nc_player_comp_channel_request(&c, NC_COMP_KIND_VIDEO, "overflow") == -1,
              "table 滿（6）回 -1");
        check(nc_player_comp_channel_count(&c) == 6, "channel_count=6");

        nc_comp_input_t in;
        check(nc_player_comp_channel_get(&c, 0, &in) && in.channel == 0 &&
              in.kind == NC_COMP_KIND_VIDEO &&
              in.flags == NC_COMP_INPUT_REQUESTED &&
              strcmp(in.owner, "video") == 0 && in.px == NULL && in.w == 0,
              "channel_get(0)：REQUESTED／kind／owner");
        check(nc_player_comp_channel_get(&c, 1, &in) &&
              in.kind == NC_COMP_KIND_UI && strcmp(in.owner, "lvgl-ui") == 0,
              "channel_get(1)：UI／owner");
        check(nc_player_comp_channel_get(&c, 4, &in) &&
              strlen(in.owner) == NC_COMP_OWNER_MAX - 1u &&
              strcmp(in.owner, "0123456789ABCDE") == 0,
              "owner 截斷到 15 字元＋NUL");
        check(nc_player_comp_channel_get(&c, 5, &in) && in.owner[0] == '\0',
              "owner=NULL 安全（空字串）");
        check(!nc_player_comp_channel_get(&c, -1, &in) &&
              !nc_player_comp_channel_get(&c, 6, &in) &&
              !nc_player_comp_channel_get(&c, 0, NULL) &&
              !nc_player_comp_channel_get(NULL, 0, &in),
              "channel_get 無效 ch／NULL out 回 false");

        check(strcmp(nc_player_comp_kind_name(NC_COMP_KIND_NONE), "none") == 0 &&
              strcmp(nc_player_comp_kind_name(NC_COMP_KIND_VIDEO), "video") == 0 &&
              strcmp(nc_player_comp_kind_name(NC_COMP_KIND_UI), "ui") == 0 &&
              strcmp(nc_player_comp_kind_name(NC_COMP_KIND_PIXEL), "pixel") == 0 &&
              strcmp(nc_player_comp_kind_name(NC_COMP_KIND_EXTRA), "extra") == 0 &&
              strcmp(nc_player_comp_kind_name(5), "unknown") == 0 &&
              strcmp(nc_player_comp_kind_name(255), "unknown") == 0,
              "kind_name：none／video／ui／pixel／extra／unknown");

        check(nc_player_comp_channel_release(&c, 2), "release(2) true");
        check(!nc_player_comp_channel_release(&c, 2), "release(2) 第二次 false");
        check(!nc_player_comp_channel_release(&c, -1) &&
              !nc_player_comp_channel_release(&c, 6) &&
              !nc_player_comp_channel_release(NULL, 0),
              "release 無效 ch false");
        check(nc_player_comp_channel_count(&c) == 5, "release 後 channel_count=5");
        int r2 = nc_player_comp_channel_request(&c, NC_COMP_KIND_UI, "reuse");
        check(r2 == 2 && nc_player_comp_channel_get(&c, r2, &in) &&
              in.kind == NC_COMP_KIND_UI && strcmp(in.owner, "reuse") == 0 &&
              in.flags == NC_COMP_INPUT_REQUESTED,
              "release 後重用 slot 2（kind／owner 更新）");

        // channel_set／get：descriptor、有效 stride、kind／channel 由 slot 填、seq 自動配
        nc_player_comp_t c2;
        nc_player_comp_init(&c2);
        int s0 = nc_player_comp_channel_request(&c2, NC_COMP_KIND_VIDEO, "video");
        int s1 = nc_player_comp_channel_request(&c2, NC_COMP_KIND_UI, "lvgl-ui");
        int s2 = nc_player_comp_channel_request(&c2, NC_COMP_KIND_EXTRA, "extra");
        int s3 = nc_player_comp_channel_request(&c2, NC_COMP_KIND_PIXEL, "pixel");
        check(s0 == 0 && s1 == 1 && s2 == 2 && s3 == 3,
              "c2：channel request 0..3");
        uint8_t px16[16];
        memset(px16, 0x5A, sizeof(px16));
        nc_comp_layer_t la = mk_layer(px16, 2, 2, 0, 7, -3, NC_COMP_FMT_RGB565_LE, 255, 2);
        check(nc_player_comp_channel_set(&c2, s0, &la), "channel_set(0) true");
        nc_comp_input_t g;
        check(nc_player_comp_channel_get(&c2, s0, &g) && g.channel == 0 &&
              g.kind == NC_COMP_KIND_VIDEO &&
              g.flags == (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER) &&
              g.w == 2 && g.h == 2 && g.stride == 4 && g.x == 7 && g.y == -3 &&
              g.fmt == NC_COMP_FMT_RGB565_LE && g.alpha == 255 && g.z == 2 &&
              g.seq == 1u && g.px == px16 && strcmp(g.owner, "video") == 0,
              "channel_get：layer 欄位／flags／owner／stride=4／seq=1");
        check(nc_player_comp_resource_count(&c2) == 1 &&
              nc_player_comp_channel_count(&c2) == 4,
              "set 後 resource_count=1／channel_count=4");
        nc_comp_layer_t lb = mk_layer(px16, 2, 2, 0, 1, 2, NC_COMP_FMT_RGB565_BE, 128, 3);
        lb.kind = 9;
        lb.channel = 9;
        check(nc_player_comp_channel_set(&c2, s1, &lb), "channel_set(1) true");
        check(nc_player_comp_channel_get(&c2, s1, &g) &&
              g.kind == NC_COMP_KIND_UI && g.channel == 1 &&
              g.fmt == NC_COMP_FMT_RGB565_BE && g.alpha == 128 && g.z == 3 &&
              g.seq == 2u,
              "channel_set：kind／channel 由 slot 填、caller 值忽略、seq=2");
        nc_comp_layer_t lx = mk_layer(px16, 2, 2, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 255, 0);
        lx.seq = 42u;
        check(nc_player_comp_channel_set(&c2, s2, &lx), "channel_set(2) true（explicit seq）");
        check(nc_player_comp_channel_get(&c2, s2, &g) && g.seq == 42u,
              "explicit seq=42 保留");
        nc_comp_layer_t lp = mk_layer(px16, 2, 2, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 255, 0);
        check(nc_player_comp_channel_set(&c2, s3, &lp) &&
              nc_player_comp_channel_get(&c2, s3, &g) && g.seq == 3u,
              "自動 seq 繼續遞增（3，唔受 explicit seq 影響）");

        check(nc_player_comp_channel_clear(&c2, s0), "channel_clear(0) true");
        check(nc_player_comp_channel_get(&c2, s0, &g) &&
              g.flags == NC_COMP_INPUT_REQUESTED && g.w == 0 && g.h == 0 &&
              g.stride == 0 && g.px == NULL && g.seq == 0 && g.alpha == 0 && g.z == 0,
              "channel_clear：channel 仍 requested、layer 欄位清空");
        check(nc_player_comp_channel_count(&c2) == 4 &&
              nc_player_comp_resource_count(&c2) == 3,
              "channel_clear 後 channel_count=4／resource_count=3");
        check(nc_player_comp_channel_clear(&c2, s0),
              "channel_clear 已清再 call 仍 true（channel used）");
        check(!nc_player_comp_channel_clear(&c2, -1) &&
              !nc_player_comp_channel_clear(&c2, 6) &&
              !nc_player_comp_channel_clear(&c2, 5),
              "channel_clear 無效 ch false");
        nc_player_comp_clear_layers(&c2);
        check(nc_player_comp_channel_count(&c2) == 4 &&
              nc_player_comp_resource_count(&c2) == 0,
              "clear_layers：清晒 has_layer、channel 保留");
        check(nc_player_comp_channel_get(&c2, s1, &g) &&
              g.flags == NC_COMP_INPUT_REQUESTED,
              "clear_layers 後 flags 只剩 REQUESTED");

        check(nc_player_comp_channel_release(&c2, s3), "release(s3) true");
        check(!nc_player_comp_channel_get(&c2, s3, &g), "release 後 channel_get false");
        check(!nc_player_comp_channel_release(&c2, s3), "release 同 slot 第二次 false");
        check(nc_player_comp_channel_count(&c2) == 3, "release 後 channel_count=3");
        int s3b = nc_player_comp_channel_request(&c2, NC_COMP_KIND_UI, "reuse");
        check(s3b == s3 && nc_player_comp_channel_get(&c2, s3b, &g) &&
              g.kind == NC_COMP_KIND_UI && strcmp(g.owner, "reuse") == 0 &&
              g.flags == NC_COMP_INPUT_REQUESTED,
              "release 後 slot 重用（kind／owner 更新）");
        lb = mk_layer(px16, 2, 2, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 255, 0);
        check(nc_player_comp_channel_set(&c2, s1, &lb), "set s1");
        check(nc_player_comp_channel_release(&c2, s1), "release s1（有 layer）");
        check(!nc_player_comp_channel_get(&c2, s1, &g),
              "release 清 slot（含 layer）");
        int s1b = nc_player_comp_channel_request(&c2, NC_COMP_KIND_VIDEO, "again");
        check(s1b == s1 && nc_player_comp_channel_get(&c2, s1b, &g) &&
              g.flags == NC_COMP_INPUT_REQUESTED && g.px == NULL,
              "re-request slot 冇殘留 layer");

        // snapshot flags
        nc_player_comp_t c3;
        nc_player_comp_init(&c3);
        int cv = nc_player_comp_channel_request(&c3, NC_COMP_KIND_VIDEO, "video");
        int cu = nc_player_comp_channel_request(&c3, NC_COMP_KIND_UI, "ui");
        int cx = nc_player_comp_channel_request(&c3, NC_COMP_KIND_EXTRA, "idle");
        uint8_t v8[8 * 8 * 2];
        uint8_t u8[8 * 8 * 2];
        fill_le(v8, 8, 8, 16, 0x1111);
        fill_le(u8, 8, 8, 16, 0x2222);
        nc_comp_layer_t lv = mk_layer(v8, 8, 8, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 255, 0);
        nc_comp_layer_t lu = mk_layer(u8, 8, 8, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 0, 1);
        check(nc_player_comp_channel_set(&c3, cv, &lv) &&
              nc_player_comp_channel_set(&c3, cu, &lu),
              "snapshot 前置：video opaque＋UI alpha0");
        nc_comp_snapshot_t snap;
        memset(&snap, 0xCC, sizeof(snap));
        nc_player_comp_snapshot(&c3, 8, 8, &snap);
        check(snap.n_channels == 3 && snap.n_resources == 2 &&
              snap.n_visible == 1 && snap.n_hidden == 1,
              "snapshot(8x8)：channels=3／resources=2／visible=1／hidden=1");
        check(snap.inputs[0].channel == 0 && snap.inputs[0].kind == NC_COMP_KIND_VIDEO &&
              snap.inputs[0].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER | NC_COMP_INPUT_VISIBLE) &&
              snap.inputs[0].w == 8 && snap.inputs[0].h == 8 &&
              snap.inputs[0].stride == 16 && snap.inputs[0].seq == 1u &&
              snap.inputs[0].px == v8 && strcmp(snap.inputs[0].owner, "video") == 0,
              "snapshot inputs[0]：video VISIBLE＋欄位");
        check(snap.inputs[1].channel == 1 && snap.inputs[1].kind == NC_COMP_KIND_UI &&
              snap.inputs[1].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER | NC_COMP_INPUT_HIDDEN) &&
              snap.inputs[1].alpha == 0 && snap.inputs[1].px == u8 &&
              snap.inputs[1].seq == 2u && strcmp(snap.inputs[1].owner, "ui") == 0,
              "snapshot inputs[1]：UI alpha0 → HIDDEN");
        check(snap.inputs[2].channel == 2 && snap.inputs[2].kind == NC_COMP_KIND_EXTRA &&
              snap.inputs[2].flags == NC_COMP_INPUT_REQUESTED &&
              snap.inputs[2].px == NULL && snap.inputs[2].w == 0 &&
              strcmp(snap.inputs[2].owner, "idle") == 0,
              "snapshot inputs[2]：requested only（無 layer）");
        nc_player_comp_snapshot(&c3, 0, 0, &snap);
        check(snap.n_channels == 3 && snap.n_resources == 2 &&
              snap.n_visible == 0 && snap.n_hidden == 0 &&
              snap.inputs[0].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER) &&
              snap.inputs[1].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER) &&
              snap.inputs[2].flags == NC_COMP_INPUT_REQUESTED,
              "snapshot(canvas 0)：只報 REQUESTED／HAS_LAYER、visible/hidden=0");
        (void)cx;
    }

    // ════════════════════════════════════════════════════════════════
    section("2) 單一 fullscreen opaque video → DIRECT（LE／BE）");
    {
        enum { VW = 8, VH = 8, VB = VW * VH * 2 };
        uint8_t vid[VB];
        for (int i = 0; i < VW * VH; i++) {
            put_le(vid + (size_t)i * 2u, (uint16_t)(0x1000u + (uint16_t)i));
        }
        uint8_t vid_copy[VB];
        memcpy(vid_copy, vid, sizeof(vid));

        nc_player_comp_t c;
        nc_player_comp_init(&c);
        int rv = nc_player_comp_channel_request(&c, NC_COMP_KIND_VIDEO, "player-video");
        nc_comp_layer_t lv = mk_layer(vid, VW, VH, 16, 0, 0, NC_COMP_FMT_RGB565_LE, 255, 0);
        check(nc_player_comp_channel_set(&c, rv, &lv), "LE：set fullscreen video（stride=w*2）");
        nc_comp_plan_t p;
        check(nc_player_comp_plan(&c, VW, VH, &p), "LE：plan true");
        check(p.mode == NC_COMP_MODE_DIRECT && p.n_channels == 1 &&
              p.n_resources == 1 && p.n_visible == 1 && p.n_hidden == 0 &&
              p.n_layers == 1,
              "LE：DIRECT／counts=1/1/1/0");
        check(p.out_px == vid, "LE：out_px == caller pointer（零 copy）");
        check(p.out_x == 0 && p.out_y == 0 && p.out_w == VW && p.out_h == VH &&
              p.out_fmt == NC_COMP_FMT_RGB565_LE && p.out_bytes == VB,
              "LE：rect／fmt／bytes 正確");
        check(p.canvas_w == VW && p.canvas_h == VH && p.bg565 == 0 &&
              p.layers[0].px == vid && p.layers[0].kind == NC_COMP_KIND_VIDEO &&
              p.layers[0].channel == (uint8_t)rv && p.layers[0].stride == 16 &&
              p.layers[0].seq == 1u,
              "LE：canvas／bg565=0／plan layer descriptor");
        check(memcmp(vid, vid_copy, sizeof(vid)) == 0, "LE：plan 後 input buffer 未改");

        uint8_t direct_out[VB];
        memset(direct_out, 0xEE, sizeof(direct_out));
        check(nc_player_comp_render_plan(&p, direct_out, sizeof(direct_out), 0x1234),
              "LE：render_plan(DIRECT) true");
        check(p.out_px == vid && p.out_fmt == NC_COMP_FMT_RGB565_LE,
              "LE：render 後 out_px／fmt 不變");
        check(memcmp(vid, vid_copy, sizeof(vid)) == 0, "LE：render 後 input buffer 未改");
        {
            bool untouched = true;
            for (size_t i = 0; i < sizeof(direct_out); i++) {
                if (direct_out[i] != 0xEE) {
                    untouched = false;
                }
            }
            check(untouched, "LE：render_plan(DIRECT) 唔郁 caller out_buf");
        }

        nc_comp_plan_t bp;
        check(nc_player_comp_build(&c, VW, VH, NULL, 0, 0x1234, &bp),
              "LE：build DIRECT（out_buf=NULL／cap=0）true");
        check(bp.mode == NC_COMP_MODE_DIRECT && bp.out_px == vid &&
              bp.out_w == VW && bp.out_h == VH && bp.out_fmt == NC_COMP_FMT_RGB565_LE &&
              bp.out_bytes == VB,
              "LE：build 回 DIRECT 原 pointer／rect／fmt／bytes");
        check(memcmp(vid, vid_copy, sizeof(vid)) == 0, "LE：build 後 input buffer 未改");

        // BE fullscreen opaque → DIRECT，保留 BE fmt
        uint8_t vid_be[VB];
        for (int i = 0; i < VW * VH; i++) {
            put_be(vid_be + (size_t)i * 2u, (uint16_t)(0x2000u + (uint16_t)i));
        }
        uint8_t vid_be_copy[VB];
        memcpy(vid_be_copy, vid_be, sizeof(vid_be));
        nc_player_comp_init(&c);
        rv = nc_player_comp_channel_request(&c, NC_COMP_KIND_VIDEO, "be-video");
        lv = mk_layer(vid_be, VW, VH, 0, 0, 0, NC_COMP_FMT_RGB565_BE, 255, 0);
        check(nc_player_comp_channel_set(&c, rv, &lv), "BE：set fullscreen video");
        check(nc_player_comp_plan(&c, VW, VH, &p), "BE：plan true");
        check(p.mode == NC_COMP_MODE_DIRECT && p.out_px == vid_be &&
              p.out_x == 0 && p.out_y == 0 && p.out_w == VW && p.out_h == VH &&
              p.out_fmt == NC_COMP_FMT_RGB565_BE && p.out_bytes == VB &&
              p.layers[0].fmt == NC_COMP_FMT_RGB565_BE && p.layers[0].stride == 16,
              "BE：DIRECT 保留 BE fmt／pointer／rect／bytes");
        check(nc_player_comp_render_plan(&p, NULL, 0, 0), "BE：render_plan(DIRECT) true");
        check(p.out_px == vid_be && p.out_fmt == NC_COMP_FMT_RGB565_BE,
              "BE：render 後 fmt 仍係 BE");
        check(nc_player_comp_build(&c, VW, VH, NULL, 0, 0, &bp) &&
              bp.mode == NC_COMP_MODE_DIRECT && bp.out_px == vid_be &&
              bp.out_fmt == NC_COMP_FMT_RGB565_BE && bp.out_bytes == VB,
              "BE：build DIRECT 保留 BE fmt／pointer");
        check(memcmp(vid_be, vid_be_copy, sizeof(vid_be)) == 0,
              "BE：plan／render／build 後 input buffer 未改");
    }

    // ════════════════════════════════════════════════════════════════
    section("3) 單一 partial opaque layer → DIRECT 原 rect／pointer；clip／stride → BLEND");
    {
        uint8_t pbuf[3 * 2 * 2];
        for (int i = 0; i < 6; i++) {
            put_le(pbuf + (size_t)i * 2u, (uint16_t)(0x3000u + (uint16_t)i));
        }
        uint8_t pbuf_copy[sizeof(pbuf)];
        memcpy(pbuf_copy, pbuf, sizeof(pbuf));

        nc_player_comp_t c;
        nc_player_comp_init(&c);
        int rv = nc_player_comp_channel_request(&c, NC_COMP_KIND_VIDEO, "v");
        nc_comp_layer_t l = mk_layer(pbuf, 3, 2, 0, 2, 3, NC_COMP_FMT_RGB565_LE, 255, 0);
        check(nc_player_comp_channel_set(&c, rv, &l), "set 3x2 partial opaque video");
        nc_comp_plan_t p;
        check(nc_player_comp_plan(&c, 8, 8, &p), "plan true");
        check(p.mode == NC_COMP_MODE_DIRECT && p.n_visible == 1 && p.n_hidden == 0 &&
              p.n_layers == 1,
              "partial opaque → DIRECT、1 visible");
        check(p.out_px == pbuf, "out_px == caller pointer（零 copy）");
        check(p.out_x == 2 && p.out_y == 3 && p.out_w == 3 && p.out_h == 2 &&
              p.out_fmt == NC_COMP_FMT_RGB565_LE &&
              p.out_bytes == (uint32_t)(3 * 2 * 2),
              "DIRECT 保留原 rect／fmt／bytes=12");
        check(p.layers[0].px == pbuf && p.layers[0].x == 2 && p.layers[0].y == 3 &&
              p.layers[0].stride == 6,
              "plan layer：原 pointer／rect／有效 stride=6");
        check(nc_player_comp_render_plan(&p, NULL, 0, 0), "render_plan(DIRECT) true");
        check(p.out_px == pbuf && memcmp(pbuf, pbuf_copy, sizeof(pbuf)) == 0,
              "DIRECT：out_px 不變、input buffer 未改");
        nc_comp_plan_t bp;
        check(nc_player_comp_build(&c, 8, 8, NULL, 0, 0, &bp) &&
              bp.mode == NC_COMP_MODE_DIRECT && bp.out_px == pbuf &&
              bp.out_x == 2 && bp.out_y == 3 && bp.out_w == 3 && bp.out_h == 2 &&
              bp.out_bytes == 12,
              "build DIRECT：原 rect／pointer");
        check(memcmp(pbuf, pbuf_copy, sizeof(pbuf)) == 0, "build 後 buffer 未改");

        // BE partial opaque（stride==w*2、無 clip）→ DIRECT 保留 BE
        uint8_t bbuf[12];
        for (int i = 0; i < 6; i++) {
            put_be(bbuf + (size_t)i * 2u, (uint16_t)(0x3100u + (uint16_t)i));
        }
        uint8_t bbuf_copy[sizeof(bbuf)];
        memcpy(bbuf_copy, bbuf, sizeof(bbuf));
        nc_player_comp_init(&c);
        rv = nc_player_comp_channel_request(&c, NC_COMP_KIND_PIXEL, "pxpipe");
        l = mk_layer(bbuf, 3, 2, 0, 2, 3, NC_COMP_FMT_RGB565_BE, 255, 0);
        check(nc_player_comp_channel_set(&c, rv, &l), "set 3x2 partial opaque BE pixel");
        check(nc_player_comp_plan(&c, 8, 8, &p) && p.mode == NC_COMP_MODE_DIRECT &&
              p.out_px == bbuf && p.out_x == 2 && p.out_y == 3 &&
              p.out_w == 3 && p.out_h == 2 && p.out_fmt == NC_COMP_FMT_RGB565_BE &&
              p.out_bytes == 12 && p.layers[0].stride == 6,
              "partial opaque BE → DIRECT 保留 BE fmt");
        check(nc_player_comp_build(&c, 8, 8, NULL, 0, 0, &bp) &&
              bp.mode == NC_COMP_MODE_DIRECT && bp.out_px == bbuf &&
              bp.out_fmt == NC_COMP_FMT_RGB565_BE,
              "build partial BE → DIRECT BE");
        check(memcmp(bbuf, bbuf_copy, sizeof(bbuf)) == 0, "BE partial buffer 未改");

        // stride > w*2（單層 opaque partial）→ BLEND
        uint8_t sbuf[2 * 8];   // w=3,h=2,stride=8；每行前 6 bytes 像素、後 2 bytes padding
        memset(sbuf, 0xEE, sizeof(sbuf));
        for (int y = 0; y < 2; y++) {
            for (int x = 0; x < 3; x++) {
                put_le(sbuf + (size_t)y * 8u + (size_t)x * 2u,
                       (uint16_t)(0x4000u + (uint16_t)(y * 10 + x)));
            }
        }
        uint8_t sbuf_copy[sizeof(sbuf)];
        memcpy(sbuf_copy, sbuf, sizeof(sbuf));
        nc_player_comp_init(&c);
        rv = nc_player_comp_channel_request(&c, NC_COMP_KIND_UI, "ui");
        l = mk_layer(sbuf, 3, 2, 8, 2, 3, NC_COMP_FMT_RGB565_LE, 255, 0);
        check(nc_player_comp_channel_set(&c, rv, &l), "set 3x2 stride=8 opaque UI");
        check(nc_player_comp_plan(&c, 8, 8, &p) && p.mode == NC_COMP_MODE_BLEND &&
              p.n_visible == 1 && p.n_hidden == 0 && p.out_px == NULL &&
              p.out_x == 0 && p.out_y == 0 && p.out_w == 8 && p.out_h == 8 &&
              p.out_fmt == NC_COMP_FMT_RGB565_LE && p.out_bytes == 128,
              "stride>w*2 → BLEND、output=canvas");
        uint8_t out[128];
        memset(out, 0x5A, sizeof(out));
        check(nc_player_comp_render_plan(&p, out, sizeof(out), COL_BG),
              "stride>w*2：render true");
        int bad = 0;
        for (int y = 0; y < 8; y++) {
            for (int x = 0; x < 8; x++) {
                uint16_t exp = COL_BG;
                if (x >= 2 && x <= 4 && y >= 3 && y <= 4) {
                    exp = get_le(sbuf + (size_t)(y - 3) * 8u + (size_t)(x - 2) * 2u);
                }
                if (out_px(out, 8, x, y) != exp) {
                    bad++;
                }
            }
        }
        check(bad == 0, "stride>w*2：背景＋逐 pixel 正確（64 px）");
        check(out_px(out, 8, 2, 3) == 0x4000 && out_px(out, 8, 4, 4) == 0x400C &&
              out_px(out, 8, 0, 0) == COL_BG && out_px(out, 8, 7, 7) == COL_BG,
              "stride>w*2：抽樣 pixel／背景");
        check(memcmp(sbuf, sbuf_copy, sizeof(sbuf)) == 0,
              "stride>w*2：padding 0xEE／source 未被改");

        // 單層 opaque 但需要 clip（x=-1）→ BLEND
        uint8_t cbuf[2 * 8];   // w=4,h=2,stride=8
        put_le(cbuf + 0, 0xDEAD);
        put_le(cbuf + 2, 0x1111);
        put_le(cbuf + 4, 0x2222);
        put_le(cbuf + 6, 0x3333);
        put_le(cbuf + 8, 0xBEEF);
        put_le(cbuf + 10, 0x4444);
        put_le(cbuf + 12, 0x5555);
        put_le(cbuf + 14, 0x6666);
        nc_player_comp_init(&c);
        rv = nc_player_comp_channel_request(&c, NC_COMP_KIND_EXTRA, "extra");
        l = mk_layer(cbuf, 4, 2, 8, -1, 0, NC_COMP_FMT_RGB565_LE, 255, 0);
        check(nc_player_comp_channel_set(&c, rv, &l), "set 4x2 opaque layer at x=-1");
        check(nc_player_comp_plan(&c, 5, 2, &p) && p.mode == NC_COMP_MODE_BLEND &&
              p.n_visible == 1 && p.out_px == NULL && p.out_w == 5 && p.out_h == 2 &&
              p.out_bytes == 20,
              "單層 opaque 但 clip → BLEND（out=canvas 5x2）");
        uint8_t out2[20];
        check(nc_player_comp_render_plan(&p, out2, sizeof(out2), COL_BLACK),
              "clip：render true");
        static const uint16_t exp2[2][5] = {
            { 0x1111, 0x2222, 0x3333, COL_BLACK, COL_BLACK },
            { 0x4444, 0x5555, 0x6666, COL_BLACK, COL_BLACK },
        };
        int bad2 = 0;
        for (int y = 0; y < 2; y++) {
            for (int x = 0; x < 5; x++) {
                if (out_px(out2, 5, x, y) != exp2[y][x]) {
                    bad2++;
                }
            }
        }
        check(bad2 == 0, "clip：x=-1 被裁走、右邊補背景（10 px）");
        check(count_color(out2, 5, 2, 0xDEAD) == 0 &&
              count_color(out2, 5, 2, 0xBEEF) == 0,
              "clip：負座標 pixel 冇漏出");
    }

    // ════════════════════════════════════════════════════════════════
    section("4) 單一半透明 → BLEND：背景＋alpha blend 數值");
    {
        uint8_t src[4 * 4 * 2];
        fill_le(src, 4, 4, 8, COL_RED);
        uint8_t src_copy[sizeof(src)];
        memcpy(src_copy, src, sizeof(src));

        nc_player_comp_t c;
        nc_player_comp_init(&c);
        int rv = nc_player_comp_channel_request(&c, NC_COMP_KIND_UI, "ui");
        nc_comp_layer_t l = mk_layer(src, 4, 4, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 128, 0);
        check(nc_player_comp_channel_set(&c, rv, &l), "set 4x4 red α128 layer");
        nc_comp_plan_t p;
        check(nc_player_comp_plan(&c, 4, 4, &p), "plan true");
        check(p.mode == NC_COMP_MODE_BLEND && p.n_visible == 1 && p.n_hidden == 0 &&
              p.n_layers == 1 && p.out_px == NULL && p.out_x == 0 && p.out_y == 0 &&
              p.out_w == 4 && p.out_h == 4 && p.out_fmt == NC_COMP_FMT_RGB565_LE &&
              p.out_bytes == 32,
              "半透明 → BLEND、output=canvas 4x4 LE 32B");
        uint8_t out[32];
        memset(out, 0xA5, sizeof(out));
        check(nc_player_comp_render_plan(&p, out, sizeof(out), 0x001F),
              "render BLEND（bg=0x001F）true");
        check(p.out_px == out && p.out_fmt == NC_COMP_FMT_RGB565_LE &&
              p.out_bytes == 32 && p.bg565 == 0x001F,
              "render 後 plan：out_px=out、fmt=LE、bytes 不變、bg565=0x001F");
        check(count_not_color(out, 4, 4, 0x780F) == 0,
              "0xF800 α128 疊 0x001F → 全部 16 px = 0x780F");
        check(0x780Fu == ref_blend(0x001F, 0xF800, 128),
              "0x780F 符合 blend565 公式（R=15,G=0,B=15）");
        check(memcmp(src, src_copy, sizeof(src)) == 0, "source buffer 未改");

        // 黑 α128 疊白：期望 0x7BEF
        fill_le(src, 4, 4, 8, COL_BLACK);
        l = mk_layer(src, 4, 4, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 128, 0);
        check(nc_player_comp_channel_set(&c, rv, &l), "re-set 4x4 black α128");
        check(nc_player_comp_plan(&c, 4, 4, &p) &&
              nc_player_comp_render_plan(&p, out, sizeof(out), COL_WHITE),
              "black α128 疊 white：render true");
        check(count_not_color(out, 4, 4, 0x7BEF) == 0,
              "0x0000 α128 疊 0xFFFF → 全部 16 px = 0x7BEF");
        check(0x7BEFu == ref_blend(0xFFFF, 0x0000, 128),
              "0x7BEF 符合 blend565 公式（R=15,G=31,B=15）");

        // α254 疊黑：白 → 0xF7DE（逐通道除 255 截斷）
        fill_le(src, 4, 4, 8, COL_WHITE);
        l = mk_layer(src, 4, 4, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 254, 0);
        check(nc_player_comp_channel_set(&c, rv, &l) &&
              nc_player_comp_plan(&c, 4, 4, &p) &&
              nc_player_comp_render_plan(&p, out, sizeof(out), COL_BLACK),
              "white α254 疊 black：render true");
        check(count_not_color(out, 4, 4, 0xF7DE) == 0 &&
              0xF7DEu == ref_blend(COL_BLACK, COL_WHITE, 254),
              "α254 邊界：0xFFFF 疊 0x0000 → 0xF7DE（R=30,G=62,B=30）");
    }

    // ════════════════════════════════════════════════════════════════
    section("5) 2 層 z-order／z 反轉／full-canvas opaque 遮擋");
    {
        enum { W5 = 8, H5 = 8, B5 = W5 * H5 * 2 };
        uint8_t vid[B5];
        fill_le(vid, W5, H5, W5 * 2, COL_BLUE);
        uint8_t vid_copy[B5];
        memcpy(vid_copy, vid, sizeof(vid));
        uint8_t ui[2 * 2 * 2];
        fill_le(ui, 2, 2, 4, COL_RED);
        uint8_t ui_copy[sizeof(ui)];
        memcpy(ui_copy, ui, sizeof(ui));

        // 5a) video z0 + UI overlay α128 z1 → BLEND
        nc_player_comp_t c;
        nc_player_comp_init(&c);
        int cv = nc_player_comp_channel_request(&c, NC_COMP_KIND_VIDEO, "video");
        int cu = nc_player_comp_channel_request(&c, NC_COMP_KIND_UI, "lvgl-ui");
        nc_comp_layer_t lv = mk_layer(vid, W5, H5, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 255, 0);
        nc_comp_layer_t lu = mk_layer(ui, 2, 2, 0, 2, 2, NC_COMP_FMT_RGB565_LE, 128, 1);
        check(nc_player_comp_channel_set(&c, cv, &lv) &&
              nc_player_comp_channel_set(&c, cu, &lu),
              "5a：set video z0＋UI overlay z1 α128");
        nc_comp_plan_t p;
        check(nc_player_comp_plan(&c, W5, H5, &p), "5a：plan true");
        check(p.mode == NC_COMP_MODE_BLEND && p.n_channels == 2 &&
              p.n_resources == 2 && p.n_visible == 2 && p.n_hidden == 0 &&
              p.n_layers == 2,
              "5a：2 visible → BLEND、hidden=0");
        check(p.layers[0].channel == 0 && p.layers[0].z == 0 &&
              p.layers[1].channel == 1 && p.layers[1].z == 1,
              "5a：layers z 升序（video → UI）");
        uint8_t out[B5];
        memset(out, 0xEE, sizeof(out));
        check(nc_player_comp_render_plan(&p, out, sizeof(out), COL_WHITE),
              "5a：render true（bg 0xFFFF 被 video 蓋）");
        int bad = 0;
        for (int y = 0; y < H5; y++) {
            for (int x = 0; x < W5; x++) {
                const uint16_t exp = (x >= 2 && x <= 3 && y >= 2 && y <= 3)
                                         ? 0x780F : COL_BLUE;
                if (out_px(out, W5, x, y) != exp) {
                    bad++;
                }
            }
        }
        check(bad == 0,
              "5a：overlay 內 4 px = 0x780F、其餘 60 px = video 0x001F");
        check(count_color(out, W5, H5, COL_WHITE) == 0,
              "5a：bg 0xFFFF 完全被 opaque video 蓋住");
        check(count_color(out, W5, H5, 0x780F) == 4,
              "5a：overlay 覆蓋範圍精準 2x2");
        check(memcmp(vid, vid_copy, sizeof(vid)) == 0 &&
              memcmp(ui, ui_copy, sizeof(ui)) == 0,
              "5a：兩層 source 未改");

        // 5b) z 反轉：video z1 蓋住 UI z0 → DIRECT video、UI hidden
        lv.z = 1;
        lu.z = 0;
        check(nc_player_comp_channel_set(&c, cv, &lv) &&
              nc_player_comp_channel_set(&c, cu, &lu),
              "5b：z 反轉 re-set（video z1／UI z0）");
        check(nc_player_comp_plan(&c, W5, H5, &p) && p.mode == NC_COMP_MODE_DIRECT &&
              p.n_visible == 1 && p.n_hidden == 1 && p.n_layers == 1,
              "5b：video 蓋註冊較低 UI → DIRECT（1 visible／1 hidden）");
        check(p.out_px == vid && p.out_x == 0 && p.out_y == 0 &&
              p.out_w == W5 && p.out_h == H5 && p.out_fmt == NC_COMP_FMT_RGB565_LE &&
              p.out_bytes == B5 && p.layers[0].channel == 0 &&
              p.layers[0].kind == NC_COMP_KIND_VIDEO,
              "5b：DIRECT video 原 pointer／rect／bytes");
        uint8_t out2[B5];
        memset(out2, 0xEE, sizeof(out2));
        check(nc_player_comp_render_plan(&p, out2, sizeof(out2), 0),
              "5b：render DIRECT true");
        check(count_not_color(out2, W5, H5, 0xEEEE) == 0,
              "5b：DIRECT render 唔寫 out_buf");
        nc_comp_snapshot_t snap;
        nc_player_comp_snapshot(&c, W5, H5, &snap);
        check(snap.n_channels == 2 && snap.n_resources == 2 &&
              snap.n_visible == 1 && snap.n_hidden == 1 &&
              snap.inputs[0].channel == 0 &&
              snap.inputs[0].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER | NC_COMP_INPUT_VISIBLE) &&
              snap.inputs[1].channel == 1 &&
              snap.inputs[1].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER | NC_COMP_INPUT_HIDDEN),
              "5b：snapshot flags：video VISIBLE／UI HIDDEN");
        check(memcmp(vid, vid_copy, sizeof(vid)) == 0 && memcmp(ui, ui_copy, sizeof(ui)) == 0,
              "5b：source 未改");

        // 5c) full-canvas opaque UI 蓋 video → DIRECT UI、hidden=1
        uint8_t ui_full[B5];
        fill_le(ui_full, W5, H5, W5 * 2, COL_GREEN);
        uint8_t ui_full_copy[B5];
        memcpy(ui_full_copy, ui_full, sizeof(ui_full));
        nc_player_comp_init(&c);
        cv = nc_player_comp_channel_request(&c, NC_COMP_KIND_VIDEO, "video");
        cu = nc_player_comp_channel_request(&c, NC_COMP_KIND_UI, "lvgl-ui");
        lv = mk_layer(vid, W5, H5, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 255, 0);
        nc_comp_layer_t luf = mk_layer(ui_full, W5, H5, 0, 0, 0,
                                       NC_COMP_FMT_RGB565_LE, 255, 1);
        check(nc_player_comp_channel_set(&c, cv, &lv) &&
              nc_player_comp_channel_set(&c, cu, &luf),
              "5c：set video z0＋full-canvas opaque UI z1");
        check(nc_player_comp_plan(&c, W5, H5, &p) && p.mode == NC_COMP_MODE_DIRECT &&
              p.n_visible == 1 && p.n_hidden == 1 && p.n_layers == 1 &&
              p.out_px == ui_full && p.out_w == W5 && p.out_h == H5 &&
              p.out_bytes == B5 && p.layers[0].channel == 1 &&
              p.layers[0].kind == NC_COMP_KIND_UI,
              "5c：full-canvas opaque UI 蓋 video → DIRECT UI、hidden=1");
        nc_player_comp_snapshot(&c, W5, H5, &snap);
        check(snap.inputs[0].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER | NC_COMP_INPUT_HIDDEN) &&
              snap.inputs[1].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER | NC_COMP_INPUT_VISIBLE),
              "5c：snapshot：video HIDDEN／UI VISIBLE");
        check(memcmp(ui_full, ui_full_copy, sizeof(ui_full)) == 0 &&
              memcmp(vid, vid_copy, sizeof(vid)) == 0,
              "5c：source 未改");

        // 5d) video 蓋 full-canvas opaque UI（video 用 BE → DIRECT 保留 BE）
        uint8_t vid_be[B5];
        for (int i = 0; i < W5 * H5; i++) {
            put_be(vid_be + (size_t)i * 2u, (uint16_t)(0x6000u + (uint16_t)i));
        }
        uint8_t vid_be_copy[B5];
        memcpy(vid_be_copy, vid_be, sizeof(vid_be));
        nc_player_comp_init(&c);
        cv = nc_player_comp_channel_request(&c, NC_COMP_KIND_VIDEO, "video");
        cu = nc_player_comp_channel_request(&c, NC_COMP_KIND_UI, "ui");
        lv = mk_layer(vid_be, W5, H5, 0, 0, 0, NC_COMP_FMT_RGB565_BE, 255, 1);
        luf = mk_layer(ui_full, W5, H5, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 255, 0);
        check(nc_player_comp_channel_set(&c, cv, &lv) &&
              nc_player_comp_channel_set(&c, cu, &luf),
              "5d：set full UI z0＋opaque BE video z1");
        check(nc_player_comp_plan(&c, W5, H5, &p) && p.mode == NC_COMP_MODE_DIRECT &&
              p.n_visible == 1 && p.n_hidden == 1 && p.out_px == vid_be &&
              p.out_fmt == NC_COMP_FMT_RGB565_BE && p.out_bytes == B5 &&
              p.layers[0].channel == 0 && p.layers[0].kind == NC_COMP_KIND_VIDEO,
              "5d：video 蓋 full-canvas opaque UI → DIRECT video（BE fmt 保留）");
        check(nc_player_comp_build(&c, W5, H5, NULL, 0, 0, &p) &&
              p.mode == NC_COMP_MODE_DIRECT && p.out_px == vid_be &&
              p.out_fmt == NC_COMP_FMT_RGB565_BE,
              "5d：build DIRECT video BE");
        check(memcmp(vid_be, vid_be_copy, sizeof(vid_be)) == 0,
              "5d：video buffer 未改");

        // 5e) 同 z：tie-break channel index 升序（高 channel index 在上）
        nc_player_comp_init(&c);
        cu = nc_player_comp_channel_request(&c, NC_COMP_KIND_UI, "ui");        // 0
        cv = nc_player_comp_channel_request(&c, NC_COMP_KIND_VIDEO, "video");  // 1
        luf = mk_layer(ui_full, W5, H5, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 255, 5);
        lv = mk_layer(vid, W5, H5, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 255, 5);
        check(nc_player_comp_channel_set(&c, cu, &luf) &&
              nc_player_comp_channel_set(&c, cv, &lv),
              "5e：set 同 z=5：UI ch0／video ch1");
        check(nc_player_comp_plan(&c, W5, H5, &p) && p.mode == NC_COMP_MODE_DIRECT &&
              p.n_visible == 1 && p.n_hidden == 1 && p.out_px == vid &&
              p.layers[0].channel == 1 && p.layers[0].kind == NC_COMP_KIND_VIDEO,
              "5e：同 z tie-break channel index → 上層 video 贏（DIRECT、hidden=1）");
    }

    // ════════════════════════════════════════════════════════════════
    section("6) 3 層混合：BE／LE、stride>w*2、負座標＋超界 clip、buffer guard");
    {
        enum { W6 = 6, H6 = 5 };
        guard24_t a;
        guard30_t b;
        guard24_t c6;
        guard60_t out6;
        memset(a.lo, 0xA5, sizeof(a.lo));
        memset(a.hi, 0xA5, sizeof(a.hi));
        memset(b.lo, 0xA5, sizeof(b.lo));
        memset(b.hi, 0xA5, sizeof(b.hi));
        memset(c6.lo, 0xA5, sizeof(c6.lo));
        memset(c6.hi, 0xA5, sizeof(c6.hi));
        memset(out6.lo, 0x5A, sizeof(out6.lo));
        memset(out6.hi, 0x5A, sizeof(out6.hi));
        memset(out6.data, 0x00, sizeof(out6.data));

        // A：video，6x2 LE opaque，z=0
        for (int y = 0; y < 2; y++) {
            for (int x = 0; x < W6; x++) {
                put_le(a.data + (size_t)y * (W6 * 2) + (size_t)x * 2u, COL_BLUE);
            }
        }
        // B：UI，4x3 BE α128，x=-1,y=2，stride=10（每行 2 bytes padding）
        static const uint16_t bcol[3][4] = {
            { 0xF800, 0x07E0, 0x001F, 0xFFFF },
            { 0xF81F, 0x07FF, 0xFFE0, 0x8410 },
            { 0x0000, 0x1234, 0xABCD, 0x5555 },
        };
        memset(b.data, 0xEE, sizeof(b.data));
        for (int sy = 0; sy < 3; sy++) {
            uint8_t *row = b.data + (size_t)sy * 10u;
            for (int sx = 0; sx < 4; sx++) {
                put_be(row + (size_t)sx * 2u, bcol[sy][sx]);
            }
        }
        // C：extra，4x3 BE opaque，x=3,y=3，stride=0（w*2=8）；右／下超出畫布
        for (int sy = 0; sy < 3; sy++) {
            for (int sx = 0; sx < 4; sx++) {
                put_be(c6.data + (size_t)sy * 8u + (size_t)sx * 2u,
                       (uint16_t)(0x2000u + (uint16_t)(sx * 0x100) +
                                  (uint16_t)(sy * 0x10)));
            }
        }
        const guard24_t a_copy = a;
        const guard30_t b_copy = b;
        const guard24_t c_copy = c6;

        nc_player_comp_t c;
        nc_player_comp_init(&c);
        int cv = nc_player_comp_channel_request(&c, NC_COMP_KIND_VIDEO, "video");
        int cu = nc_player_comp_channel_request(&c, NC_COMP_KIND_UI, "ui");
        int ce = nc_player_comp_channel_request(&c, NC_COMP_KIND_EXTRA, "extra");
        check(cv == 0 && cu == 1 && ce == 2, "6：channel request 0..2");
        nc_comp_layer_t la = mk_layer(a.data, W6, 2, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 255, 0);
        nc_comp_layer_t lb = mk_layer(b.data, 4, 3, 10, -1, 2, NC_COMP_FMT_RGB565_BE, 128, 1);
        nc_comp_layer_t lc = mk_layer(c6.data, 4, 3, 0, 3, 3, NC_COMP_FMT_RGB565_BE, 255, 2);
        check(nc_player_comp_channel_set(&c, cv, &la) &&
              nc_player_comp_channel_set(&c, cu, &lb) &&
              nc_player_comp_channel_set(&c, ce, &lc),
              "6：channel_set 三層");
        nc_comp_plan_t p;
        check(nc_player_comp_plan(&c, W6, H6, &p), "6：plan true");
        check(p.mode == NC_COMP_MODE_BLEND && p.n_channels == 3 &&
              p.n_resources == 3 && p.n_visible == 3 && p.n_hidden == 0 &&
              p.n_layers == 3,
              "6：3 visible → BLEND、counts 3/3/3/0");
        check(p.layers[0].channel == 0 && p.layers[1].channel == 1 &&
              p.layers[2].channel == 2 && p.layers[0].z == 0 &&
              p.layers[1].z == 1 && p.layers[2].z == 2,
              "6：layers z 升序（A → B → C）");
        check(p.layers[1].fmt == NC_COMP_FMT_RGB565_BE && p.layers[1].stride == 10 &&
              p.layers[1].x == -1 && p.layers[1].y == 2 && p.layers[1].alpha == 128,
              "6：B descriptor（BE／stride 10／x=-1,y=2／α128）");
        check(p.layers[2].fmt == NC_COMP_FMT_RGB565_BE && p.layers[2].stride == 8 &&
              p.layers[2].x == 3 && p.layers[2].y == 3,
              "6：C descriptor（BE／stride 8／x=3,y=3）");
        check(p.out_x == 0 && p.out_y == 0 && p.out_w == W6 && p.out_h == H6 &&
              p.out_fmt == NC_COMP_FMT_RGB565_LE && p.out_bytes == 60 &&
              p.out_px == NULL,
              "6：BLEND output descriptor（canvas 6x5 LE 60B）");
        check(nc_player_comp_render_plan(&p, out6.data, sizeof(out6.data), COL_BG),
              "6：render_plan BLEND true");
        int bad = 0;
        for (int y = 0; y < H6; y++) {
            for (int x = 0; x < W6; x++) {
                uint16_t exp = COL_BG;
                if (y < 2) {
                    exp = COL_BLUE;
                }
                if (x >= 0 && x <= 2 && y >= 2 && y <= 4) {
                    const uint16_t s = get_be(b.data + (size_t)(y - 2) * 10u +
                                              (size_t)(x + 1) * 2u);
                    exp = ref_blend(exp, s, 128);
                }
                if (x >= 3 && x <= 5 && y >= 3 && y <= 4) {
                    exp = get_be(c6.data + (size_t)(y - 3) * 8u +
                                 (size_t)(x - 3) * 2u);
                }
                if (out_px(out6.data, W6, x, y) != exp) {
                    bad++;
                }
            }
        }
        check(bad == 0, "6：30 px 全部符合 reference（z／clip／BE／stride／blend）");
        check(out_px(out6.data, W6, 0, 0) == COL_BLUE &&
              out_px(out6.data, W6, 5, 1) == COL_BLUE,
              "6：A 區 (0,0)／(5,1) = 0x001F");
        check(out_px(out6.data, W6, 3, 2) == COL_BG &&
              out_px(out6.data, W6, 5, 2) == COL_BG,
              "6：背景 (3,2)／(5,2) = 0x1234");
        check(out_px(out6.data, W6, 0, 2) == 0x0509,
              "6：B(1,0) green α128 疊 bg → 0x0509");
        check(out_px(out6.data, W6, 1, 2) == 0x0119,
              "6：B(2,0) blue α128 疊 bg → 0x0119");
        check(out_px(out6.data, W6, 2, 2) == 0x8519,
              "6：B(3,0) white α128 疊 bg → 0x8519");
        check(out_px(out6.data, W6, 3, 3) == 0x2000 &&
              out_px(out6.data, W6, 5, 4) == 0x2210,
              "6：C clip 後 pixel（(3,3)=0x2000、(5,4)=0x2210）");
        check(out_px(out6.data, W6, 0, 3) ==
                  ref_blend(COL_BG, get_be(b.data + 10u + 1u * 2u), 128) &&
              out_px(out6.data, W6, 2, 4) ==
                  ref_blend(COL_BG, get_be(b.data + 20u + 3u * 2u), 128),
              "6：B 負座標 clip 後第二／三行 pixel 正確");
        check(guard_ok(out6.lo, sizeof(out6.lo), out6.hi, sizeof(out6.hi), 0x5A),
              "6：output guard 未被越界寫");
        check(memcmp(&a, &a_copy, sizeof(a)) == 0 &&
              memcmp(&b, &b_copy, sizeof(b)) == 0 &&
              memcmp(&c6, &c_copy, sizeof(c6)) == 0,
              "6：三層 source＋B padding 0xEE＋guard 未被改");
        check(p.out_px == out6.data && p.out_fmt == NC_COMP_FMT_RGB565_LE &&
              p.out_bytes == 60 && p.bg565 == COL_BG,
              "6：render 後 plan：out_px／fmt／bytes／bg565");
    }

    // ════════════════════════════════════════════════════════════════
    section("7) hidden：alpha=0／完全喺畫布外／手動無效 layer");
    {
        nc_player_comp_t c;
        nc_comp_plan_t p;
        nc_comp_snapshot_t snap;
        uint8_t buf[4 * 4 * 2];
        fill_le(buf, 4, 4, 8, 0x1111);

        // 7a) α=0 單層 → NONE、hidden=1
        nc_player_comp_init(&c);
        int ch = nc_player_comp_channel_request(&c, NC_COMP_KIND_UI, "ui");
        nc_comp_layer_t l = mk_layer(buf, 4, 4, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 0, 0);
        check(nc_player_comp_channel_set(&c, ch, &l), "7a：set α0 layer");
        check(nc_player_comp_plan(&c, 4, 4, &p) && p.mode == NC_COMP_MODE_NONE &&
              p.n_channels == 1 && p.n_resources == 1 && p.n_visible == 0 &&
              p.n_hidden == 1 && p.n_layers == 0 && p.out_px == NULL &&
              p.out_bytes == 0,
              "7a：α0 → NONE、n_resources=1／n_hidden=1");
        check(nc_player_comp_render_plan(&p, NULL, 0, 0),
              "7a：render NONE（out_buf=NULL）true");
        check(nc_player_comp_build(&c, 4, 4, NULL, 0, 0x1234, &p) &&
              p.mode == NC_COMP_MODE_NONE,
              "7a：build NONE（out_buf=NULL）true");
        nc_player_comp_snapshot(&c, 4, 4, &snap);
        check(snap.n_channels == 1 && snap.n_resources == 1 &&
              snap.n_visible == 0 && snap.n_hidden == 1 &&
              snap.inputs[0].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER | NC_COMP_INPUT_HIDDEN),
              "7a：snapshot HIDDEN flag");

        // 7b) 完全喺畫布外（右／上／下）→ NONE、hidden=1
        uint8_t small[2 * 2 * 2];
        fill_le(small, 2, 2, 4, 0x2222);
        l = mk_layer(small, 2, 2, 0, 4, 0, NC_COMP_FMT_RGB565_LE, 255, 0);
        check(nc_player_comp_channel_set(&c, ch, &l) &&
              nc_player_comp_plan(&c, 4, 4, &p) && p.mode == NC_COMP_MODE_NONE &&
              p.n_resources == 1 && p.n_visible == 0 && p.n_hidden == 1,
              "7b：x=4（x==canvas_w）完全喺畫布外 → NONE／hidden=1");
        l = mk_layer(small, 2, 2, 0, -2, -2, NC_COMP_FMT_RGB565_LE, 255, 0);
        check(nc_player_comp_channel_set(&c, ch, &l) &&
              nc_player_comp_plan(&c, 4, 4, &p) && p.mode == NC_COMP_MODE_NONE &&
              p.n_visible == 0 && p.n_hidden == 1,
              "7b：x=-2,y=-2（x+w==0）完全喺畫布外 → NONE／hidden=1");
        l = mk_layer(small, 2, 2, 0, 0, 4, NC_COMP_FMT_RGB565_LE, 255, 0);
        check(nc_player_comp_channel_set(&c, ch, &l) &&
              nc_player_comp_plan(&c, 4, 4, &p) && p.mode == NC_COMP_MODE_NONE &&
              p.n_visible == 0 && p.n_hidden == 1,
              "7b：y=4 完全喺畫布外 → NONE／hidden=1");

        // 7c) α0 UI + video → DIRECT video、hidden=1
        uint8_t vid[8 * 8 * 2];
        uint8_t ui0[8 * 8 * 2];
        fill_le(vid, 8, 8, 16, COL_BLUE);
        fill_le(ui0, 8, 8, 16, COL_RED);
        uint8_t vid_copy[sizeof(vid)];
        memcpy(vid_copy, vid, sizeof(vid));
        nc_player_comp_init(&c);
        int cv = nc_player_comp_channel_request(&c, NC_COMP_KIND_VIDEO, "video");
        int cu = nc_player_comp_channel_request(&c, NC_COMP_KIND_UI, "ui");
        nc_comp_layer_t lv = mk_layer(vid, 8, 8, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 255, 0);
        nc_comp_layer_t lu = mk_layer(ui0, 8, 8, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 0, 1);
        check(nc_player_comp_channel_set(&c, cv, &lv) &&
              nc_player_comp_channel_set(&c, cu, &lu),
              "7c：set video opaque＋UI α0（z1）");
        check(nc_player_comp_plan(&c, 8, 8, &p) && p.mode == NC_COMP_MODE_DIRECT &&
              p.n_channels == 2 && p.n_resources == 2 && p.n_visible == 1 &&
              p.n_hidden == 1 && p.n_layers == 1 && p.out_px == vid &&
              p.layers[0].channel == 0 && p.layers[0].kind == NC_COMP_KIND_VIDEO,
              "7c：α0 UI 唔遮 video → DIRECT video、hidden=1");
        nc_player_comp_snapshot(&c, 8, 8, &snap);
        check(snap.n_channels == 2 && snap.n_resources == 2 &&
              snap.n_visible == 1 && snap.n_hidden == 1 &&
              snap.inputs[0].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER | NC_COMP_INPUT_VISIBLE) &&
              snap.inputs[1].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER | NC_COMP_INPUT_HIDDEN),
              "7c：snapshot video VISIBLE／UI HIDDEN");

        // 7d) 唔 intersect 的 UI（α255）都唔會遮 video → DIRECT video、hidden=1
        uint8_t far[2 * 2 * 2];
        fill_le(far, 2, 2, 4, COL_RED);
        lu = mk_layer(far, 2, 2, 0, 20, 20, NC_COMP_FMT_RGB565_LE, 255, 1);
        check(nc_player_comp_channel_set(&c, cu, &lu),
              "7d：re-set UI 喺畫布外（x=20,y=20）");
        check(nc_player_comp_plan(&c, 8, 8, &p) && p.mode == NC_COMP_MODE_DIRECT &&
              p.n_visible == 1 && p.n_hidden == 1 && p.out_px == vid,
              "7d：畫布外 UI 唔影響 video → DIRECT video、hidden=1");
        nc_player_comp_snapshot(&c, 8, 8, &snap);
        check(snap.inputs[1].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER | NC_COMP_INPUT_HIDDEN),
              "7d：snapshot：畫布外 UI HIDDEN");
        check(memcmp(vid, vid_copy, sizeof(vid)) == 0, "7d：video buffer 未改");

        // 7e) 手動改壞 layer：仍計 resource，但 hidden
        nc_player_comp_init(&c);
        ch = nc_player_comp_channel_request(&c, NC_COMP_KIND_UI, "ui");
        l = mk_layer(small, 2, 2, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 255, 0);
        check(nc_player_comp_channel_set(&c, ch, &l), "7e：set 合法 2x2 layer");
        c.slots[ch].layer.px = NULL;
        check(nc_player_comp_plan(&c, 4, 4, &p) && p.mode == NC_COMP_MODE_NONE &&
              p.n_channels == 1 && p.n_resources == 1 && p.n_visible == 0 &&
              p.n_hidden == 1 && p.n_layers == 0,
              "7e：手動 px=NULL → resource 但 hidden／NONE");
        nc_player_comp_snapshot(&c, 4, 4, &snap);
        check(snap.n_visible == 0 && snap.n_hidden == 1 &&
              snap.inputs[0].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER | NC_COMP_INPUT_HIDDEN),
              "7e：snapshot 無效 layer → HIDDEN");
        c.slots[ch].layer.px = small;
        c.slots[ch].layer.stride = 2;   // w=2 → w*2=4 > 2，無效
        check(nc_player_comp_plan(&c, 4, 4, &p) && p.mode == NC_COMP_MODE_NONE &&
              p.n_resources == 1 && p.n_hidden == 1,
              "7e：手動 stride<w*2 → resource 但 hidden／NONE");
    }

    // ════════════════════════════════════════════════════════════════
    section("8) 多個唔重疊 layer → BLEND（背景＋兩層）");
    {
        enum { W8 = 6, H8 = 4 };
        uint8_t l1[2 * 2 * 2];
        uint8_t l2[2 * 2 * 2];
        fill_le(l1, 2, 2, 4, COL_RED);
        fill_le(l2, 2, 2, 4, COL_BLUE);
        nc_player_comp_t c;
        nc_player_comp_init(&c);
        int c1 = nc_player_comp_channel_request(&c, NC_COMP_KIND_VIDEO, "video");
        int c2 = nc_player_comp_channel_request(&c, NC_COMP_KIND_UI, "ui");
        nc_comp_layer_t a = mk_layer(l1, 2, 2, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 255, 0);
        nc_comp_layer_t b = mk_layer(l2, 2, 2, 0, 3, 2, NC_COMP_FMT_RGB565_LE, 128, 1);
        check(nc_player_comp_channel_set(&c, c1, &a) &&
              nc_player_comp_channel_set(&c, c2, &b),
              "8：set 兩個唔重疊 layer");
        nc_comp_plan_t p;
        check(nc_player_comp_plan(&c, W8, H8, &p) && p.mode == NC_COMP_MODE_BLEND &&
              p.n_visible == 2 && p.n_hidden == 0 && p.n_layers == 2 &&
              p.layers[0].channel == c1 && p.layers[1].channel == c2 &&
              p.out_w == W8 && p.out_h == H8 && p.out_bytes == 48,
              "8：2 visible → BLEND、canvas 6x4");
        uint8_t out[W8 * H8 * 2];
        check(nc_player_comp_render_plan(&p, out, sizeof(out), COL_BLACK),
              "8：render true（bg 0x0000）");
        int bad = 0;
        for (int y = 0; y < H8; y++) {
            for (int x = 0; x < W8; x++) {
                uint16_t exp = COL_BLACK;
                if (x <= 1 && y <= 1) {
                    exp = COL_RED;
                } else if (x >= 3 && x <= 4 && y >= 2 && y <= 3) {
                    exp = 0x000F;
                }
                if (out_px(out, W8, x, y) != exp) {
                    bad++;
                }
            }
        }
        check(bad == 0, "8：背景＋兩層全部 24 px 正確");
        check(out_px(out, W8, 0, 0) == COL_RED && out_px(out, W8, 1, 1) == COL_RED &&
              out_px(out, W8, 3, 2) == 0x000F && out_px(out, W8, 4, 3) == 0x000F,
              "8：紅層 opaque／藍層 α128 疊黑（0x000F）");
        check(out_px(out, W8, 2, 0) == 0 && out_px(out, W8, 5, 0) == 0 &&
              out_px(out, W8, 0, 3) == 0 && out_px(out, W8, 5, 1) == 0 &&
              out_px(out, W8, 2, 3) == 0,
              "8：非 layer 區保持背景 0x0000");
        check(0x000Fu == ref_blend(COL_BLACK, COL_BLUE, 128),
              "8：0x001F α128 疊 0x0000 = 0x000F");
        nc_comp_snapshot_t snap;
        nc_player_comp_snapshot(&c, W8, H8, &snap);
        check(snap.n_visible == 2 && snap.n_hidden == 0 &&
              snap.inputs[0].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER | NC_COMP_INPUT_VISIBLE) &&
              snap.inputs[1].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER | NC_COMP_INPUT_VISIBLE),
              "8：snapshot 兩層都 VISIBLE");
    }

    // ════════════════════════════════════════════════════════════════
    section("9) error paths：out_cap／canvas／channel_set 無效 layer");
    {
        nc_player_comp_t c;
        nc_player_comp_init(&c);
        int s0 = nc_player_comp_channel_request(&c, NC_COMP_KIND_VIDEO, "v");
        int s1 = nc_player_comp_channel_request(&c, NC_COMP_KIND_UI, "u");
        uint8_t px4[4 * 2 * 2];
        memset(px4, 0x33, sizeof(px4));
        nc_comp_layer_t ok = mk_layer(px4, 4, 2, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 255, 0);
        check(nc_player_comp_channel_set(&c, s0, &ok), "9：合法 layer set true（stride=0 → 8）");
        nc_comp_input_t g;
        check(nc_player_comp_channel_get(&c, s0, &g) && g.stride == 8 &&
              g.seq == 1u && g.flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER),
              "9：set 後 stride=8、seq=1");

        nc_comp_layer_t bad = ok;
        bad.px = NULL;
        check(!nc_player_comp_channel_set(&c, s0, &bad), "9：px=NULL 拒絕");
        bad = ok;
        bad.w = 0;
        check(!nc_player_comp_channel_set(&c, s0, &bad), "9：w=0 拒絕");
        bad = ok;
        bad.h = 0;
        check(!nc_player_comp_channel_set(&c, s0, &bad), "9：h=0 拒絕");
        bad = ok;
        bad.fmt = 2;
        check(!nc_player_comp_channel_set(&c, s0, &bad), "9：fmt=2 拒絕");
        bad = ok;
        bad.fmt = 0xFF;
        check(!nc_player_comp_channel_set(&c, s0, &bad), "9：fmt=0xFF 拒絕");
        bad = ok;
        bad.stride = 7;
        check(!nc_player_comp_channel_set(&c, s0, &bad), "9：stride=7 < w*2=8 拒絕");
        bad = ok;
        bad.w = 32768;
        bad.h = 1;
        bad.stride = 0;
        check(!nc_player_comp_channel_set(&c, s0, &bad),
              "9：w*2=65536 放唔入 uint16 拒絕");
        bad = ok;
        bad.w = 65535;
        bad.h = 65535;
        bad.stride = 65535;
        check(!nc_player_comp_channel_set(&c, s0, &bad),
              "9：w*2 超出 uint16／w*h*2 超出 uint32 拒絕");
        check(!nc_player_comp_channel_set(&c, s0, NULL), "9：layer=NULL 拒絕");
        check(!nc_player_comp_channel_set(&c, -1, &ok) &&
              !nc_player_comp_channel_set(&c, 6, &ok),
              "9：ch 越界拒絕");
        check(!nc_player_comp_channel_set(&c, 2, &ok),
              "9：未 request 的 channel 拒絕");
        check(!nc_player_comp_channel_set(NULL, 0, &ok), "9：c=NULL 拒絕");
        check(nc_player_comp_channel_get(&c, s0, &g) &&
              g.flags == (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER) &&
              g.w == 4 && g.h == 2 && g.stride == 8 && g.seq == 1u &&
              g.px == px4 && g.fmt == NC_COMP_FMT_RGB565_LE,
              "9：失敗 set 唔改舊 descriptor／seq");
        check(nc_player_comp_resource_count(&c) == 1,
              "9：失敗 set 唔改 resource_count");

        // channel_clear 無效 ch
        check(!nc_player_comp_channel_clear(&c, -1) &&
              !nc_player_comp_channel_clear(&c, 6) &&
              !nc_player_comp_channel_clear(&c, 2),
              "9：channel_clear 無效／未用 ch false");
        check(nc_player_comp_channel_clear(&c, s0), "9：channel_clear 成功");
        check(nc_player_comp_channel_get(&c, s0, &g) &&
              g.flags == NC_COMP_INPUT_REQUESTED && g.w == 0 && g.h == 0 &&
              g.stride == 0 && g.px == NULL && g.seq == 0,
              "9：clear 後 channel 仍 requested、layer 欄位清空");
        check(nc_player_comp_channel_count(&c) == 2 &&
              nc_player_comp_resource_count(&c) == 0,
              "9：clear 後 channel_count=2／resource_count=0");

        // BLEND plan 容量檢查
        uint8_t pbuf[4 * 4 * 2];
        fill_le(pbuf, 4, 4, 8, 0x1111);
        nc_comp_layer_t semi = mk_layer(pbuf, 4, 4, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 128, 0);
        check(nc_player_comp_channel_set(&c, s0, &semi), "9：set 4x4 α128 layer");
        nc_comp_plan_t cp;
        check(nc_player_comp_plan(&c, 4, 4, &cp), "9：plan 4x4 true");
        check(cp.mode == NC_COMP_MODE_BLEND && cp.out_bytes == 32 &&
              cp.out_px == NULL,
              "9：α128 → BLEND、out_bytes=32");
        guard32_t outg;
        memset(outg.lo, 0xA5, sizeof(outg.lo));
        memset(outg.hi, 0xA5, sizeof(outg.hi));
        memset(outg.data, 0x5A, sizeof(outg.data));
        check(!nc_player_comp_render_plan(&cp, outg.data, 31, 0),
              "9：out_cap=31 太細 → false");
        check(!nc_player_comp_render_plan(&cp, outg.data, 0, 0),
              "9：out_cap=0 → false");
        check(!nc_player_comp_render_plan(&cp, NULL, 32, 0),
              "9：out_buf=NULL → false");
        check(guard_ok(outg.lo, sizeof(outg.lo), outg.hi, sizeof(outg.hi), 0xA5),
              "9：容量不足時 guard 未被越界寫");
        check(nc_player_comp_render_plan(&cp, outg.data, 32, 0x2222),
              "9：out_cap=32 exact → true");
        check(cp.out_px == outg.data && cp.bg565 == 0x2222 &&
              cp.out_bytes == 32,
              "9：render 成功更新 out_px／bg565，out_bytes 不變");
        check(guard_ok(outg.lo, sizeof(outg.lo), outg.hi, sizeof(outg.hi), 0xA5),
              "9：成功 render 後 guard 完整");

        check(!nc_player_comp_plan(&c, 0, 4, &cp) &&
              !nc_player_comp_plan(&c, 4, 0, &cp) &&
              !nc_player_comp_plan(&c, 0, 0, &cp),
              "9：canvas 0 → plan false");
        check(!nc_player_comp_plan(&c, 4, 4, NULL) &&
              !nc_player_comp_plan(NULL, 4, 4, &cp),
              "9：plan NULL 參數 → false");
        check(!nc_player_comp_plan(&c, 65535, 65535, &cp) &&
              !nc_player_comp_plan(&c, 65535, 32769, &cp),
              "9：canvas bytes > UINT32_MAX → plan false");
        check(nc_player_comp_plan(&c, 65535, 32768, &cp) &&
              cp.canvas_w == 65535 && cp.canvas_h == 32768 &&
              cp.out_bytes == 4294901760u,
              "9：canvas bytes 邊界（65535×32768=UINT32_MAX-65535）→ plan true");

        nc_comp_plan_t badp = cp;
        badp.canvas_w = 0;
        check(!nc_player_comp_render_plan(&badp, outg.data, 32, 0),
              "9：render_plan canvas_w=0 → false");
        badp = cp;
        badp.mode = 99;
        check(!nc_player_comp_render_plan(&badp, outg.data, 32, 0),
              "9：render_plan 未知 mode → false");
        check(!nc_player_comp_render_plan(NULL, outg.data, 32, 0),
              "9：render_plan plan=NULL → false");

        check(!nc_player_comp_build(&c, 4, 4, NULL, 0, 0, NULL),
              "9：build out=NULL → false");
        check(!nc_player_comp_build(&c, 0, 4, outg.data, 32, 0, &cp),
              "9：build canvas 0 → false");
        check(!nc_player_comp_build(&c, 4, 4, NULL, 0, 0, &cp),
              "9：build BLEND 但 out_buf=NULL → false");
        check(nc_player_comp_build(&c, 4, 4, outg.data, 32, 0x1111, &cp) &&
              cp.mode == NC_COMP_MODE_BLEND && cp.out_px == outg.data,
              "9：build BLEND（out_cap 剛好）true");

        // release 後 channel_set 拒絕
        check(nc_player_comp_channel_release(&c, s1), "9：release 未 set layer 的 channel");
        nc_comp_layer_t tmpl = mk_layer(px4, 4, 2, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 255, 0);
        check(!nc_player_comp_channel_set(&c, s1, &tmpl),
              "9：release 後 channel_set 拒絕");
    }

    // ════════════════════════════════════════════════════════════════
    section("10) 自訂背景色／build 重用 buffer 清舊內容");
    {
        enum { W10 = 4, H10 = 3 };
        uint8_t src[2 * 8];   // 2x2, stride=8（> w*2=4）
        memset(src, 0xEE, sizeof(src));
        for (int y = 0; y < 2; y++) {
            for (int x = 0; x < 2; x++) {
                put_le(src + (size_t)y * 8u + (size_t)x * 2u, COL_RED);
            }
        }
        uint8_t src_copy[sizeof(src)];
        memcpy(src_copy, src, sizeof(src));

        nc_player_comp_t c;
        nc_player_comp_init(&c);
        int ch = nc_player_comp_channel_request(&c, NC_COMP_KIND_UI, "ui");
        nc_comp_layer_t l = mk_layer(src, 2, 2, 8, 1, 1, NC_COMP_FMT_RGB565_LE, 255, 0);
        check(nc_player_comp_channel_set(&c, ch, &l), "10：set 2x2 stride=8 layer");
        uint8_t out[W10 * H10 * 2];
        memset(out, 0xA5, sizeof(out));
        nc_comp_plan_t p;
        check(nc_player_comp_build(&c, W10, H10, out, sizeof(out), 0xABCD, &p),
              "10：build BLEND（自訂 bg 0xABCD）true");
        check(p.mode == NC_COMP_MODE_BLEND && p.out_px == out &&
              p.out_fmt == NC_COMP_FMT_RGB565_LE && p.out_bytes == 24 &&
              p.bg565 == 0xABCD,
              "10：plan out_px／fmt／bytes／bg565=0xABCD");
        int bad = 0;
        for (int y = 0; y < H10; y++) {
            for (int x = 0; x < W10; x++) {
                const uint16_t exp = (x >= 1 && x <= 2 && y >= 1 && y <= 2)
                                         ? COL_RED : 0xABCD;
                if (out_px(out, W10, x, y) != exp) {
                    bad++;
                }
            }
        }
        check(bad == 0, "10：2x2 layer 以外全部係自訂 bg 0xABCD（12 px）");
        check(out_px(out, W10, 0, 0) == 0xABCD &&
              out_px(out, W10, 3, 2) == 0xABCD &&
              out_px(out, W10, 1, 1) == COL_RED &&
              out_px(out, W10, 2, 2) == COL_RED,
              "10：bg／layer pixel 抽樣");
        check(out[0] == 0xCD && out[1] == 0xAB,
              "10：output RGB565_LE byte order（0xABCD → CD AB）");
        check(memcmp(src, src_copy, sizeof(src)) == 0, "10：source 未改");

        // build 重用 buffer：舊內容清走
        uint8_t full[W10 * H10 * 2];
        fill_le(full, W10, H10, W10 * 2, COL_RED);
        memset(out, 0xA5, sizeof(out));
        nc_comp_layer_t lfull = mk_layer(full, W10, H10, 0, 0, 0,
                                         NC_COMP_FMT_RGB565_LE, 128, 0);
        check(nc_player_comp_channel_set(&c, ch, &lfull), "10：set full 4x3 α128 layer");
        check(nc_player_comp_build(&c, W10, H10, out, sizeof(out), COL_BLACK, &p) &&
              p.mode == NC_COMP_MODE_BLEND && p.bg565 == COL_BLACK,
              "10：build #1（full α128，bg 黑）true");
        check(count_not_color(out, W10, H10, 0x7800) == 0,
              "10：build #1 舊 0xA5 全部清走 → 12 px 0x7800");
        check(0x7800u == ref_blend(COL_BLACK, COL_RED, 128),
              "10：0xF800 α128 疊黑 = 0x7800");

        // build #2：同一個 out buffer、改 layer／bg → 舊 layer 區都要清做新 bg
        l = mk_layer(src, 2, 2, 8, 0, 0, NC_COMP_FMT_RGB565_LE, 255, 0);
        check(nc_player_comp_channel_set(&c, ch, &l), "10：re-set 2x2 layer @ (0,0)");
        check(nc_player_comp_build(&c, W10, H10, out, sizeof(out), 0xABCD, &p) &&
              p.mode == NC_COMP_MODE_BLEND && p.bg565 == 0xABCD,
              "10：build #2（重用 out buffer，bg 0xABCD）true");
        bad = 0;
        for (int y = 0; y < H10; y++) {
            for (int x = 0; x < W10; x++) {
                const uint16_t exp = (x <= 1 && y <= 1) ? COL_RED : 0xABCD;
                if (out_px(out, W10, x, y) != exp) {
                    bad++;
                }
            }
        }
        check(bad == 0, "10：build #2 舊 0x7800 清走 → layer 2x2 + 新 bg（12 px）");
        check(count_color(out, W10, H10, 0x7800) == 0 &&
              count_color(out, W10, H10, 0xA5A5) == 0,
              "10：重用 buffer 冇殘留舊 frame／0xA5");
        check(memcmp(src, src_copy, sizeof(src)) == 0, "10：source 仍未改");
    }

    // ════════════════════════════════════════════════════════════════
    section("11) snapshot／plan counts、layers z order、seq、packed inputs");
    {
        enum { W11 = 8, H11 = 8 };
        uint8_t vid[W11 * 4 * 2];
        uint8_t ui[2 * 2 * 2];
        uint8_t pxb[2 * 2 * 2];
        uint8_t extra[2 * 2 * 2];
        fill_le(vid, W11, 4, W11 * 2, COL_BLUE);
        fill_le(ui, 2, 2, 4, COL_RED);
        for (int i = 0; i < 4; i++) {
            put_be(pxb + (size_t)i * 2u, (uint16_t)(0x7000u + (uint16_t)i));
        }
        fill_le(extra, 2, 2, 4, COL_WHITE);

        nc_player_comp_t c;
        nc_player_comp_init(&c);
        int cv = nc_player_comp_channel_request(&c, NC_COMP_KIND_VIDEO, "video");
        int cu = nc_player_comp_channel_request(&c, NC_COMP_KIND_UI, "lvgl-ui");
        int cp = nc_player_comp_channel_request(&c, NC_COMP_KIND_PIXEL, "pxpipe");
        int ce = nc_player_comp_channel_request(&c, NC_COMP_KIND_EXTRA, "extra");
        int cx = nc_player_comp_channel_request(&c, NC_COMP_KIND_EXTRA, "idle");
        check(cv == 0 && cu == 1 && cp == 2 && ce == 3 && cx == 4,
              "11：request 5 channels（ch4 只有 requested）");
        nc_comp_layer_t lv = mk_layer(vid, W11, 4, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 255, 5);
        nc_comp_layer_t lu = mk_layer(ui, 2, 2, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 255, 1);
        nc_comp_layer_t lp = mk_layer(pxb, 2, 2, 0, 6, 6, NC_COMP_FMT_RGB565_BE, 128, 3);
        nc_comp_layer_t le = mk_layer(extra, 2, 2, 0, 2, 2, NC_COMP_FMT_RGB565_LE, 255, 3);
        le.seq = 77u;
        // set 順序：video、ui、pixel、extra → auto seq 1,2,3；extra explicit 77
        check(nc_player_comp_channel_set(&c, cv, &lv) &&
              nc_player_comp_channel_set(&c, cu, &lu) &&
              nc_player_comp_channel_set(&c, cp, &lp) &&
              nc_player_comp_channel_set(&c, ce, &le),
              "11：set 4 層（extra 用 explicit seq=77）");
        nc_comp_input_t g;
        check(nc_player_comp_channel_get(&c, cv, &g) && g.seq == 1u &&
              nc_player_comp_channel_get(&c, cu, &g) && g.seq == 2u &&
              nc_player_comp_channel_get(&c, cp, &g) && g.seq == 3u &&
              nc_player_comp_channel_get(&c, ce, &g) && g.seq == 77u,
              "11：seq 分配：auto 1／2／3、explicit 77 唔佔 next_seq");

        nc_comp_plan_t p;
        check(nc_player_comp_plan(&c, W11, H11, &p), "11：plan 8x8 true");
        check(p.mode == NC_COMP_MODE_BLEND && p.n_channels == 5 &&
              p.n_resources == 4 && p.n_visible == 4 && p.n_hidden == 0 &&
              p.n_layers == 4,
              "11：counts：channels=5／resources=4／visible=4／hidden=0");
        check(p.layers[0].channel == 1 && p.layers[0].z == 1 &&
              p.layers[0].kind == NC_COMP_KIND_UI && p.layers[0].seq == 2u &&
              p.layers[1].channel == 2 && p.layers[1].z == 3 &&
              p.layers[1].kind == NC_COMP_KIND_PIXEL && p.layers[1].seq == 3u &&
              p.layers[2].channel == 3 && p.layers[2].z == 3 &&
              p.layers[2].kind == NC_COMP_KIND_EXTRA && p.layers[2].seq == 77u &&
              p.layers[3].channel == 0 && p.layers[3].z == 5 &&
              p.layers[3].kind == NC_COMP_KIND_VIDEO && p.layers[3].seq == 1u,
              "11：layers z 升序＋同 z tie-break channel（1,2,3,0）");
        check(p.layers[0].px == ui && p.layers[1].px == pxb &&
              p.layers[2].px == extra && p.layers[3].px == vid &&
              p.layers[1].fmt == NC_COMP_FMT_RGB565_BE &&
              p.layers[1].alpha == 128 && p.layers[1].x == 6 &&
              p.layers[1].y == 6 && p.layers[1].stride == 4 &&
              p.layers[3].stride == 16,
              "11：layers descriptor 保留 pointer／fmt／stride／rect／alpha");

        nc_comp_snapshot_t snap;
        memset(&snap, 0xCC, sizeof(snap));
        nc_player_comp_snapshot(&c, W11, H11, &snap);
        check(snap.n_channels == 5 && snap.n_resources == 4 &&
              snap.n_visible == 4 && snap.n_hidden == 0,
              "11：snapshot(8x8) counts 5／4／4／0");
        check(snap.inputs[0].channel == 0 && snap.inputs[0].kind == NC_COMP_KIND_VIDEO &&
              strcmp(snap.inputs[0].owner, "video") == 0 &&
              snap.inputs[0].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER | NC_COMP_INPUT_VISIBLE) &&
              snap.inputs[0].w == 8 && snap.inputs[0].h == 4 &&
              snap.inputs[0].stride == 16 && snap.inputs[0].x == 0 &&
              snap.inputs[0].y == 0 && snap.inputs[0].z == 5 &&
              snap.inputs[0].alpha == 255 && snap.inputs[0].fmt == NC_COMP_FMT_RGB565_LE &&
              snap.inputs[0].seq == 1u && snap.inputs[0].px == vid,
              "11：inputs[0] video（packed 按 channel 升序）欄位完整");
        check(snap.inputs[1].channel == 1 && snap.inputs[1].kind == NC_COMP_KIND_UI &&
              strcmp(snap.inputs[1].owner, "lvgl-ui") == 0 &&
              snap.inputs[1].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER | NC_COMP_INPUT_VISIBLE) &&
              snap.inputs[1].seq == 2u && snap.inputs[1].px == ui,
              "11：inputs[1] UI 欄位完整");
        check(snap.inputs[2].channel == 2 && snap.inputs[2].kind == NC_COMP_KIND_PIXEL &&
              strcmp(snap.inputs[2].owner, "pxpipe") == 0 &&
              snap.inputs[2].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER | NC_COMP_INPUT_VISIBLE) &&
              snap.inputs[2].fmt == NC_COMP_FMT_RGB565_BE &&
              snap.inputs[2].alpha == 128 && snap.inputs[2].x == 6 &&
              snap.inputs[2].y == 6 && snap.inputs[2].stride == 4 &&
              snap.inputs[2].z == 3 && snap.inputs[2].seq == 3u &&
              snap.inputs[2].px == pxb,
              "11：inputs[2] pixel（BE／α128）欄位完整");
        check(snap.inputs[3].channel == 3 && snap.inputs[3].kind == NC_COMP_KIND_EXTRA &&
              strcmp(snap.inputs[3].owner, "extra") == 0 &&
              snap.inputs[3].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER | NC_COMP_INPUT_VISIBLE) &&
              snap.inputs[3].seq == 77u && snap.inputs[3].px == extra,
              "11：inputs[3] extra（seq 77）欄位完整");
        check(snap.inputs[4].channel == 4 && snap.inputs[4].kind == NC_COMP_KIND_EXTRA &&
              strcmp(snap.inputs[4].owner, "idle") == 0 &&
              snap.inputs[4].flags == NC_COMP_INPUT_REQUESTED &&
              snap.inputs[4].px == NULL && snap.inputs[4].w == 0 &&
              snap.inputs[4].h == 0 && snap.inputs[4].seq == 0,
              "11：inputs[4] requested only（idle）");

        nc_player_comp_snapshot(&c, 0, 0, &snap);
        check(snap.n_channels == 5 && snap.n_resources == 4 &&
              snap.n_visible == 0 && snap.n_hidden == 0 &&
              snap.inputs[0].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER) &&
              snap.inputs[1].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER) &&
              snap.inputs[2].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER) &&
              snap.inputs[3].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER) &&
              snap.inputs[4].flags == NC_COMP_INPUT_REQUESTED,
              "11：snapshot(canvas 0)：只報 REQUESTED／HAS_LAYER");
        nc_player_comp_snapshot(&c, 65535, 65535, &snap);
        check(snap.n_channels == 5 && snap.n_resources == 4 &&
              snap.n_visible == 0 && snap.n_hidden == 0 &&
              snap.inputs[0].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER),
              "11：snapshot(canvas 太大 → plan fail)：只報 REQUESTED／HAS_LAYER");

        // packed inputs：slot 中間有洞（release ch1）→ inputs 緊湊排列
        uint8_t pk1[2 * 2 * 2];
        uint8_t pk2[2 * 2 * 2];
        fill_le(pk1, 2, 2, 4, COL_RED);
        fill_le(pk2, 2, 2, 4, COL_GREEN);
        nc_player_comp_t ck;
        nc_player_comp_init(&ck);
        int a0 = nc_player_comp_channel_request(&ck, NC_COMP_KIND_UI, "a");
        int a1 = nc_player_comp_channel_request(&ck, NC_COMP_KIND_UI, "b");
        int a2 = nc_player_comp_channel_request(&ck, NC_COMP_KIND_UI, "c");
        check(a0 == 0 && a1 == 1 && a2 == 2, "11：packed 前置 request 0..2");
        check(nc_player_comp_channel_release(&ck, a1), "11：release 中間 ch1");
        nc_comp_layer_t la = mk_layer(pk1, 2, 2, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 255, 0);
        nc_comp_layer_t lc = mk_layer(pk2, 2, 2, 0, 4, 4, NC_COMP_FMT_RGB565_LE, 255, 0);
        check(nc_player_comp_channel_set(&ck, a0, &la) &&
              nc_player_comp_channel_set(&ck, a2, &lc),
              "11：set ch0／ch2 layer");
        nc_comp_plan_t pkp;
        check(nc_player_comp_plan(&ck, 8, 8, &pkp) && pkp.n_channels == 2 &&
              pkp.n_resources == 2 && pkp.n_visible == 2 && pkp.n_hidden == 0 &&
              pkp.n_layers == 2,
              "11：洞後 plan counts：channels=2／resources=2／visible=2");
        nc_player_comp_snapshot(&ck, 8, 8, &snap);
        check(snap.n_channels == 2 && snap.n_resources == 2 &&
              snap.n_visible == 2 && snap.n_hidden == 0 &&
              snap.inputs[0].channel == 0 && snap.inputs[1].channel == 2 &&
              strcmp(snap.inputs[0].owner, "a") == 0 &&
              strcmp(snap.inputs[1].owner, "c") == 0 &&
              snap.inputs[0].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER | NC_COMP_INPUT_VISIBLE) &&
              snap.inputs[1].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER | NC_COMP_INPUT_VISIBLE),
              "11：snapshot packed inputs（channels 0,2 緊湊排 inputs[0..1]）");
    }

    // ════════════════════════════════════════════════════════════════
    section("12) 頂層 full-canvas opaque 上面再加 partial overlay");
    {
        enum { W12 = 8, H12 = 8, B12 = W12 * H12 * 2 };
        uint8_t vid[B12];
        uint8_t ui[B12];
        uint8_t ov[2 * 2 * 2];
        fill_le(vid, W12, H12, W12 * 2, COL_BLUE);
        fill_le(ui, W12, H12, W12 * 2, COL_GREEN);
        fill_le(ov, 2, 2, 4, COL_RED);
        uint8_t vid_copy[B12];
        uint8_t ui_copy[B12];
        uint8_t ov_copy[sizeof(ov)];
        memcpy(vid_copy, vid, sizeof(vid));
        memcpy(ui_copy, ui, sizeof(ui));
        memcpy(ov_copy, ov, sizeof(ov));

        // 12a) video z0 → full-canvas opaque UI z1 → partial overlay α128 z2
        nc_player_comp_t c;
        nc_player_comp_init(&c);
        int cv = nc_player_comp_channel_request(&c, NC_COMP_KIND_VIDEO, "video");
        int cu = nc_player_comp_channel_request(&c, NC_COMP_KIND_UI, "ui");
        int ce = nc_player_comp_channel_request(&c, NC_COMP_KIND_EXTRA, "overlay");
        nc_comp_layer_t lv = mk_layer(vid, W12, H12, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 255, 0);
        nc_comp_layer_t lu = mk_layer(ui, W12, H12, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 255, 1);
        nc_comp_layer_t lo = mk_layer(ov, 2, 2, 0, 3, 3, NC_COMP_FMT_RGB565_LE, 128, 2);
        check(nc_player_comp_channel_set(&c, cv, &lv) &&
              nc_player_comp_channel_set(&c, cu, &lu) &&
              nc_player_comp_channel_set(&c, ce, &lo),
              "12a：set video z0＋full-canvas opaque UI z1＋overlay α128 z2");
        nc_comp_plan_t p;
        check(nc_player_comp_plan(&c, W12, H12, &p), "12a：plan true");
        check(p.mode == NC_COMP_MODE_BLEND && p.n_channels == 3 &&
              p.n_resources == 3 && p.n_visible == 2 && p.n_hidden == 1 &&
              p.n_layers == 2,
              "12a：低層 video hidden → BLEND、visible=2／hidden=1");
        check(p.layers[0].channel == 1 && p.layers[0].z == 1 &&
              p.layers[0].kind == NC_COMP_KIND_UI &&
              p.layers[1].channel == 2 && p.layers[1].z == 2 &&
              p.layers[1].kind == NC_COMP_KIND_EXTRA &&
              p.out_w == W12 && p.out_h == H12 && p.out_bytes == B12 &&
              p.out_fmt == NC_COMP_FMT_RGB565_LE && p.out_px == NULL,
              "12a：layers=[UI(z1), overlay(z2)]、output=canvas");
        uint8_t out[B12];
        memset(out, 0xEE, sizeof(out));
        check(nc_player_comp_render_plan(&p, out, sizeof(out), COL_BG),
              "12a：render BLEND true（bg 0x1234）");
        int bad = 0;
        for (int y = 0; y < H12; y++) {
            for (int x = 0; x < W12; x++) {
                const uint16_t exp = (x >= 3 && x <= 4 && y >= 3 && y <= 4)
                                         ? 0x7BE0 : COL_GREEN;
                if (out_px(out, W12, x, y) != exp) {
                    bad++;
                }
            }
        }
        check(bad == 0,
              "12a：輸出 = UI 綠底（60 px）＋overlay 內 4 px = 0x7BE0");
        check(0x7BE0u == ref_blend(COL_GREEN, COL_RED, 128),
              "12a：0xF800 α128 疊 0x07E0 = 0x7BE0");
        check(count_color(out, W12, H12, COL_BLUE) == 0 &&
              count_color(out, W12, H12, COL_BG) == 0,
              "12a：冇 video 藍／背景色漏出（video 被遮、UI 蓋滿）");
        check(out_px(out, W12, 0, 0) == COL_GREEN &&
              out_px(out, W12, 7, 7) == COL_GREEN &&
              out_px(out, W12, 3, 3) == 0x7BE0 &&
              out_px(out, W12, 4, 4) == 0x7BE0 &&
              out_px(out, W12, 2, 3) == COL_GREEN,
              "12a：抽樣 pixel（UI 外 overlay／overlay 內／overlay 外）");
        nc_comp_snapshot_t snap;
        nc_player_comp_snapshot(&c, W12, H12, &snap);
        check(snap.n_channels == 3 && snap.n_resources == 3 &&
              snap.n_visible == 2 && snap.n_hidden == 1 &&
              snap.inputs[0].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER | NC_COMP_INPUT_HIDDEN) &&
              snap.inputs[1].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER | NC_COMP_INPUT_VISIBLE) &&
              snap.inputs[2].flags ==
                  (NC_COMP_INPUT_REQUESTED | NC_COMP_INPUT_HAS_LAYER | NC_COMP_INPUT_VISIBLE),
              "12a：snapshot：video HIDDEN／UI VISIBLE／overlay VISIBLE");
        check(memcmp(vid, vid_copy, sizeof(vid)) == 0 &&
              memcmp(ui, ui_copy, sizeof(ui)) == 0 &&
              memcmp(ov, ov_copy, sizeof(ov)) == 0,
              "12a：三層 source 未改");
        nc_comp_plan_t bp;
        uint8_t out2[B12];
        check(nc_player_comp_build(&c, W12, H12, out2, sizeof(out2), COL_BG, &bp) &&
              bp.mode == NC_COMP_MODE_BLEND && bp.out_px == out2 &&
              memcmp(out2, out, sizeof(out)) == 0,
              "12a：build 重用同一輸出（內容一致）");

        // 12b) full-canvas opaque BE layer（stride>w*2）仍會遮住 video；
        //      單 visible 但 stride 唔緊湊 → BLEND，BE 解碼成 LE 輸出。
        uint8_t ui_be[8 * 20];
        memset(ui_be, 0xEE, sizeof(ui_be));
        for (int y = 0; y < 8; y++) {
            for (int x = 0; x < 8; x++) {
                put_be(ui_be + (size_t)y * 20u + (size_t)x * 2u,
                       (uint16_t)(0x5000u + (uint16_t)(y * 0x20 + x)));
            }
        }
        uint8_t ui_be_copy[sizeof(ui_be)];
        memcpy(ui_be_copy, ui_be, sizeof(ui_be));
        nc_player_comp_init(&c);
        cv = nc_player_comp_channel_request(&c, NC_COMP_KIND_VIDEO, "video");
        cu = nc_player_comp_channel_request(&c, NC_COMP_KIND_UI, "ui");
        lv = mk_layer(vid, W12, H12, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 255, 0);
        lu = mk_layer(ui_be, W12, H12, 20, 0, 0, NC_COMP_FMT_RGB565_BE, 255, 1);
        check(nc_player_comp_channel_set(&c, cv, &lv) &&
              nc_player_comp_channel_set(&c, cu, &lu),
              "12b：set video＋full-canvas opaque BE UI（stride=20）");
        check(nc_player_comp_plan(&c, W12, H12, &p) &&
              p.mode == NC_COMP_MODE_BLEND && p.n_channels == 2 &&
              p.n_resources == 2 && p.n_visible == 1 && p.n_hidden == 1 &&
              p.layers[0].channel == cu && p.layers[0].fmt == NC_COMP_FMT_RGB565_BE &&
              p.layers[0].stride == 20 && p.out_bytes == B12 &&
              p.out_fmt == NC_COMP_FMT_RGB565_LE,
              "12b：BE full-canvas opaque 遮 video；stride>w*2 → BLEND（hidden=1）");
        memset(out, 0xEE, sizeof(out));
        check(nc_player_comp_render_plan(&p, out, sizeof(out), 0x9999),
              "12b：render BLEND true");
        bad = 0;
        for (int y = 0; y < 8; y++) {
            for (int x = 0; x < 8; x++) {
                if (out_px(out, 8, x, y) != get_be(ui_be + (size_t)y * 20u + (size_t)x * 2u)) {
                    bad++;
                }
            }
        }
        check(bad == 0, "12b：64 px 全部 = BE UI 解碼成 LE（alpha 255、padding 唔漏）");
        check(count_color(out, 8, 8, COL_BLUE) == 0 &&
              count_color(out, 8, 8, 0x9999) == 0,
              "12b：video／bg 都冇漏出");
        check(memcmp(ui_be, ui_be_copy, sizeof(ui_be)) == 0,
              "12b：BE UI source＋padding 未改");

        // 12c) full-canvas 覆蓋但 x=-1,y=-1（負座標）→ 仍然遮住低層，clip 後 BLEND
        uint8_t wide[10 * 20];   // w=10,h=10,stride=20 → 200 bytes
        for (int y = 0; y < 10; y++) {
            for (int x = 0; x < 10; x++) {
                put_le(wide + (size_t)y * 20u + (size_t)x * 2u,
                       (uint16_t)(0x3000u + (uint16_t)(y * 0x40 + x)));
            }
        }
        nc_player_comp_init(&c);
        cv = nc_player_comp_channel_request(&c, NC_COMP_KIND_VIDEO, "video");
        cu = nc_player_comp_channel_request(&c, NC_COMP_KIND_UI, "ui");
        lv = mk_layer(vid, W12, H12, 0, 0, 0, NC_COMP_FMT_RGB565_LE, 255, 0);
        lu = mk_layer(wide, 10, 10, 20, -1, -1, NC_COMP_FMT_RGB565_LE, 255, 1);
        check(nc_player_comp_channel_set(&c, cv, &lv) &&
              nc_player_comp_channel_set(&c, cu, &lu),
              "12c：set video＋x=-1,y=-1 10x10 opaque UI（覆蓋 canvas）");
        check(nc_player_comp_plan(&c, W12, H12, &p) &&
              p.mode == NC_COMP_MODE_BLEND && p.n_visible == 1 &&
              p.n_hidden == 1 && p.layers[0].channel == cu &&
              p.layers[0].x == -1 && p.layers[0].y == -1,
              "12c：負座標 full-canvas opaque 仍遮 video → BLEND（clip）、hidden=1");
        check(nc_player_comp_render_plan(&p, out, sizeof(out), 0x9999),
              "12c：render BLEND true");
        bad = 0;
        for (int y = 0; y < 8; y++) {
            for (int x = 0; x < 8; x++) {
                const uint16_t exp = get_le(wide + (size_t)(y + 1) * 20u +
                                            (size_t)(x + 1) * 2u);
                if (out_px(out, 8, x, y) != exp) {
                    bad++;
                }
            }
        }
        check(bad == 0, "12c：64 px 全部對應 wide(x+1,y+1)（負座標 clip 正確）");
        check(out_px(out, 8, 0, 0) == 0x3041 &&
              out_px(out, 8, 7, 7) == 0x3208,
              "12c：抽樣 (0,0)=0x3041、(7,7)=0x3208");
        check(count_color(out, 8, 8, COL_BLUE) == 0,
              "12c：低層 video 完全 hidden");
    }

    printf("\n");
    if (g_fail == 0) {
        printf("ALL PASS（%d 個檢查）\n", g_checks);
        return 0;
    }
    printf("FAILED（%d 個失敗／%d 個檢查）\n", g_fail, g_checks);
    return 1;
}
