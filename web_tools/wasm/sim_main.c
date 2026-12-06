#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL2/SDL.h>
#include <emscripten.h>
#define SIM_API EMSCRIPTEN_KEEPALIVE
#include "lvgl/lvgl.h"
#include "cJSON.h"

static lv_font_t *font_zh = NULL, *font_icon = NULL, *font_zh_s = NULL;
static lv_group_t *s_group = NULL;
static lv_obj_t *s_mode_prev = NULL, *s_mode_cur = NULL, *s_mode_next = NULL;
static lv_obj_t *s_bright_val = NULL, *s_slider = NULL, *s_mode_count = NULL;
static lv_obj_t *s_dot_prev = NULL, *s_dot_cur = NULL, *s_dot_next = NULL;
static int s_active_mode = 1;
static int s_cursor_mode = 1;
static int s_section = 0;      /* 0=mode, 1=brightness */
static int s_edit = 0;
static int s_bright = 20;
static lv_obj_t *s_mode_card = NULL, *s_bright_card = NULL;
static const char *const MODE_NAMES[4] = { "Aurora", "Sweet Rain", "Ember", "Tide" };
static int s_slider_min = 0, s_slider_max = 100;
static lv_obj_t *s_segs[31];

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
    if (strcmp(role, "numS") == 0) return &lv_font_montserrat_12;
    if (strcmp(role, "numM") == 0) return &lv_font_montserrat_16;
    if (strcmp(role, "numL") == 0) return &lv_font_montserrat_22;
    if (strcmp(role, "numXL") == 0) return &lv_font_montserrat_28;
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
    fprintf(stderr, "binfont %s -> %p line=%d\n", path, (void *)font, font ? (int)font->line_height : -1);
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
        lv_obj_set_style_bg_grad_dir(o, strcmp(grad, "hor") == 0 ? LV_GRAD_DIR_HOR : LV_GRAD_DIR_VER, 0);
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
        lv_obj_set_style_shadow_color(o, color_of(jstr(style, "shadow_color"), lv_color_hex(0x000000), &opa), 0);
        lv_obj_set_style_shadow_opa(o, (lv_opa_t)jint(style, "shadow_opa", 120), 0);
        lv_obj_set_style_shadow_ofs_y(o, jint(style, "shadow_y", 6), 0);
    }
}

static void make_node(cJSON *n, lv_obj_t *parent);
static void on_mode_focus(lv_event_t *e);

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
    }
    cJSON *kids = cJSON_GetObjectItemCaseSensitive(n, "children");
    if (cJSON_IsArray(kids)) {
        cJSON *k = NULL;
        cJSON_ArrayForEach(k, kids) make_node(k, o);
    }
}

