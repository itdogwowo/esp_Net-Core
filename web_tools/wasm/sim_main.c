#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <SDL2/SDL.h>
#include <emscripten.h>
#define SIM_API EMSCRIPTEN_KEEPALIVE
#include "lvgl/lvgl.h"
#include "cJSON.h"

static lv_font_t *font_zh = NULL, *font_icon = NULL;
static lv_group_t *s_group = NULL;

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
        lv_obj_set_style_border_opa(o, opa, 0);
    }
}

static void make_node(cJSON *n, lv_obj_t *parent);

static void make_obj(cJSON *n, lv_obj_t *parent)
{
    int x = jint(n, "x", 0), y = jint(n, "y", 0);
    int w = jint(n, "w", 100), h = jint(n, "h", 100);
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    apply_obj_style(o, cJSON_GetObjectItemCaseSensitive(n, "style"));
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
    lv_obj_set_pos(l, jint(n, "x", 0), jint(n, "y", 0));
}

static void make_slider(cJSON *n, lv_obj_t *parent)
{
    lv_obj_t *s = lv_slider_create(parent);
    int w = jint(n, "w", 160), h = jint(n, "h", 16);
    lv_obj_set_pos(s, jint(n, "x", 0), jint(n, "y", 0));
    lv_obj_set_size(s, w, h);
    lv_slider_set_range(s, 0, 100);
    lv_slider_set_value(s, jint(n, "value", 65), LV_ANIM_OFF);
    lv_opa_t opa;
    lv_obj_set_style_bg_color(s, color_of(jstr(n, "track"), lv_color_hex(0x1F242C), &opa), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, LV_PART_MAIN);
    lv_obj_set_style_radius(s, h / 2, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s, color_of(jstr(n, "color"), lv_color_hex(0x3DDC97), &opa), LV_PART_INDICATOR);
    lv_obj_set_style_radius(s, h / 2, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(s, color_of(jstr(n, "knob"), lv_color_hex(0x3DDC97), &opa), LV_PART_KNOB);
    lv_obj_set_style_radius(s, LV_RADIUS_CIRCLE, LV_PART_KNOB);
    lv_obj_set_style_pad_all(s, h / 4, LV_PART_KNOB);
    lv_obj_add_flag(s, LV_OBJ_FLAG_CLICK_FOCUSABLE);
    if (s_group) lv_group_add_obj(s_group, s);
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


SIM_API int sim_load_page(const char *id)
{
    if (id == NULL || id[0] == 0) return 1;
    char path[160];
    snprintf(path, sizeof path, "/data/pages/%s.json", id);
    lv_obj_clean(lv_screen_active());
    build_page(path);
    return 0;
}

SIM_API void sim_rotary(int delta)
{
    if (s_group == NULL) return;
    if (lv_group_get_editing(s_group)) {
        lv_group_send_data(s_group, delta >= 0 ? LV_KEY_UP : LV_KEY_DOWN);
    } else if (delta >= 0) {
        lv_group_focus_next(s_group);
    } else {
        lv_group_focus_prev(s_group);
    }
}

SIM_API int sim_debug(void)
{
    lv_obj_t *f = s_group ? lv_group_get_focused(s_group) : NULL;
    int v = -1;
    if (f && lv_obj_check_type(f, &lv_slider_class)) v = (int)lv_slider_get_value(f);
    return (v << 8) | (f ? 1 : 0);
}

SIM_API void sim_confirm(void)
{
    if (s_group == NULL) return;
    lv_obj_t *f = lv_group_get_focused(s_group);
    if (f && (lv_obj_check_type(f, &lv_slider_class) || lv_obj_check_type(f, &lv_bar_class))) {
        lv_group_set_editing(s_group, true);
        return;
    }
    lv_group_send_data(s_group, LV_KEY_ENTER);
}

SIM_API void sim_back(void)
{
    if (s_group == NULL) return;
    if (lv_group_get_editing(s_group)) lv_group_set_editing(s_group, false);
    else lv_group_focus_prev(s_group);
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
    build_page("/data/pages/control_panel.json");
    emscripten_set_main_loop(loop, -1, true);
    return 0;
}
