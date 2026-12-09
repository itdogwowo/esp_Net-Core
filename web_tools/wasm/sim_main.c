/*
 * 真 LVGL 模擬器（WebAssembly）
 * ─────────────────────────────────────────────────────────────
 * 同 firmware 一樣：讀 ui_design spec（obj／label／slider／bar；scroll 容器）
 * 建真 LVGL widget 樹。WebMaster 在執行期把目前設計項目的復現頁寫入
 * MEMFS（/data/pages/<id>.json），再叫 sim_load_page() 重畫。
 *
 * 兩種模式：
 *  1) control_panel 頁：保留舊 harness 的「兩段式」輪式模式／亮度互動
 *     （模式輪動畫、亮度格子、綠色／琥珀焦點框）。
 *  2) 其他頁：通用 interpreter——doc.nav 列出的 id 逐個 focus，
 *     旋鈕＝移焦點（scroll 容器會自動捲）、確認＝發 on_press action 給
 *     WebMaster（page.enter 由 WebMaster 換頁，其他 action 交 JS 處理）、
 *     返回＝離開調整／交 WebMaster 返回。
 *
 * 同 WebMaster 的介面：
 *  - EXPORTED：sim_load_page／sim_rotary／sim_confirm／sim_back／sim_debug
 *  - postMessage({type:'dsh-lvgl', kind:'focus'|'action', ...}) 上報
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>

#include <SDL2/SDL.h>
#include <emscripten.h>

#define SIM_API EMSCRIPTEN_KEEPALIVE
#include "lvgl/lvgl.h"
#include "cJSON.h"

#define SIM_W 320
#define SIM_H 240
#define MAX_WIDGETS 192
#define MAX_SCROLL 8
#define MAX_NAV 64

/* ── 字型／input group ─────────────────────────────────────── */
static lv_font_t *font_zh = NULL, *font_icon = NULL, *font_zh_s = NULL;
static lv_group_t *s_group = NULL;

/* ── 目前頁面 ──────────────────────────────────────────────── */
static cJSON *s_doc = NULL;          /* 保留 doc：nav／on_press 之後要用 */
static char s_page_id[48];
static int s_generic = 1;            /* 1=通用頁；0=control_panel harness */

/* ── widget 索引（JSON 有 id 的節點）───────────────────────── */
typedef struct {
    char id[40];
    lv_obj_t *obj;
    cJSON *node;
} wid_t;
static wid_t s_wids[MAX_WIDGETS];
static int s_wid_n = 0;

/* ── scroll 容器 ───────────────────────────────────────────── */
typedef struct {
    char id[40];
    lv_obj_t *viewport;
    lv_obj_t *content;
    int content_h;
} scroll_t;
static scroll_t s_scrolls[MAX_SCROLL];
static int s_scroll_n = 0;

/* ── 通用焦點（doc.nav 次序）───────────────────────────────── */
static lv_obj_t *s_nav[MAX_NAV];
static char s_nav_id[MAX_NAV][40];
static int s_nav_n = 0, s_nav_idx = 0;
static lv_obj_t *s_focus_frame = NULL;

/* ── 共用狀態 ──────────────────────────────────────────────── */
static int s_edit = 0;
static int s_bright = 20;
static int dbg_rot_calls = 0;      /* 除錯用 */
static int dbg_last_idx = -1;
static int dbg_last_wy = -999;
static int dbg_place_y = -999;
static int dbg_place_h = -999;

/* ── control_panel harness 專用 ────────────────────────────── */
static lv_obj_t *s_mode_prev = NULL, *s_mode_cur = NULL, *s_mode_next = NULL;
static lv_obj_t *s_bright_val = NULL, *s_slider = NULL, *s_mode_count = NULL;
static lv_obj_t *s_dot_prev = NULL, *s_dot_cur = NULL, *s_dot_next = NULL;
static int s_active_mode = 1;
static int s_cursor_mode = 1;
static int s_section = 0;            /* 0=mode, 1=brightness */
static lv_obj_t *s_mode_card = NULL, *s_bright_card = NULL;
static const char *const MODE_NAMES[4] = { "Aurora", "Sweet Rain", "Ember", "Tide" };
static int s_slider_min = 0, s_slider_max = 100;
static lv_obj_t *s_segs[31];

/* ── 同 WebMaster（parent frame）通訊 ──────────────────────── */
EM_JS(void, js_notify_focus, (int index, int count, const char *id), {
    if (window.parent) {
        window.parent.postMessage({
            type: 'dsh-lvgl', kind: 'focus',
            index: index, count: count, id: UTF8ToString(id)
        }, '*');
    }
});

EM_JS(void, js_notify_action, (const char *action, const char *arg), {
    if (window.parent) {
        window.parent.postMessage({
            type: 'dsh-lvgl', kind: 'action',
            action: UTF8ToString(action), arg: UTF8ToString(arg)
        }, '*');
    }
});

/* ── JSON／顏色／字型工具 ─────────────────────────────────── */
static lv_color_t color_of(const char *s, lv_color_t def, lv_opa_t *opa)
{
    if (opa) *opa = LV_OPA_COVER;
    if (s == NULL) return def;
    if (strncmp(s, "0x", 2) != 0) return def;
    const char *h = s + 2;
    size_t n = strlen(h);
    if (n == 8 && opa) {
        char alpha[3] = { h[6], h[7], 0 };
        *opa = (lv_opa_t)strtol(alpha, NULL, 16);
    }
    char rgb[7];
    snprintf(rgb, sizeof rgb, "%.6s", h);
    return lv_color_hex((uint32_t)strtoul(rgb, NULL, 16));
}