static void make_label(cJSON *n, lv_obj_t *parent)
{
    lv_obj_t *l = lv_label_create(parent);
    const char *text = jstr(n, "text");
    lv_label_set_text(l, text ? text : "");
    lv_obj_set_style_text_font(l, font_of(jstr(n, "font")), 0);
    lv_opa_t opa;
    lv_obj_set_style_text_color(l, color_of(jstr(n, "color"), lv_color_hex(0xE9EEF7), &opa), 0);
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
        else if (strcmp(id, "dot_prev") == 0) s_dot_prev = l;
        else if (strcmp(id, "dot_cur") == 0) s_dot_cur = l;
        else if (strcmp(id, "dot_next") == 0) s_dot_next = l;
        else if (strcmp(id, "mode_prev") == 0) s_mode_prev = l;
        else if (strcmp(id, "mode_cur") == 0) { s_mode_cur = l; lv_obj_set_style_text_color(l, lv_color_hex(0xE9EEF7), 0); }
        else if (strcmp(id, "mode_next") == 0) s_mode_next = l;
        const bool is_mode = (strcmp(id, "mode_prev") == 0 ||
                              strcmp(id, "mode_cur") == 0 ||
                              strcmp(id, "mode_next") == 0);
        if (is_mode) {
            /* focus 由 s_section state machine 控制，唔用 LVGL group */
        }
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
            c = lv_color_mix(lv_color_hex(0x42C2FF), lv_color_hex(0x3DDC97), (uint8_t)(255 - t));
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

static void on_slider_changed(lv_event_t *e)
{
    if (lv_event_get_code(e) == LV_EVENT_VALUE_CHANGED) {
        update_bright_label();
        update_segments();
    }
}

static void on_mode_focus(lv_event_t *e)
{
    lv_obj_t *o = lv_event_get_target(e);
    lv_event_code_t code = lv_event_get_code(e);
    if (code != LV_EVENT_FOCUSED && code != LV_EVENT_DEFOCUSED) return;
    bool focused = (code == LV_EVENT_FOCUSED);
    lv_obj_set_style_outline_width(o, focused ? 2 : 0, 0);
    lv_obj_set_style_outline_color(o, lv_color_hex(0x3DDC97), 0);
    lv_obj_set_style_outline_pad(o, 3, 0);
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
    s_bright = jint(n, "value", s_slider_min + (s_slider_max - s_slider_min) * 2 / 3);
    lv_slider_set_range(s, s_slider_min, s_slider_max);
    lv_slider_set_value(s, s_bright, LV_ANIM_OFF);
    s_slider = s;
    lv_obj_add_event_cb(s, on_slider_changed, LV_EVENT_VALUE_CHANGED, NULL);
    lv_opa_t opa;
    lv_obj_set_style_bg_color(s, color_of(jstr(n, "track"), lv_color_hex(0x1F242C), &opa), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(s, h / 2, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s, color_of(jstr(n, "color"), lv_color_hex(0x3DDC97), &opa), LV_PART_INDICATOR);
    lv_obj_set_style_radius(s, h / 2, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s, color_of(jstr(n, "knob"), lv_color_hex(0x3DDC97), &opa), LV_PART_KNOB);
    lv_obj_set_style_radius(s, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_style_pad_all(s, h / 4, LV_PART_KNOB);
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
    lv_obj_set_style_bg_color(b, color_of(jstr(n, "track"), lv_color_hex(0x1F242C), &opa), LV_PART_MAIN);
    lv_obj_set_style_radius(b, h / 2, LV_PART_MAIN);
    lv_obj_set_style_bg_color(b, color_of(jstr(n, "color"), lv_color_hex(0x42C2FF), &opa), LV_PART_INDICATOR);
    lv_obj_set_style_radius(b, h / 2, LV_PART_INDICATOR);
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

static void build_page(const char *path)
{
    char *json = read_file(path);
    if (json == NULL) return;
    cJSON *doc = cJSON_Parse(json);
    free(json);
    if (doc == NULL) { fprintf(stderr, "page json parse fail\n"); return; }
    cJSON *root = cJSON_GetObjectItemCaseSensitive(doc, "root");
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_opa_t opa;
    cJSON *style = root ? cJSON_GetObjectItemCaseSensitive(root, "style") : NULL;
    lv_obj_set_style_bg_color(scr, color_of(style ? jstr(style, "bg") : NULL, lv_color_hex(0x07080C), &opa), 0);
    cJSON *kids = root ? cJSON_GetObjectItemCaseSensitive(root, "children") : NULL;
    if (cJSON_IsArray(kids)) {
        cJSON *k = NULL;
        cJSON_ArrayForEach(k, kids) make_node(k, scr);
    }
    cJSON_Delete(doc);
    fprintf(stderr, "page built\n");
}

static lv_obj_t *s_focus_frame = NULL;

static void frame_x_cb(void *var, int32_t v) { lv_obj_set_x((lv_obj_t *)var, v); }
static void frame_y_cb(void *var, int32_t v) { lv_obj_set_y((lv_obj_t *)var, v); }
static void frame_w_cb(void *var, int32_t v) { lv_obj_set_width((lv_obj_t *)var, v); }
static void frame_h_cb(void *var, int32_t v) { lv_obj_set_height((lv_obj_t *)var, v); }
static void frame_opa_cb(void *var, int32_t v) { lv_obj_set_style_border_opa((lv_obj_t *)var, (lv_opa_t)v, 0); }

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

static void place_focus_frame(lv_obj_t *card, bool animate, bool edit)
{
    if (card == NULL) return;
    ensure_focus_frame();
    lv_area_t a;
    lv_obj_get_coords(card, &a);
    const int x = a.x1, y = a.y1;
    const int w = lv_area_get_width(&a), h = lv_area_get_height(&a);
    lv_obj_set_style_border_color(s_focus_frame, lv_color_hex(edit ? 0xF5A83C : 0x3DDC97), 0);
    lv_obj_set_style_border_width(s_focus_frame, edit ? 3 : 2, 0);
    if (!animate) {
        lv_obj_set_pos(s_focus_frame, x, y);
        lv_obj_set_size(s_focus_frame, w, h);
        return;
    }
    lv_anim_delete(s_focus_frame, frame_x_cb);
    lv_anim_delete(s_focus_frame, frame_y_cb);
    lv_anim_delete(s_focus_frame, frame_w_cb);
    lv_anim_delete(s_focus_frame, frame_h_cb);
    lv_anim_t ax, ay, aw, ah;
    lv_anim_init(&ax); lv_anim_set_var(&ax, s_focus_frame); lv_anim_set_values(&ax, lv_obj_get_x(s_focus_frame), x); lv_anim_set_time(&ax, 260); lv_anim_set_exec_cb(&ax, frame_x_cb); lv_anim_set_path_cb(&ax, lv_anim_path_custom_bezier3); LV_ANIM_SET_EASE_OUT_BACK(&ax); lv_anim_start(&ax);
    lv_anim_init(&ay); lv_anim_set_var(&ay, s_focus_frame); lv_anim_set_values(&ay, lv_obj_get_y(s_focus_frame), y); lv_anim_set_time(&ay, 260); lv_anim_set_exec_cb(&ay, frame_y_cb); lv_anim_set_path_cb(&ay, lv_anim_path_custom_bezier3); LV_ANIM_SET_EASE_OUT_BACK(&ay); lv_anim_start(&ay);
    lv_anim_init(&aw); lv_anim_set_var(&aw, s_focus_frame); lv_anim_set_values(&aw, lv_obj_get_width(s_focus_frame), w); lv_anim_set_time(&aw, 260); lv_anim_set_exec_cb(&aw, frame_w_cb); lv_anim_set_path_cb(&aw, lv_anim_path_custom_bezier3); LV_ANIM_SET_EASE_OUT_BACK(&aw); lv_anim_start(&aw);
    lv_anim_init(&ah); lv_anim_set_var(&ah, s_focus_frame); lv_anim_set_values(&ah, lv_obj_get_height(s_focus_frame), h); lv_anim_set_time(&ah, 260); lv_anim_set_exec_cb(&ah, frame_h_cb); lv_anim_set_path_cb(&ah, lv_anim_path_custom_bezier3); LV_ANIM_SET_EASE_OUT_BACK(&ah); lv_anim_start(&ah);
}

static void focus_sections(void)
{
    lv_obj_t *cards[2] = { s_mode_card, s_bright_card };
    for (int i = 0; i < 2; i++) {
        if (cards[i] != NULL) lv_obj_set_style_outline_width(cards[i], 0, 0);
    }
    place_focus_frame(cards[s_section], true, s_edit != 0);
}

static void setup_wheel_cells(void)
{
    // 固定 cell 闊度：中心 numM 16 用 120、上下 zh_s 12 用 92；
    // 全部 label 同闊＋text 置中，綠點 align_to 左邊就會固定唔跳。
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

static void draw_bright(void)
{
    if (s_slider) lv_slider_set_value(s_slider, s_bright, LV_ANIM_OFF);
    update_bright_label();
    update_segments();
}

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

SIM_API void sim_rotary(int delta)
{
    if (delta == 0) return;
    if (!s_edit) {
        s_section = (s_section + (delta > 0 ? 1 : -1) + 2) % 2;
        focus_sections();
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

SIM_API int sim_debug(void)
{
    return (s_bright << 8) | (s_edit ? 1 : 0);
}

SIM_API void sim_confirm(void)
{
    if (!s_edit) {
        s_edit = 1;
        if (s_section == 0) s_cursor_mode = s_active_mode;
        draw_wheel();
        focus_sections();
        return;
    }
    if (s_section == 0) s_active_mode = s_cursor_mode;
    s_edit = 0;
    draw_wheel();
    focus_sections();
}

SIM_API void sim_back(void)
{
    if (!s_edit) return;
    s_edit = 0;
    if (s_section == 0) s_cursor_mode = s_active_mode;
    draw_wheel();
    focus_sections();
}

SIM_API int sim_load_page(const char *id)
{
    if (id == NULL || id[0] == 0) return 1;
    char path[160];
    snprintf(path, sizeof path, "/data/pages/%s.json", id);
    s_mode_prev = s_mode_cur = s_mode_next = NULL;
    s_bright_val = NULL;
    s_mode_count = NULL;
    s_dot_prev = s_dot_cur = s_dot_next = NULL;
    for (int i = 0; i < 31; i++) s_segs[i] = NULL;
    s_active_mode = 1;
    s_cursor_mode = 1;
    s_section = 0;
    s_edit = 0;
    s_bright = 20;
    s_slider = NULL;
    s_mode_card = s_bright_card = NULL;
    lv_obj_clean(lv_screen_active());
    build_page(path);
    setup_wheel_cells();
    draw_wheel();
    draw_bright();
    if (s_focus_frame != NULL) {
        lv_obj_delete(s_focus_frame);
        s_focus_frame = NULL;
    }
    ensure_focus_frame();
    place_focus_frame(s_mode_card, false, false);
    return 0;
}

static void loop(void)
{
    lv_timer_handler();
}

int main(int argc, char **argv)
{
    (void)argc; (void)argv;
    lv_init();
    lv_display_t *disp = lv_sdl_window_create(320, 240);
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
    build_page("/data/pages/control_panel.json");
    emscripten_run_script("window.__lvready = true;");
    emscripten_set_main_loop(loop, -1, true);
    return 0;
}