static const lv_font_t *font_of(const char *role)
{
    if (role == NULL || strcmp(role, "zh") == 0) return font_zh;
    if (strcmp(role, "zh_s") == 0) return font_zh_s ? font_zh_s : font_zh;
    if (strcmp(role, "icon") == 0) return font_icon;
    /* 同 JS canvas 一致：numS 用 12 px 細字，其餘數字用 16 px（真機 .bin 有 ASCII）。 */
    if (strcmp(role, "numS") == 0) return font_zh_s ? font_zh_s : font_zh;
    return font_zh;
}

static lv_font_t *load_binfont(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) { fprintf(stderr, "font open fail: %s\n", path); return NULL; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return NULL; }
    void *buf = malloc((size_t)n);
    if (buf == NULL || fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf); fclose(f); return NULL;
    }
    fclose(f);
    lv_binfont_dsc_t dsc;
    memset(&dsc, 0, sizeof dsc);
    dsc.buffer = buf;
    dsc.buffer_size = (uint32_t)n;
    dsc.dynamic_glyph_load = false;
    lv_font_t *font = lv_binfont_create_ex(&dsc);
    free(buf);
    fprintf(stderr, "binfont %s -> %p line=%d\n", path, (void *)font,
            font ? (int)font->line_height : -1);
    return font;
}

static int jint(cJSON *o, const char *k, int def)
{
    cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsNumber(v) ? (int)v->valuedouble : def;
}

static const char *jstr(cJSON *o, const char *k)
{
    cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static int jbool(cJSON *o, const char *k)
{
    cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsTrue(v);
}

/* ── widget 索引 ──────────────────────────────────────────── */
static void widgets_clear(void)
{
    s_wid_n = 0;
    s_scroll_n = 0;
    s_nav_n = 0;
    s_nav_idx = 0;
}

static void widget_add(lv_obj_t *o, const char *id, cJSON *node)
{
    if (o == NULL || id == NULL || id[0] == 0) return;
    if (s_wid_n >= MAX_WIDGETS) return;
    snprintf(s_wids[s_wid_n].id, sizeof s_wids[0].id, "%s", id);
    s_wids[s_wid_n].obj = o;
    s_wids[s_wid_n].node = node;
    s_wid_n++;
}

static lv_obj_t *widget_find(const char *id)
{
    if (id == NULL) return NULL;
    for (int i = 0; i < s_wid_n; i++) {
        if (strcmp(s_wids[i].id, id) == 0) return s_wids[i].obj;
    }
    return NULL;
}

static cJSON *widget_node(lv_obj_t *o)
{
    if (o == NULL) return NULL;
    for (int i = 0; i < s_wid_n; i++) {
        if (s_wids[i].obj == o) return s_wids[i].node;
    }
    return NULL;
}

/* ── 樣式（同舊 harness）──────────────────────────────────── */
static void apply_obj_style(lv_obj_t *o, cJSON *style)
{
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(0x121722), 0);
    lv_obj_set_style_radius(o, 0, 0);
    lv_obj_set_style_clip_corner(o, true, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    if (!cJSON_IsObject(style)) return;
    const char *bg = jstr(style, "bg");
    lv_opa_t opa;
    lv_color_t c = color_of(bg, lv_color_hex(0x121722), &opa);
    lv_obj_set_style_bg_color(o, c, 0);
    lv_obj_set_style_bg_opa(o, opa, 0);
    const char *bg2 = jstr(style, "bg2");
    const char *grad = jstr(style, "grad");
    if (bg2 != NULL && grad != NULL) {
        lv_obj_set_style_bg_grad_color(o, color_of(bg2, c, &opa), 0);
        lv_obj_set_style_bg_grad_dir(o,
            strcmp(grad, "hor") == 0 ? LV_GRAD_DIR_HOR : LV_GRAD_DIR_VER, 0);
    }
    int bg_opa = jint(style, "opa", 255);
    lv_obj_set_style_bg_opa(o, (lv_opa_t)bg_opa, 0);
    cJSON *rad = cJSON_GetObjectItemCaseSensitive(style, "radius");
    int r = 0;
    if (cJSON_IsNumber(rad)) r = (int)rad->valuedouble;
    else if (cJSON_IsString(rad) && strcmp(rad->valuestring, "card") == 0) r = 10;
    else if (cJSON_IsString(rad) && strcmp(rad->valuestring, "button") == 0) r = 8;
    lv_obj_set_style_radius(o, r, 0);
    int border = jint(style, "border", 0);
    if (border > 0) {
        lv_obj_set_style_border_width(o, border, 0);
        const char *bc = jstr(style, "border_color");
        lv_color_t b = color_of(bc, lv_color_hex(0x2A303A), &opa);
        lv_obj_set_style_border_color(o, b, 0);
        lv_obj_set_style_border_opa(o, (lv_opa_t)jint(style, "border_opa", 255), 0);
    }
    int shadow = jint(style, "shadow", 0);
    if (shadow > 0) {
        lv_obj_set_style_shadow_width(o, shadow, 0);
        lv_obj_set_style_shadow_color(o,
            color_of(jstr(style, "shadow_color"), lv_color_hex(0x000000), &opa), 0);
        lv_obj_set_style_shadow_opa(o, (lv_opa_t)jint(style, "shadow_opa", 120), 0);
        lv_obj_set_style_shadow_ofs_y(o, jint(style, "shadow_y", 6), 0);
    }
}

/* ── 建立 widget 樹 ───────────────────────────────────────── */
static void make_node(cJSON *n, lv_obj_t *parent);

static void reset_control_ptrs(void)
{
    s_mode_prev = s_mode_cur = s_mode_next = NULL;
    s_bright_val = NULL;
    s_mode_count = NULL;
    s_dot_prev = s_dot_cur = s_dot_next = NULL;
    for (int i = 0; i < 31; i++) s_segs[i] = NULL;
    s_slider = NULL;
    s_mode_card = s_bright_card = NULL;
}

static void make_obj(cJSON *n, lv_obj_t *parent)
{
    int x = jint(n, "x", 0), y = jint(n, "y", 0);
    int w = jint(n, "w", 100), h = jint(n, "h", 100);
    lv_obj_t *o = lv_obj_create(parent);
    const char *align = jstr(n, "align");
    if (align != NULL && strcmp(align, "center") == 0) {
        lv_obj_set_size(o, w, h);
        lv_obj_align(o, LV_ALIGN_CENTER, jint(n, "dx", 0), jint(n, "dy", 0));
    } else {
        lv_obj_set_pos(o, x, y);
        lv_obj_set_size(o, w, h);
    }
    apply_obj_style(o, cJSON_GetObjectItemCaseSensitive(n, "style"));
    const char *oid = jstr(n, "id");
    if (oid != NULL) {
        if (strcmp(oid, "mode_card") == 0) s_mode_card = o;
        else if (strcmp(oid, "bright_card") == 0) s_bright_card = o;
        if (strncmp(oid, "seg_", 4) == 0) {
            int idx = atoi(oid + 4);
            if (idx >= 0 && idx < 31) s_segs[idx] = o;
        }
        if (strcmp(oid, "dot_prev") == 0) s_dot_prev = o;
        else if (strcmp(oid, "dot_cur") == 0) s_dot_cur = o;
        else if (strcmp(oid, "dot_next") == 0) s_dot_next = o;
        widget_add(o, oid, n);
    }
    cJSON *kids = cJSON_GetObjectItemCaseSensitive(n, "children");
    lv_obj_t *child_parent = o;
    if (jbool(n, "scroll") && cJSON_IsArray(kids)) {
        /* scroll 容器：內容放喺一個 inner content obj，捲動＝改佢嘅 y。
         * 子座標係「內容座標」，viewport 只負責 clip。 */
        int content_h = 0;
        cJSON *k = NULL;
        cJSON_ArrayForEach(k, kids) {
            int cy = jint(k, "y", 0), ch = jint(k, "h", 0);
            if (cy + ch > content_h) content_h = cy + ch;
        }
        content_h += 6;                      /* 底部 padding */
        lv_obj_t *content = lv_obj_create(o);
        lv_obj_set_pos(content, 0, 0);
        lv_obj_set_size(content, w, content_h);
        lv_obj_set_style_bg_opa(content, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(content, 0, 0);
        lv_obj_set_style_pad_all(content, 0, 0);
        lv_obj_set_style_radius(content, 0, 0);
        lv_obj_remove_flag(content, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(content, LV_OBJ_FLAG_CLICKABLE);
        if (s_scroll_n < MAX_SCROLL) {
            scroll_t *sc = &s_scrolls[s_scroll_n++];
            memset(sc, 0, sizeof *sc);
            if (oid) snprintf(sc->id, sizeof sc->id, "%s", oid);
            sc->viewport = o;
            sc->content = content;
            sc->content_h = content_h;
        }
        child_parent = content;
    }
    if (cJSON_IsArray(kids)) {
        cJSON *k = NULL;
        cJSON_ArrayForEach(k, kids) make_node(k, child_parent);
    }
}

static void make_label(cJSON *n, lv_obj_t *parent)
{
    lv_obj_t *l = lv_label_create(parent);
    const char *text = jstr(n, "text");
    lv_label_set_text(l, text ? text : "");
    lv_obj_set_style_text_font(l, font_of(jstr(n, "font")), 0);
    lv_opa_t opa;
    lv_obj_set_style_text_color(l,
        color_of(jstr(n, "color"), lv_color_hex(0xE9EEF7), &opa), 0);
    const char *align = jstr(n, "align");
    if (align != NULL && strcmp(align, "center") == 0) {
        lv_obj_align(l, LV_ALIGN_CENTER, jint(n, "dx", 0), jint(n, "dy", 0));
    } else {
        lv_obj_set_pos(l, jint(n, "x", 0), jint(n, "y", 0));
    }
    const char *id = jstr(n, "id");
    if (id != NULL) {
        if (strcmp(id, "bright_val") == 0) s_bright_val = l;
        else if (strcmp(id, "mode_count") == 0) s_mode_count = l;
        else if (strcmp(id, "mode_prev") == 0) s_mode_prev = l;
        else if (strcmp(id, "mode_cur") == 0) {
            s_mode_cur = l;
            lv_obj_set_style_text_color(l, lv_color_hex(0xE9EEF7), 0);
        }
        else if (strcmp(id, "mode_next") == 0) s_mode_next = l;
        widget_add(l, id, n);
    }
}

static void make_slider(cJSON *n, lv_obj_t *parent)
{
    lv_obj_t *s = lv_slider_create(parent);
    int w = jint(n, "w", 160), h = jint(n, "h", 16);
    lv_obj_set_pos(s, jint(n, "x", 0), jint(n, "y", 0));
    lv_obj_set_size(s, w, h);
    s_slider_min = jint(n, "min", 0);
    s_slider_max = jint(n, "max", 100);
    if (s_slider_max <= s_slider_min) s_slider_max = s_slider_min + 100;
    s_bright = jint(n, "value",
                    s_slider_min + (s_slider_max - s_slider_min) * 2 / 3);
    lv_slider_set_range(s, s_slider_min, s_slider_max);
    lv_slider_set_value(s, s_bright, LV_ANIM_OFF);
    s_slider = s;
    lv_opa_t opa;
    lv_obj_set_style_bg_color(s,
        color_of(jstr(n, "track"), lv_color_hex(0x1F242C), &opa), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(s, h / 2, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s,
        color_of(jstr(n, "color"), lv_color_hex(0x3DDC97), &opa), LV_PART_INDICATOR);
    lv_obj_set_style_radius(s, h / 2, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s,
        color_of(jstr(n, "knob"), lv_color_hex(0x3DDC97), &opa), LV_PART_KNOB);
    lv_obj_set_style_radius(s, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_style_pad_all(s, h / 4, LV_PART_KNOB);
    const char *id = jstr(n, "id");
    if (id) widget_add(s, id, n);
}

static void make_bar(cJSON *n, lv_obj_t *parent)
{
    lv_obj_t *b = lv_bar_create(parent);
    int w = jint(n, "w", 100), h = jint(n, "h", 8);
    lv_obj_set_pos(b, jint(n, "x", 0), jint(n, "y", 0));
    lv_obj_set_size(b, w, h);
    lv_bar_set_range(b, 0, 100);
    lv_bar_set_value(b, jint(n, "value", 60), LV_ANIM_OFF);
    lv_opa_t opa;
    lv_obj_set_style_bg_color(b,
        color_of(jstr(n, "track"), lv_color_hex(0x1F242C), &opa), LV_PART_MAIN);
    lv_obj_set_style_radius(b, h / 2, LV_PART_MAIN);
    lv_obj_set_style_bg_color(b,
        color_of(jstr(n, "color"), lv_color_hex(0x42C2FF), &opa), LV_PART_INDICATOR);
    lv_obj_set_style_radius(b, h / 2, LV_PART_INDICATOR);
    const char *id = jstr(n, "id");
    if (id) widget_add(b, id, n);
}

static void make_node(cJSON *n, lv_obj_t *parent)
{
    const char *type = jstr(n, "type");
    if (type == NULL) return;
    if (strcmp(type, "obj") == 0) make_obj(n, parent);
    else if (strcmp(type, "label") == 0) make_label(n, parent);
    else if (strcmp(type, "slider") == 0) make_slider(n, parent);
    else if (strcmp(type, "bar") == 0) make_bar(n, parent);
}

static char *read_file(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) { fprintf(stderr, "open fail %s\n", path); return NULL; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t)n + 1);
    if (buf == NULL || fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf); fclose(f); return NULL;
    }
    buf[n] = 0;
    fclose(f);
    return buf;
}

static void build_doc_page(cJSON *doc)
{
    cJSON *root = cJSON_GetObjectItemCaseSensitive(doc, "root");
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_opa_t opa;
    cJSON *style = root ? cJSON_GetObjectItemCaseSensitive(root, "style") : NULL;
    lv_obj_set_style_bg_color(scr,
        color_of(style ? jstr(style, "bg") : NULL, lv_color_hex(0x07080C), &opa), 0);
    cJSON *kids = root ? cJSON_GetObjectItemCaseSensitive(root, "children") : NULL;
    if (cJSON_IsArray(kids)) {
        cJSON *k = NULL;
        cJSON_ArrayForEach(k, kids) make_node(k, scr);
    }
}

/* ── 焦點框（綠色；編輯中琥珀）＋動畫（同舊 harness 一致）────── */
static void frame_x_cb(void *var, int32_t v) { lv_obj_set_x((lv_obj_t *)var, v); }
static void frame_y_cb(void *var, int32_t v) { lv_obj_set_y((lv_obj_t *)var, v); }
static void frame_w_cb(void *var, int32_t v) { lv_obj_set_width((lv_obj_t *)var, v); }
static void frame_h_cb(void *var, int32_t v) { lv_obj_set_height((lv_obj_t *)var, v); }
static void frame_opa_cb(void *var, int32_t v)
{
    lv_obj_set_style_border_opa((lv_obj_t *)var, (lv_opa_t)v, 0);
}

static void ensure_focus_frame(void)
{
    if (s_focus_frame != NULL) return;
    lv_obj_t *top = lv_layer_top();
    s_focus_frame = lv_obj_create(top);
    lv_obj_set_style_bg_opa(s_focus_frame, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_focus_frame, 2, 0);
    lv_obj_set_style_border_color(s_focus_frame, lv_color_hex(0x3DDC97), 0);
    lv_obj_set_style_border_opa(s_focus_frame, 255, 0);
    lv_obj_set_style_radius(s_focus_frame, 12, 0);
    lv_obj_set_style_pad_all(s_focus_frame, 0, 0);
    lv_obj_remove_flag(s_focus_frame, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s_focus_frame, LV_OBJ_FLAG_SCROLLABLE);

    /* 呼吸光環：border opacity 140 ↔ 255，700 ms 來回、無限次（舊 harness 一樣）。 */
    lv_anim_t p;
    lv_anim_init(&p);
    lv_anim_set_var(&p, s_focus_frame);
    lv_anim_set_values(&p, 140, 255);
    lv_anim_set_time(&p, 700);
    lv_anim_set_reverse_duration(&p, 700);
    lv_anim_set_repeat_count(&p, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_exec_cb(&p, frame_opa_cb);
    lv_anim_set_path_cb(&p, lv_anim_path_ease_in_out);
    lv_anim_start(&p);
}

/* animate=false：即刻到位（頁面載入／返回）；true：260 ms ease-out-back 滑過去。 */
static void place_frame_around(lv_obj_t *obj, bool edit, bool animate)
{
    if (obj == NULL) { return; }
    ensure_focus_frame();
    /* 一定要先跑 layout：lv_obj_get_coords() 讀嘅係 layout 後嘅 coords，
     * 剛 build 完未跑 layout 會係 0（firmware 亦係咁：要等 refresh 先有）。 */
    lv_obj_update_layout(lv_screen_active());
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    int x = a.x1 - 2, y = a.y1 - 2;
    int w = lv_area_get_width(&a) + 4, h = lv_area_get_height(&a) + 4;
    dbg_place_y = a.y1;
    dbg_place_h = lv_area_get_height(&a);
    lv_obj_set_style_border_color(s_focus_frame,
        lv_color_hex(edit ? 0xF5A83C : 0x3DDC97), 0);
    lv_obj_set_style_border_width(s_focus_frame, edit ? 3 : 2, 0);
    lv_obj_clear_flag(s_focus_frame, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(s_focus_frame);

    if (!animate) {
        lv_anim_delete(s_focus_frame, frame_x_cb);
        lv_anim_delete(s_focus_frame, frame_y_cb);
        lv_anim_delete(s_focus_frame, frame_w_cb);
        lv_anim_delete(s_focus_frame, frame_h_cb);
        lv_obj_set_pos(s_focus_frame, x, y);
        lv_obj_set_size(s_focus_frame, w, h);
        return;
    }

    lv_anim_delete(s_focus_frame, frame_x_cb);
    lv_anim_delete(s_focus_frame, frame_y_cb);
    lv_anim_delete(s_focus_frame, frame_w_cb);
    lv_anim_delete(s_focus_frame, frame_h_cb);

    lv_anim_t ax, ay, aw, ah;
    lv_anim_init(&ax);
    lv_anim_set_var(&ax, s_focus_frame);
    lv_anim_set_values(&ax, lv_obj_get_x(s_focus_frame), x);
    lv_anim_set_time(&ax, 260);
    lv_anim_set_exec_cb(&ax, frame_x_cb);
    lv_anim_set_path_cb(&ax, lv_anim_path_custom_bezier3);
    LV_ANIM_SET_EASE_OUT_BACK(&ax);
    lv_anim_start(&ax);

    lv_anim_init(&ay);
    lv_anim_set_var(&ay, s_focus_frame);
    lv_anim_set_values(&ay, lv_obj_get_y(s_focus_frame), y);
    lv_anim_set_time(&ay, 260);
    lv_anim_set_exec_cb(&ay, frame_y_cb);
    lv_anim_set_path_cb(&ay, lv_anim_path_custom_bezier3);
    LV_ANIM_SET_EASE_OUT_BACK(&ay);
    lv_anim_start(&ay);

    lv_anim_init(&aw);
    lv_anim_set_var(&aw, s_focus_frame);
    lv_anim_set_values(&aw, lv_obj_get_width(s_focus_frame), w);
    lv_anim_set_time(&aw, 260);
    lv_anim_set_exec_cb(&aw, frame_w_cb);
    lv_anim_set_path_cb(&aw, lv_anim_path_custom_bezier3);
    LV_ANIM_SET_EASE_OUT_BACK(&aw);
    lv_anim_start(&aw);

    lv_anim_init(&ah);
    lv_anim_set_var(&ah, s_focus_frame);
    lv_anim_set_values(&ah, lv_obj_get_height(s_focus_frame), h);
    lv_anim_set_time(&ah, 260);
    lv_anim_set_exec_cb(&ah, frame_h_cb);
    lv_anim_set_path_cb(&ah, lv_anim_path_custom_bezier3);
    LV_ANIM_SET_EASE_OUT_BACK(&ah);
    lv_anim_start(&ah);
}

static void hide_focus_frame(void)
{
    if (s_focus_frame) lv_obj_add_flag(s_focus_frame, LV_OBJ_FLAG_HIDDEN);
}

/* ── scroll 容器：focus 捲到睇得見 ─────────────────────────── */
static scroll_t *scroll_of(lv_obj_t *o)
{
    lv_obj_t *p = lv_obj_get_parent(o);
    while (p != NULL) {
        for (int i = 0; i < s_scroll_n; i++) {
            if (s_scrolls[i].content == p) return &s_scrolls[i];
        }
        p = lv_obj_get_parent(p);
    }
    return NULL;
}

static void scroll_into_view(lv_obj_t *o)
{
    scroll_t *sc = scroll_of(o);
    if (sc == NULL) return;
    lv_obj_update_layout(lv_screen_active());
    lv_area_t ca, oa;
    lv_obj_get_coords(sc->viewport, &ca);
    lv_obj_get_coords(o, &oa);
    int vh = lv_area_get_height(&ca);
    int off = -lv_obj_get_y(sc->content);
    int pad = 6;
    int top = oa.y1 - ca.y1;
    int bottom = oa.y2 - ca.y1;
    int maxoff = sc->content_h - vh + 6;
    if (maxoff < 0) maxoff = 0;
    if (top < pad) off += top - pad;
    else if (bottom > vh - pad) off += bottom - (vh - pad);
    if (off < 0) off = 0;
    if (off > maxoff) off = maxoff;
    lv_obj_set_y(sc->content, -off);
}

/* ── 通用頁：focus／action ─────────────────────────────────── */
static void generic_notify_focus(void)
{
    const char *id = (s_nav_n > 0 && s_nav_idx < s_nav_n) ? s_nav_id[s_nav_idx] : "";
    js_notify_focus(s_nav_idx, s_nav_n, id);
}

static void generic_setup(void)
{
    s_nav_n = 0;
    s_nav_idx = 0;
    s_edit = 0;
    cJSON *nav = s_doc ? cJSON_GetObjectItemCaseSensitive(s_doc, "nav") : NULL;
    if (cJSON_IsArray(nav)) {
        cJSON *it = NULL;
        cJSON_ArrayForEach(it, nav) {
            const char *id = jstr(it, "id");
            lv_obj_t *o = widget_find(id);
            if (o == NULL) continue;
            if (s_nav_n >= MAX_NAV) break;
            s_nav[s_nav_n] = o;
            snprintf(s_nav_id[s_nav_n], sizeof s_nav_id[0], "%s", id ? id : "");
            s_nav_n++;
        }
    }
    if (s_nav_n > 0) {
        lv_obj_t *o = s_nav[0];
        scroll_into_view(o);
        place_frame_around(o, false, false);
        generic_notify_focus();
    } else {
        hide_focus_frame();
        generic_notify_focus();
    }
}

static void generic_move(int delta)
{
    if (s_nav_n <= 0) return;
    s_nav_idx = (s_nav_idx + delta + s_nav_n) % s_nav_n;
    lv_obj_t *o = s_nav[s_nav_idx];
    scroll_into_view(o);
    place_frame_around(o, s_edit != 0, true);
    lv_area_t dbg_a;
    lv_obj_update_layout(lv_screen_active());
    lv_obj_get_coords(o, &dbg_a);
    dbg_last_idx = s_nav_idx;
    dbg_last_wy = (int)dbg_a.y1;
    generic_notify_focus();
}

static char *node_action(cJSON *node, char *action, size_t action_sz,
                         char *arg, size_t arg_sz)
{
    action[0] = 0;
    arg[0] = 0;
    if (node == NULL) return NULL;
    cJSON *a = cJSON_GetObjectItemCaseSensitive(node, "on_press");
    if (a == NULL) a = cJSON_GetObjectItemCaseSensitive(node, "on_change");
    if (cJSON_IsString(a)) {
        snprintf(action, action_sz, "%s", a->valuestring);
    } else if (cJSON_IsObject(a)) {
        const char *ac = jstr(a, "action");
        if (ac == NULL) ac = jstr(a, "name");
        const char *ar = jstr(a, "arg");
        if (ac) snprintf(action, action_sz, "%s", ac);
        if (ar) snprintf(arg, arg_sz, "%s", ar);
    }
    return action[0] ? action : NULL;
}

static void generic_confirm(void)
{
    if (s_nav_n <= 0) return;
    lv_obj_t *o = s_nav[s_nav_idx];
    cJSON *node = widget_node(o);
    if (node == NULL) return;
    const char *type = jstr(node, "type");
    if (type && strcmp(type, "slider") == 0) {
        s_edit = !s_edit;
        place_frame_around(o, s_edit != 0, true);
        return;
    }
    char action[48], arg[48];
    if (node_action(node, action, sizeof action, arg, sizeof arg) != NULL) {
        js_notify_action(action, arg);
    }
}

static void generic_back(void)
{
    if (s_edit) {
        s_edit = 0;
        if (s_nav_n > 0) place_frame_around(s_nav[s_nav_idx], false, false);
        return;
    }
    js_notify_action("back", "");
}

static void generic_rotary(int delta)
{
    if (delta == 0) return;
    if (s_edit && s_nav_n > 0) {
        lv_obj_t *o = s_nav[s_nav_idx];
        cJSON *node = widget_node(o);
        const char *type = node ? jstr(node, "type") : NULL;
        if (type && strcmp(type, "slider") == 0) {
            int min = jint(node, "min", 0), max = jint(node, "max", 100);
            int v = (int)lv_slider_get_value(o) + delta;
            if (v < min) v = min;
            if (v > max) v = max;
            lv_slider_set_value(o, v, LV_ANIM_OFF);
            return;
        }
    }
    generic_move(delta);
}

/* ── control_panel harness（舊版行為）──────────────────────── */
static void setup_wheel_cells(void)
{
    if (s_mode_prev) { lv_obj_set_width(s_mode_prev, 92); lv_obj_set_style_text_align(s_mode_prev, LV_TEXT_ALIGN_CENTER, 0); }
    if (s_mode_next) { lv_obj_set_width(s_mode_next, 92); lv_obj_set_style_text_align(s_mode_next, LV_TEXT_ALIGN_CENTER, 0); }
    if (s_mode_cur)  { lv_obj_set_width(s_mode_cur, 120); lv_obj_set_style_text_align(s_mode_cur, LV_TEXT_ALIGN_CENTER, 0); }
}

static void draw_wheel(void)
{
    const int n = 4;
    const int prev_idx = (s_cursor_mode + n - 1) % n;
    const int next_idx = (s_cursor_mode + 1) % n;
    if (s_mode_prev) {
        lv_label_set_text(s_mode_prev, MODE_NAMES[prev_idx]);
        lv_obj_align(s_mode_prev, LV_ALIGN_CENTER, 0, -28);
    }
    if (s_mode_cur) {
        lv_label_set_text(s_mode_cur, MODE_NAMES[s_cursor_mode]);
        lv_obj_align(s_mode_cur, LV_ALIGN_CENTER, 0, 6);
    }
    if (s_mode_next) {
        lv_label_set_text(s_mode_next, MODE_NAMES[next_idx]);
        lv_obj_align(s_mode_next, LV_ALIGN_CENTER, 0, 36);
    }
    if (s_dot_prev && s_mode_prev) lv_obj_align_to(s_dot_prev, s_mode_prev, LV_ALIGN_OUT_LEFT_MID, -8, 0);
    if (s_dot_cur && s_mode_cur) lv_obj_align_to(s_dot_cur, s_mode_cur, LV_ALIGN_OUT_LEFT_MID, -8, 0);
    if (s_dot_next && s_mode_next) lv_obj_align_to(s_dot_next, s_mode_next, LV_ALIGN_OUT_LEFT_MID, -8, 0);
    if (s_dot_prev) lv_obj_set_style_bg_color(s_dot_prev, lv_color_hex(prev_idx == s_active_mode ? 0x3DDC97 : 0x3A4450), 0);
    if (s_dot_cur) lv_obj_set_style_bg_color(s_dot_cur, lv_color_hex(s_cursor_mode == s_active_mode ? 0x3DDC97 : 0x3A4450), 0);
    if (s_dot_next) lv_obj_set_style_bg_color(s_dot_next, lv_color_hex(next_idx == s_active_mode ? 0x3DDC97 : 0x3A4450), 0);
    if (s_mode_count != NULL) {
        char buf[16];
        snprintf(buf, sizeof buf, "%d / 4", s_cursor_mode + 1);
        lv_label_set_text(s_mode_count, buf);
    }
}

static void update_segments(void)
{
    if (s_slider == NULL) return;
    int v = s_bright;
    for (int i = 0; i < 31; i++) {
        if (s_segs[i] == NULL) continue;
        lv_color_t c = lv_color_hex(0x1F242C);
        if (i < v) {
            int t = (i * 255) / 31;
            c = lv_color_mix(lv_color_hex(0x42C2FF), lv_color_hex(0x3DDC97),
                             (uint8_t)(255 - t));
        }
        lv_obj_set_style_bg_color(s_segs[i], c, 0);
    }
}

static void update_bright_label(void)
{
    if (s_bright_val == NULL || s_slider == NULL) return;
    char buf[24];
    snprintf(buf, sizeof buf, "%d / %d", s_bright, s_slider_max);
    lv_label_set_text(s_bright_val, buf);
}

static void draw_bright(void)
{
    if (s_slider) lv_slider_set_value(s_slider, s_bright, LV_ANIM_OFF);
    update_bright_label();
    update_segments();
}

static void control_focus(void)
{
    lv_obj_t *cards[2] = { s_mode_card, s_bright_card };
    for (int i = 0; i < 2; i++) {
        if (cards[i] != NULL) lv_obj_set_style_outline_width(cards[i], 0, 0);
    }
    place_frame_around(cards[s_section], s_edit != 0, true);
    js_notify_focus(s_section, 2, s_section == 0 ? "mode_card" : "bright_card");
}

static void control_setup(void)
{
    setup_wheel_cells();
    draw_wheel();
    draw_bright();
    s_section = 0;
    s_edit = 0;
    /* 頁面載入即刻到位，唔好由 (0,0) 滑過嚟 */
    place_frame_around(s_mode_card, false, false);
    js_notify_focus(0, 2, "mode_card");
}

/* 輪式選單滾動：六件（前／中／後 label＋三粒綠點）translate_y 由 ±7 → 0，
 * 190 ms ease-out-back；中間綠點再 256→300 scale 脈衝（reverse 140 ms）。 */
static void roll_cb(void *var, int32_t v)
{
    lv_obj_set_style_translate_y((lv_obj_t *)var, v, 0);
}

static void pulse_cb(void *var, int32_t v)
{
    lv_obj_set_style_transform_scale_x((lv_obj_t *)var, v, 0);
    lv_obj_set_style_transform_scale_y((lv_obj_t *)var, v, 0);
}

static void roll_wheel(int dir)
{
    lv_obj_t *items[6] = { s_mode_prev, s_mode_cur, s_mode_next,
                           s_dot_prev, s_dot_cur, s_dot_next };
    for (int i = 0; i < 6; i++) {
        lv_obj_t *o = items[i];
        if (o == NULL) continue;
        lv_anim_delete(o, roll_cb);
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, o);
        lv_anim_set_values(&a, dir > 0 ? 7 : -7, 0);
        lv_anim_set_time(&a, 190);
        lv_anim_set_exec_cb(&a, roll_cb);
        lv_anim_set_path_cb(&a, lv_anim_path_custom_bezier3);
        LV_ANIM_SET_EASE_OUT_BACK(&a);
        lv_anim_start(&a);
    }
    if (s_dot_cur != NULL) {
        lv_anim_delete(s_dot_cur, pulse_cb);
        lv_anim_t p;
        lv_anim_init(&p);
        lv_anim_set_var(&p, s_dot_cur);
        lv_anim_set_values(&p, 256, 300);
        lv_anim_set_time(&p, 90);
        lv_anim_set_reverse_duration(&p, 140);
        lv_anim_set_exec_cb(&p, pulse_cb);
        lv_anim_set_path_cb(&p, lv_anim_path_custom_bezier3);
        LV_ANIM_SET_EASE_OUT_BACK(&p);
        lv_anim_start(&p);
    }
}

static void control_rotary(int delta)
{
    if (delta == 0) return;
    if (!s_edit) {
        s_section = (s_section + (delta > 0 ? 1 : -1) + 2) % 2;
        control_focus();
        return;
    }
    if (s_section == 0) {
        s_cursor_mode = (s_cursor_mode + (delta > 0 ? 1 : -1) + 4) % 4;
        draw_wheel();
        roll_wheel(delta);
    } else {
        s_bright += (delta > 0 ? 1 : -1);
        if (s_bright < 0) s_bright = 0;
        if (s_bright > 31) s_bright = 31;
        draw_bright();
    }
}

static void control_confirm(void)
{
    if (!s_edit) {
        s_edit = 1;
        if (s_section == 0) s_cursor_mode = s_active_mode;
        draw_wheel();
        control_focus();
        return;
    }
    if (s_section == 0) s_active_mode = s_cursor_mode;
    s_edit = 0;
    draw_wheel();
    control_focus();
}

static void control_back(void)
{
    if (!s_edit) return;
    s_edit = 0;
    if (s_section == 0) s_cursor_mode = s_active_mode;
    draw_wheel();
    control_focus();
}

/* ── 載入頁面（WebMaster 每次換頁都會叫）──────────────────── */
SIM_API int sim_load_page(const char *id)
{
    if (id == NULL || id[0] == 0) return 1;
    char path[160];
    snprintf(path, sizeof path, "/data/pages/%s.json", id);
    char *json = read_file(path);
    if (json == NULL) {
        fprintf(stderr, "sim_load_page: missing %s\n", path);
        return 2;                      /* 保留舊畫面，唔好靜靜清空 */
    }
    cJSON *doc = cJSON_Parse(json);
    free(json);
    if (doc == NULL) {
        fprintf(stderr, "sim_load_page: parse fail %s\n", path);
        return 3;
    }
    if (s_doc != NULL) {
        cJSON_Delete(s_doc);
        s_doc = NULL;
    }
    s_doc = doc;
    snprintf(s_page_id, sizeof s_page_id, "%s", id);

    widgets_clear();
    reset_control_ptrs();
    s_edit = 0;
    s_bright = 20;
    s_section = 0;
    s_active_mode = 1;
    s_cursor_mode = 1;

    lv_obj_clean(lv_screen_active());
    if (s_focus_frame != NULL) {
        lv_obj_delete(s_focus_frame);
        s_focus_frame = NULL;
    }
    build_doc_page(doc);

    s_generic = (strcmp(id, "control_panel") != 0);
    if (s_generic) {
        generic_setup();
    } else {
        control_setup();
    }
    fprintf(stderr, "page built: %s (%s)\n", id, s_generic ? "generic" : "control");
    return 0;
}

/* ── 四操作（WebMaster 四粒掣／鍵盤）──────────────────────── */
SIM_API void sim_rotary(int delta)
{
    if (delta == 0) return;
    dbg_rot_calls++;
    if (s_generic) generic_rotary(delta);
    else control_rotary(delta);
}

SIM_API void sim_confirm(void)
{
    if (s_generic) generic_confirm();
    else control_confirm();
}

SIM_API void sim_back(void)
{
    if (s_generic) generic_back();
    else control_back();
}

SIM_API int sim_debug(void)
{
    return (s_bright << 8) | (s_edit ? 1 : 0);
}

/* 除錯用：frame/nav 狀態（唔影響正常操作） */
SIM_API int sim_frame_info(int what)
{
    if (what == 20) return dbg_rot_calls;
    if (what == 21) return dbg_last_idx;
    if (what == 22) return dbg_last_wy;
    if (what == 23) return dbg_place_y;
    if (what == 24) return dbg_place_h;
    if (what == 0) return s_focus_frame ? 1 : 0;
    if (what == 1) return s_focus_frame
        ? (lv_obj_has_flag(s_focus_frame, LV_OBJ_FLAG_HIDDEN) ? 1 : 0) : -1;
    if (what == 2) return s_focus_frame ? (int)lv_obj_get_x(s_focus_frame) : -999;
    if (what == 3) return s_focus_frame ? (int)lv_obj_get_y(s_focus_frame) : -999;
    if (what == 4) return s_focus_frame ? (int)lv_obj_get_width(s_focus_frame) : -999;
    if (what == 5) return s_focus_frame ? (int)lv_obj_get_height(s_focus_frame) : -999;
    if (what == 6) return s_nav_n;
    if (what == 7) return s_nav_idx;
    if (what == 8) return s_generic ? 1 : 0;
    if (what == 9) return s_focus_frame
        ? (int)lv_obj_get_style_border_opa(s_focus_frame, 0) : -1;
    if (what == 10) return s_focus_frame
        ? (int)lv_obj_get_style_border_width(s_focus_frame, 0) : -1;
    if (what == 11 || what == 12) {          /* 目前 focus widget 嘅 coords */
        if (s_nav_n <= 0 || s_nav_idx >= s_nav_n) return -999;
        lv_obj_update_layout(lv_screen_active());
        lv_area_t a;
        lv_obj_get_coords(s_nav[s_nav_idx], &a);
        return what == 11 ? a.y1 : a.x1;
    }
    if (what == 13) {                        /* frame 最後設定嘅 y */
        return s_focus_frame ? (int)lv_obj_get_y(s_focus_frame) : -999;
    }
    return -1;
}

/* 除錯用：字型載入／字形覆蓋（文字變方格時用） */
SIM_API int sim_font_info(int what)
{
    lv_font_glyph_dsc_t g;
    if (what == 0) return font_zh ? 1 : 0;
    if (what == 1) return font_zh ? (int)font_zh->line_height : -1;
    if (what == 2) return font_zh_s ? (int)font_zh_s->line_height : -1;
    if (what == 3) return font_icon ? 1 : 0;
    if (what == 4 || what == 5 || what == 6) {
        uint32_t letter = what == 4 ? 0x63A7 /* 控 */ : (what == 5 ? 0x53F0/* 台 */ : 0x41/* A */);
        memset(&g, 0, sizeof g);
        bool ok = lv_font_get_glyph_dsc(font_zh, &g, letter, 0);
        return ok ? (int)g.box_w : -1;
    }
    return -9;
}

/* ── main loop ────────────────────────────────────────────── */
static void loop(void)
{
    lv_timer_handler();
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    lv_init();
    lv_display_t *disp = lv_sdl_window_create(SIM_W, SIM_H);
    if (disp == NULL) { fprintf(stderr, "display create fail\n"); return 1; }
    s_group = lv_group_create();
    lv_group_set_default(s_group);
    lv_indev_t *mouse = lv_sdl_mouse_create();
    lv_indev_set_group(mouse, s_group);
    lv_indev_t *key = lv_sdl_keyboard_create();
    lv_indev_set_group(key, s_group);
    font_zh = load_binfont("/data/zh_hant_16.bin");
    font_icon = load_binfont("/data/icons_16.bin");
    font_zh_s = load_binfont("/data/zh_hant_12.bin");
    sim_load_page("control_panel");
    emscripten_run_script("window.__lvready = true;");
    emscripten_set_main_loop(loop, -1, true);
    return 0;
}
