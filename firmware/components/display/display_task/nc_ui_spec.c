// nc_ui_spec.c — JSON spec → LVGL（設計層解釋器）。
//
// 輸入（優先次序）：
//   page ：FAT `/data/ui/page.json`（熱載入）→ 內嵌 `ui_design/pages/settings.json`
//   theme：FAT `/data/ui/theme.json` → 內嵌 `ui_design/theme.json`
//   icons：FAT `/data/ui/icons.json` → 內嵌 `ui_design/icons.json`
//   fonts：內嵌 `ui_design/fonts/*.bin`（M2 固定；字型檔大，熱載入另議）
//
// 只支援 spec v1 的子集（同 `ui_design/README.md` 一致）：
//   screen／obj／label／icon／switch／bar／arc／button；
//   bind: text／checked／value（單 key 或 {fmt,args}，%s）；
//   on_change（switch）／on_press（button）→ 具名 action；
//   nav[]：只做焦點外框（輸入 M3 才接）；update.every：每 N tick 套 bindings。
// 未知 type／token／key／action／缺字一律大聲報錯，唔會靜默畫錯。
#include "nc_ui_spec.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "cJSON.h"
#include "esp_log.h"
#include "lvgl.h"
#include "nc_ui_data.h"

static const char *TAG = "ui_spec";

#define UI_PAGE_PATH  "/data/ui/page.json"
#define UI_THEME_PATH "/data/ui/theme.json"
#define UI_ICONS_PATH "/data/ui/icons.json"

#define UI_MAX_WIDGETS  64
#define UI_MAX_BINDINGS 24
#define UI_MAX_NAV      8
#define UI_MAX_COLORS   20
#define UI_MAX_NUMS     10
#define UI_MAX_ICONS    80
#define UI_ID_MAX       20
#define UI_KEY_MAX      32
#define UI_FMT_MAX      56
#define UI_ARG_MAX      4
#define UI_NAME_MAX     16
#define UI_BUF_MAX      (24 * 1024)   // page.json 上限；超過就明示拒絕

// firmware 內嵌設計（display_task/CMakeLists.txt 的 target_add_binary_data）
extern const uint8_t _binary_ui_theme_json_start[];
extern const uint8_t _binary_ui_theme_json_end[];
extern const uint8_t _binary_ui_icons_json_start[];
extern const uint8_t _binary_ui_icons_json_end[];
extern const uint8_t _binary_ui_page_settings_json_start[];
extern const uint8_t _binary_ui_page_settings_json_end[];
extern const uint8_t _binary_ui_font_zh_bin_start[];
extern const uint8_t _binary_ui_font_zh_bin_end[];
extern const uint8_t _binary_ui_font_icon_bin_start[];
extern const uint8_t _binary_ui_font_icon_bin_end[];

typedef struct {
    char       name[UI_NAME_MAX];
    lv_color_t color;
} ui_color_t;

typedef struct {
    char name[UI_NAME_MAX];
    int  v;
} ui_num_t;

typedef struct {
    char     name[UI_NAME_MAX];
    uint32_t cp;
} ui_icon_t;

typedef enum {
    BIND_TEXT = 0,
    BIND_CHECKED,
    BIND_VALUE,
} ui_bind_kind_t;

typedef struct {
    lv_obj_t       *obj;
    ui_bind_kind_t  kind;
    char            key[UI_KEY_MAX];
    char            fmt[UI_FMT_MAX];
    char            args[UI_ARG_MAX][UI_KEY_MAX];
    uint8_t         nargs;
    char            last_s[UI_FMT_MAX + 32];
    uint32_t        last_u;
    bool            last_b;
} ui_bind_t;

// ── theme／icons ──
static ui_color_t s_colors[UI_MAX_COLORS];
static int       s_ncolors;
static ui_num_t  s_radii[UI_MAX_NUMS];
static int       s_nradii;
static ui_num_t  s_theme_fonts[UI_MAX_NUMS];   // numS／numM／… → size
static int       s_nfonts;
static ui_icon_t s_icons[UI_MAX_ICONS];
static int       s_nicons;
static int       s_focus_w = 3;
static int       s_focus_pad = 3;
static lv_font_t *s_font_zh;
static lv_font_t *s_font_icon;

// ── page ──
static cJSON    *s_page;
static char      s_page_id[24];
static bool      s_loaded;
static bool      s_from_fat;
static bool      s_apply_guard;         // 程式改 state 時唔好觸發 action
static lv_obj_t *s_widgets[UI_MAX_WIDGETS];
static char      s_widget_ids[UI_MAX_WIDGETS][UI_ID_MAX];
static int       s_nwidgets;
static ui_bind_t s_binds[UI_MAX_BINDINGS];
static int       s_nbinds;
static lv_obj_t *s_nav[UI_MAX_NAV];
static int       s_nnav;
static int       s_nav_focus;
static int       s_update_every = 20;
static uint32_t  s_tick;
static uint32_t  s_reloads;
static uint32_t  s_errors;
static uint32_t  s_loads;
static bool      s_reload_req;
static bool      s_inited;
static uint32_t  s_last_watch_ms;
static uint32_t  s_fat_mtime;
static long      s_fat_size;

// ───────────────────────── 工具 ─────────────────────────

static size_t emb_len(const uint8_t *start, const uint8_t *end)
{
    return (size_t)(end - start);
}

static int jint(const cJSON *o, const char *k, int def)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsNumber(v) ? v->valueint : def;
}

static const char *jstr(const cJSON *o, const char *k)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static void utf8_encode(uint32_t cp, char *out, size_t cap)
{
    if (cap == 0) {
        return;
    }
    if (cp < 0x80) {
        snprintf(out, cap, "%c", (char)cp);
    } else if (cp < 0x800) {
        snprintf(out, cap, "%c%c", (char)(0xC0 | (cp >> 6)), (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        snprintf(out, cap, "%c%c%c", (char)(0xE0 | (cp >> 12)),
                 (char)(0x80 | ((cp >> 6) & 0x3F)), (char)(0x80 | (cp & 0x3F)));
    } else {
        snprintf(out, cap, "%c%c%c%c", (char)(0xF0 | (cp >> 18)),
                 (char)(0x80 | ((cp >> 12) & 0x3F)),
                 (char)(0x80 | ((cp >> 6) & 0x3F)), (char)(0x80 | (cp & 0x3F)));
    }
}

static const ui_color_t *theme_color(const char *name)
{
    if (name == NULL) {
        return NULL;
    }
    for (int i = 0; i < s_ncolors; i++) {
        if (strcmp(s_colors[i].name, name) == 0) {
            return &s_colors[i];
        }
    }
    return NULL;
}

// token 名 → 色；"0xRRGGBB" 直接 parse；否則 def_token；再唔得就白。
static lv_color_t resolve_color(const char *v, const char *def_token)
{
    if (v != NULL && strncmp(v, "0x", 2) == 0) {
        return lv_color_hex((uint32_t)strtoul(v + 2, NULL, 16));
    }
    const ui_color_t *c = theme_color(v != NULL ? v : def_token);
    if (c != NULL) {
        return c->color;
    }
    c = theme_color(def_token);
    return (c != NULL) ? c->color : lv_color_white();
}

static int resolve_num(const char *v, const ui_num_t *tbl, int n, int def)
{
    if (v == NULL) {
        return def;
    }
    if (v[0] >= '0' && v[0] <= '9') {
        return atoi(v);
    }
    for (int i = 0; i < n; i++) {
        if (strcmp(tbl[i].name, v) == 0) {
            return tbl[i].v;
        }
    }
    return def;
}

static int resolve_radius(const char *v, int def)
{
    return resolve_num(v, s_radii, s_nradii, def);
}

static const lv_font_t *resolve_font(const char *role)
{
    if (role == NULL || strcmp(role, "zh") == 0) {
        return s_font_zh;
    }
    if (strcmp(role, "icon") == 0) {
        return s_font_icon;
    }
    const int size = resolve_num(role, s_theme_fonts, s_nfonts, 0);
    switch (size) {
    case 12: return &lv_font_montserrat_12;
    case 16: return &lv_font_montserrat_16;
    case 22: return &lv_font_montserrat_22;
    case 28: return &lv_font_montserrat_28;
    default: break;
    }
    ESP_LOGW(TAG, "字型角色 %s 未有對應（用 zh）", role);
    return s_font_zh;
}

static uint32_t icon_codepoint(const char *name)
{
    if (name == NULL) {
        return 0;
    }
    for (int i = 0; i < s_nicons; i++) {
        if (strcmp(s_icons[i].name, name) == 0) {
            return s_icons[i].cp;
        }
    }
    return 0;
}

// ───────────────────────── 讀檔 ─────────────────────────

static char *read_file(const char *path, size_t max, size_t *out_len)
{
    struct stat st;
    if (stat(path, &st) != 0 || st.st_size <= 0) {
        return NULL;
    }
    if ((size_t)st.st_size > max) {
        ESP_LOGE(TAG, "%s 太大（%ld > %u）→ 拒絕載入", path, (long)st.st_size, (unsigned)max);
        return NULL;
    }
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return NULL;
    }
    char *buf = malloc((size_t)st.st_size + 1);
    if (buf == NULL) {
        fclose(f);
        return NULL;
    }
    const size_t n = fread(buf, 1, (size_t)st.st_size, f);
    fclose(f);
    buf[n] = '\0';
    if (out_len != NULL) {
        *out_len = n;
    }
    return buf;
}

// ───────────────────────── theme／icons／字型 ─────────────────────────

static bool parse_theme(const char *json, size_t len)
{
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (root == NULL) {
        ESP_LOGE(TAG, "theme.json 不是合法 JSON");
        return false;
    }
    s_ncolors = 0;
    s_nradii = 0;
    s_nfonts = 0;
    const cJSON *colors = cJSON_GetObjectItemCaseSensitive(root, "colors");
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, colors) {
        if (s_ncolors >= UI_MAX_COLORS || it->string == NULL) {
            continue;
        }
        if (!cJSON_IsString(it) || it->valuestring == NULL) {
            continue;
        }
        snprintf(s_colors[s_ncolors].name, sizeof(s_colors[s_ncolors].name), "%s", it->string);
        s_colors[s_ncolors].color =
            lv_color_hex((uint32_t)strtoul(it->valuestring, NULL, 16));
        s_ncolors++;
    }
    const cJSON *radii = cJSON_GetObjectItemCaseSensitive(root, "radii");
    cJSON_ArrayForEach(it, radii) {
        if (s_nradii >= UI_MAX_NUMS || it->string == NULL || !cJSON_IsNumber(it)) {
            continue;
        }
        snprintf(s_radii[s_nradii].name, sizeof(s_radii[s_nradii].name), "%s", it->string);
        s_radii[s_nradii].v = it->valueint;
        s_nradii++;
    }
    const cJSON *fonts = cJSON_GetObjectItemCaseSensitive(root, "fonts");
    cJSON_ArrayForEach(it, fonts) {
        if (s_nfonts >= UI_MAX_NUMS || it->string == NULL || !cJSON_IsNumber(it)) {
            continue;
        }
        snprintf(s_theme_fonts[s_nfonts].name, sizeof(s_theme_fonts[s_nfonts].name), "%s",
                 it->string);
        s_theme_fonts[s_nfonts].v = it->valueint;
        s_nfonts++;
    }
    const cJSON *focus = cJSON_GetObjectItemCaseSensitive(root, "focus");
    if (cJSON_IsObject(focus)) {
        s_focus_w = jint(focus, "width", s_focus_w);
        s_focus_pad = jint(focus, "pad", s_focus_pad);
    }
    cJSON_Delete(root);
    if (s_ncolors == 0) {
        ESP_LOGE(TAG, "theme.json 冇 colors");
        return false;
    }
    ESP_LOGI(TAG, "theme：%d 色／%d radius／%d 字級／focus %d+%d",
             s_ncolors, s_nradii, s_nfonts, s_focus_w, s_focus_pad);
    return true;
}

static bool parse_icons(const char *json, size_t len)
{
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (root == NULL) {
        ESP_LOGE(TAG, "icons.json 不是合法 JSON");
        return false;
    }
    s_nicons = 0;
    const cJSON *icons = cJSON_GetObjectItemCaseSensitive(root, "icons");
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, icons) {
        if (s_nicons >= UI_MAX_ICONS || it->string == NULL || !cJSON_IsString(it)) {
            continue;
        }
        snprintf(s_icons[s_nicons].name, sizeof(s_icons[s_nicons].name), "%s", it->string);
        s_icons[s_nicons].cp = (uint32_t)strtoul(it->valuestring, NULL, 0);
        s_nicons++;
    }
    cJSON_Delete(root);
    ESP_LOGI(TAG, "icons：%d 個", s_nicons);
    return s_nicons > 0;
}

static bool load_theme_icons(void)
{
    size_t len = 0;
    char *buf = read_file(UI_THEME_PATH, 64 * 1024, &len);
    bool ok;
    if (buf != NULL) {
        ok = parse_theme(buf, len);
        free(buf);
        if (!ok) {
            return false;
        }
    } else {
        ok = parse_theme((const char *)_binary_ui_theme_json_start,
                         emb_len(_binary_ui_theme_json_start, _binary_ui_theme_json_end));
        if (!ok) {
            return false;
        }
    }
    buf = read_file(UI_ICONS_PATH, 64 * 1024, &len);
    if (buf != NULL) {
        ok = parse_icons(buf, len);
        free(buf);
    } else {
        ok = parse_icons((const char *)_binary_ui_icons_json_start,
                         emb_len(_binary_ui_icons_json_start, _binary_ui_icons_json_end));
    }
    return ok;
}

static lv_font_t *create_font(const char *name, const uint8_t *start, const uint8_t *end)
{
    // 靜態載入：glyph bitmap 一次過 copy 出來。zh 的 glyf 約 100 KB，
    // 所以 LVGL 用 libc malloc（大 alloc 由 SPIRAM 承接，見 project sdkconfig.defaults）；
    // 唔可以用內建 96 KB pool（會爆）。
    lv_binfont_dsc_t dsc;
    memset(&dsc, 0, sizeof(dsc));
    dsc.buffer = (const void *)start;
    dsc.buffer_size = (uint32_t)emb_len(start, end);
    dsc.dynamic_glyph_load = false;
    lv_font_t *f = lv_binfont_create_ex(&dsc);
    ESP_LOGI(TAG, "binfont %s：%u B → %p（line %d）", name, (unsigned)(end - start),
             (void *)f, f ? (int)f->line_height : -1);
    return f;
}

static bool load_fonts(void)
{
    s_font_zh = create_font("zh", _binary_ui_font_zh_bin_start, _binary_ui_font_zh_bin_end);
    s_font_icon = create_font("icon", _binary_ui_font_icon_bin_start,
                              _binary_ui_font_icon_bin_end);
    if (s_font_zh == NULL || s_font_icon == NULL) {
        ESP_LOGE(TAG, "binfont 載入失敗（zh=%p icon=%p）", (void *)s_font_zh,
                 (void *)s_font_icon);
        return false;
    }
    return true;
}

// ───────────────────────── binding ─────────────────────────

static void format_bind(const ui_bind_t *b, char *out, size_t cap)
{
    if (b->fmt[0] == '\0') {
        if (!nc_ui_key_str(b->key, out, cap)) {
            snprintf(out, cap, "?%s", b->key);
        }
        return;
    }
    char argv[UI_ARG_MAX][48];
    for (int i = 0; i < b->nargs; i++) {
        if (!nc_ui_key_str(b->args[i], argv[i], sizeof(argv[i]))) {
            snprintf(argv[i], sizeof(argv[i]), "?");
        }
    }
    size_t o = 0;
    int a = 0;
    for (const char *p = b->fmt; *p != '\0' && o + 1 < cap; p++) {
        if (p[0] == '%' && p[1] == 's') {
            const char *v = (a < b->nargs) ? argv[a] : "?";
            a++;
            const size_t n = strlen(v);
            const size_t room = cap - o - 1;
            const size_t take = (n < room) ? n : room;
            memcpy(out + o, v, take);
            o += take;
            p++;
        } else {
            out[o++] = *p;
        }
    }
    out[o] = '\0';
}

static void apply_bind(ui_bind_t *b)
{
    if (b->kind == BIND_TEXT) {
        char s[UI_FMT_MAX + 32];
        format_bind(b, s, sizeof(s));
        if (strcmp(s, b->last_s) != 0) {
            lv_label_set_text((lv_obj_t *)b->obj, s);
            snprintf(b->last_s, sizeof(b->last_s), "%s", s);
        }
    } else if (b->kind == BIND_CHECKED) {
        bool v = false;
        if (!nc_ui_key_bool(b->key, &v)) {
            return;
        }
        if (v != b->last_b) {
            s_apply_guard = true;
            lv_obj_set_checked(b->obj, v);
            s_apply_guard = false;
            b->last_b = v;
        }
    } else {
        uint32_t v = 0;
        if (!nc_ui_key_u32(b->key, &v)) {
            return;
        }
        if ((int32_t)v > 100) {
            v = 100;
        }
        if (v != b->last_u) {
            if (lv_obj_check_type(b->obj, &lv_bar_class)) {
                lv_bar_set_value(b->obj, (int32_t)v, LV_ANIM_OFF);
            } else {
                lv_arc_set_value(b->obj, (int32_t)v);
            }
            b->last_u = v;
        }
    }
}

// spec 寫 "state:<key>"（設計層語法）；runtime 用裸 key。
static const char *strip_state(const char *s)
{
    return (s != NULL && strncmp(s, "state:", 6) == 0) ? s + 6 : s;
}

static bool bind_key_ok(const char *key, const char *where)
{
    if (!nc_ui_key_known(key)) {
        ESP_LOGE(TAG, "%s：未知 binding key %s（nc_ui_data.c 冇）", where, key);
        s_errors++;
        return false;
    }
    return true;
}

static void add_bind(lv_obj_t *obj, ui_bind_kind_t kind, const cJSON *spec,
                     const char *where)
{
    if (s_nbinds >= UI_MAX_BINDINGS) {
        ESP_LOGE(TAG, "%s：binding 超過 %d 條", where, UI_MAX_BINDINGS);
        s_errors++;
        return;
    }
    ui_bind_t *b = &s_binds[s_nbinds];
    memset(b, 0, sizeof(*b));
    b->obj = obj;
    b->kind = kind;
    if (cJSON_IsString(spec)) {
        snprintf(b->key, sizeof(b->key), "%s", strip_state(spec->valuestring));
        if (!bind_key_ok(b->key, where)) {
            return;
        }
    } else if (cJSON_IsObject(spec)) {
        const char *fmt = jstr(spec, "fmt");
        const cJSON *args = cJSON_GetObjectItemCaseSensitive(spec, "args");
        if (fmt == NULL || !cJSON_IsArray(args)) {
            ESP_LOGE(TAG, "%s：bind 物件要 {fmt,args}", where);
            s_errors++;
            return;
        }
        snprintf(b->fmt, sizeof(b->fmt), "%s", fmt);
        const cJSON *a = NULL;
        cJSON_ArrayForEach(a, args) {
            if (b->nargs >= UI_ARG_MAX || !cJSON_IsString(a)) {
                ESP_LOGE(TAG, "%s：args 太多／型別錯", where);
                s_errors++;
                return;
            }
            snprintf(b->args[b->nargs], sizeof(b->args[0]), "%s",
                     strip_state(a->valuestring));
            if (!bind_key_ok(b->args[b->nargs], where)) {
                return;
            }
            b->nargs++;
        }
    } else {
        ESP_LOGE(TAG, "%s：bind 要字串或 {fmt,args}", where);
        s_errors++;
        return;
    }
    s_nbinds++;
    apply_bind(b);
}

// ───────────────────────── 事件 ─────────────────────────

static void action_event_cb(lv_event_t *e)
{
    if (s_apply_guard) {
        return;
    }
    const int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (idx > 0) {
        nc_ui_action_call(idx - 1);
    }
}

static void attach_action(lv_obj_t *obj, const char *name, lv_event_code_t code,
                          const char *where)
{
    if (name == NULL) {
        return;
    }
    const int idx = nc_ui_action_find(name);
    if (idx < 0) {
        ESP_LOGE(TAG, "%s：未知 action %s（nc_ui_data.c 冇）", where, name);
        s_errors++;
        return;
    }
    lv_obj_add_event_cb(obj, action_event_cb, code, (void *)(intptr_t)(idx + 1));
}

// ───────────────────────── 建 widget ─────────────────────────

static void apply_obj_style(lv_obj_t *o, const cJSON *node)
{
    const cJSON *st = cJSON_GetObjectItemCaseSensitive(node, "style");
    if (!cJSON_IsObject(st)) {
        return;
    }
    const char *bg = jstr(st, "bg");
    if (bg != NULL) {
        lv_obj_set_style_bg_color(o, resolve_color(bg, "surface"), 0);
        lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    }
    const cJSON *opa = cJSON_GetObjectItemCaseSensitive(st, "opa");
    if (cJSON_IsNumber(opa)) {
        lv_obj_set_style_bg_opa(o, (lv_opa_t)opa->valueint, 0);
    }
    const char *radius = jstr(st, "radius");
    if (radius != NULL) {
        lv_obj_set_style_radius(o, resolve_radius(radius, 0), 0);
    }
    const cJSON *border = cJSON_GetObjectItemCaseSensitive(st, "border");
    if (cJSON_IsNumber(border)) {
        lv_obj_set_style_border_width(o, border->valueint, 0);
        const char *bc = jstr(st, "border_color");
        lv_obj_set_style_border_color(o, resolve_color(bc, "border"), 0);
    }
    const cJSON *pad = cJSON_GetObjectItemCaseSensitive(st, "pad");
    if (cJSON_IsNumber(pad)) {
        lv_obj_set_style_pad_all(o, pad->valueint, 0);
    }
}

static lv_obj_t *build_node(const cJSON *node, lv_obj_t *parent, const char *where);

static void build_children(const cJSON *node, lv_obj_t *parent, const char *where)
{
    const cJSON *children = cJSON_GetObjectItemCaseSensitive(node, "children");
    const cJSON *ch = NULL;
    cJSON_ArrayForEach(ch, children) {
        char sub[64];
        snprintf(sub, sizeof(sub), "%s/%s", where, jstr(ch, "id") ? jstr(ch, "id") : "?");
        (void)build_node(ch, parent, sub);
    }
}

static void remember_widget(lv_obj_t *obj, const cJSON *node)
{
    const char *id = jstr(node, "id");
    if (id == NULL || s_nwidgets >= UI_MAX_WIDGETS) {
        return;
    }
    snprintf(s_widget_ids[s_nwidgets], UI_ID_MAX, "%s", id);
    s_widgets[s_nwidgets] = obj;
    s_nwidgets++;
}

static lv_obj_t *find_widget(const char *id)
{
    for (int i = 0; i < s_nwidgets; i++) {
        if (strcmp(s_widget_ids[i], id) == 0) {
            return s_widgets[i];
        }
    }
    return NULL;
}

static lv_obj_t *build_node(const cJSON *node, lv_obj_t *parent, const char *where)
{
    const char *type = jstr(node, "type");
    if (type == NULL) {
        ESP_LOGE(TAG, "%s：冇 type", where);
        s_errors++;
        return NULL;
    }
    const int x = jint(node, "x", 0);
    const int y = jint(node, "y", 0);

    if (strcmp(type, "label") == 0) {
        lv_obj_t *lb = lv_label_create(parent);
        const char *text = jstr(node, "text");
        if (text != NULL) {
            lv_label_set_text(lb, text);
        } else {
            lv_label_set_text(lb, "…");
        }
        lv_obj_set_style_text_font(lb, resolve_font(jstr(node, "font")), 0);
        lv_obj_set_style_text_color(lb, resolve_color(jstr(node, "color"), "text"), 0);
        lv_obj_set_pos(lb, x, y);
        remember_widget(lb, node);
        const cJSON *bind = cJSON_GetObjectItemCaseSensitive(node, "bind");
        if (cJSON_IsObject(bind)) {
            const cJSON *spec = cJSON_GetObjectItemCaseSensitive(bind, "text");
            if (spec != NULL) {
                add_bind(lb, BIND_TEXT, spec, where);
            }
        }
        return lb;
    }
    if (strcmp(type, "icon") == 0) {
        const char *glyph = jstr(node, "glyph");
        const uint32_t cp = icon_codepoint(glyph);
        if (cp == 0) {
            ESP_LOGE(TAG, "%s：未知 icon %s", where, glyph ? glyph : "(null)");
            s_errors++;
            return NULL;
        }
        char utf8[8];
        utf8_encode(cp, utf8, sizeof(utf8));
        lv_obj_t *lb = lv_label_create(parent);
        lv_label_set_text(lb, utf8);
        lv_obj_set_style_text_font(lb, s_font_icon, 0);
        lv_obj_set_style_text_color(lb, resolve_color(jstr(node, "color"), "text2"), 0);
        lv_obj_set_pos(lb, x, y);
        remember_widget(lb, node);
        return lb;
    }
    if (strcmp(type, "obj") == 0) {
        lv_obj_t *o = lv_obj_create(parent);
        lv_obj_set_pos(o, x, y);
        lv_obj_set_size(o, jint(node, "w", 100), jint(node, "h", 40));
        apply_obj_style(o, node);
        lv_obj_set_scrollable(o, false);
        remember_widget(o, node);
        build_children(node, o, where);
        return o;
    }
    if (strcmp(type, "switch") == 0) {
        lv_obj_t *sw = lv_switch_create(parent);
        const int w = jint(node, "w", 44);
        const int h = jint(node, "h", 24);
        lv_obj_set_pos(sw, x, y);
        lv_obj_set_size(sw, w, h);
        lv_obj_set_style_bg_color(sw, resolve_color(jstr(node, "track"), "track"),
                                  LV_PART_MAIN);
        lv_obj_set_style_bg_color(sw, resolve_color(jstr(node, "color"), "primary"),
                                  LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(sw, resolve_color(jstr(node, "knob"), "surface"),
                                  LV_PART_KNOB);
        lv_obj_set_style_radius(sw, h / 2, LV_PART_MAIN);
        lv_obj_set_style_radius(sw, h / 2, LV_PART_INDICATOR);
        lv_obj_set_style_radius(sw, h / 2 - 2, LV_PART_KNOB);
        remember_widget(sw, node);
        const cJSON *bind = cJSON_GetObjectItemCaseSensitive(node, "bind");
        if (cJSON_IsObject(bind)) {
            const cJSON *spec = cJSON_GetObjectItemCaseSensitive(bind, "checked");
            if (spec != NULL) {
                add_bind(sw, BIND_CHECKED, spec, where);
            }
        }
        attach_action(sw, jstr(node, "on_change"), LV_EVENT_VALUE_CHANGED, where);
        return sw;
    }
    if (strcmp(type, "bar") == 0) {
        lv_obj_t *bar = lv_bar_create(parent);
        const int w = jint(node, "w", 100);
        const int h = jint(node, "h", 8);
        lv_obj_set_pos(bar, x, y);
        lv_obj_set_size(bar, w, h);
        lv_bar_set_range(bar, 0, 100);
        lv_obj_set_style_radius(bar, h / 2, LV_PART_MAIN);
        lv_obj_set_style_radius(bar, h / 2, LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(bar, resolve_color(jstr(node, "track"), "track"),
                                  LV_PART_MAIN);
        lv_obj_set_style_bg_color(bar, resolve_color(jstr(node, "color"), "primary"),
                                  LV_PART_INDICATOR);
        remember_widget(bar, node);
        return bar;
    }
    if (strcmp(type, "arc") == 0) {
        lv_obj_t *arc = lv_arc_create(parent);
        const int size = jint(node, "w", jint(node, "h", 48));
        const int lw = jint(node, "line_width", 6);
        lv_obj_set_pos(arc, x, y);
        lv_obj_set_size(arc, size, size);
        lv_arc_set_range(arc, 0, 100);
        lv_obj_set_style_arc_width(arc, lw, LV_PART_MAIN);
        lv_obj_set_style_arc_width(arc, lw, LV_PART_INDICATOR);
        lv_obj_set_style_arc_color(arc, resolve_color(jstr(node, "track"), "track"),
                                   LV_PART_MAIN);
        lv_obj_set_style_arc_color(arc, resolve_color(jstr(node, "color"), "primary"),
                                   LV_PART_INDICATOR);
        remember_widget(arc, node);
        return arc;
    }
    if (strcmp(type, "button") == 0) {
        lv_obj_t *btn = lv_button_create(parent);
        const int w = jint(node, "w", 80);
        const int h = jint(node, "h", 32);
        const char *kind = jstr(node, "kind");
        lv_obj_set_pos(btn, x, y);
        lv_obj_set_size(btn, w, h);
        lv_obj_set_style_radius(btn, resolve_radius(jstr(node, "radius"), 8), 0);
        if (kind != NULL && strcmp(kind, "danger") == 0) {
            lv_obj_set_style_bg_color(btn, resolve_color("danger_bg", "danger_bg"), 0);
            lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
            lv_obj_set_style_border_width(btn, 0, 0);
        } else if (kind != NULL && strcmp(kind, "secondary") == 0) {
            lv_obj_set_style_bg_color(btn, resolve_color("surface", "surface"), 0);
            lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
            lv_obj_set_style_border_width(btn, 1, 0);
            lv_obj_set_style_border_color(btn, resolve_color("border", "border"), 0);
        } else {
            lv_obj_set_style_bg_color(btn, resolve_color("primary", "primary"), 0);
            lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
            lv_obj_set_style_border_width(btn, 0, 0);
        }
        lv_obj_t *lb = lv_label_create(btn);
        lv_label_set_text(lb, jstr(node, "text") ? jstr(node, "text") : "");
        lv_obj_set_style_text_font(lb, resolve_font(jstr(node, "font")), 0);
        lv_obj_set_style_text_color(lb, lv_color_white(), 0);
        lv_obj_center(lb);
        remember_widget(btn, node);
        attach_action(btn, jstr(node, "on_press"), LV_EVENT_CLICKED, where);
        return btn;
    }

    ESP_LOGE(TAG, "%s：未知 type %s", where, type);
    s_errors++;
    return NULL;
}

// ───────────────────────── nav／focus ─────────────────────────

static void focus_apply(void)
{
    for (int i = 0; i < s_nnav; i++) {
        lv_obj_set_style_outline_width(s_nav[i], 0, 0);
    }
    if (s_nnav <= 0) {
        return;
    }
    if (s_nav_focus < 0) {
        s_nav_focus = 0;
    }
    if (s_nav_focus >= s_nnav) {
        s_nav_focus = s_nnav - 1;
    }
    lv_obj_t *o = s_nav[s_nav_focus];
    lv_obj_set_style_outline_color(o, resolve_color("primary", "primary"), 0);
    lv_obj_set_style_outline_width(o, s_focus_w, 0);
    lv_obj_set_style_outline_pad(o, s_focus_pad, 0);
}

static void load_nav(const cJSON *page)
{
    s_nnav = 0;
    const cJSON *nav = cJSON_GetObjectItemCaseSensitive(page, "nav");
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, nav) {
        if (s_nnav >= UI_MAX_NAV) {
            break;
        }
        const char *id = jstr(it, "id");
        lv_obj_t *o = (id != NULL) ? find_widget(id) : NULL;
        if (o == NULL) {
            ESP_LOGE(TAG, "nav id %s 找唔到 widget", id ? id : "(null)");
            s_errors++;
            continue;
        }
        s_nav[s_nnav++] = o;
    }
    s_nav_focus = 0;
}

// ───────────────────────── page load ─────────────────────────

static void page_reset(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_clean(scr);
    s_nwidgets = 0;
    s_nbinds = 0;
    s_nnav = 0;
    s_nav_focus = 0;
}

static bool build_page(const char *json, size_t len, const char *src, bool from_fat)
{
    cJSON *page = cJSON_ParseWithLength(json, len);
    if (page == NULL) {
        ESP_LOGE(TAG, "%s page 不是合法 JSON", src);
        s_errors++;
        return false;
    }
    const cJSON *meta = cJSON_GetObjectItemCaseSensitive(page, "meta");
    const cJSON *root = cJSON_GetObjectItemCaseSensitive(page, "root");
    if (!cJSON_IsObject(meta) || !cJSON_IsObject(root)) {
        ESP_LOGE(TAG, "%s page 缺 meta／root", src);
        s_errors++;
        cJSON_Delete(page);
        return false;
    }
    const char *pid = jstr(meta, "id");
    if (pid == NULL) {
        ESP_LOGE(TAG, "%s page meta.id 缺失", src);
        s_errors++;
        cJSON_Delete(page);
        return false;
    }

    page_reset();
    const uint32_t err0 = s_errors;
    // screen style
    lv_obj_t *scr = lv_screen_active();
    const cJSON *sst = cJSON_GetObjectItemCaseSensitive(root, "style");
    if (cJSON_IsObject(sst)) {
        lv_obj_set_style_bg_color(scr, resolve_color(jstr(sst, "bg"), "bg"), 0);
        lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    }
    lv_obj_set_scrollable(scr, false);
    build_children(root, scr, pid);

    const cJSON *upd = cJSON_GetObjectItemCaseSensitive(page, "update");
    s_update_every = cJSON_IsObject(upd) ? jint(upd, "every", 20) : 20;
    if (s_update_every <= 0) {
        s_update_every = 20;
    }
    load_nav(page);
    focus_apply();

    if (s_page != NULL) {
        cJSON_Delete(s_page);
    }
    s_page = page;
    snprintf(s_page_id, sizeof(s_page_id), "%s", pid);
    s_loaded = true;
    s_from_fat = from_fat;
    s_loads++;
    const uint32_t page_errors = s_errors - err0;
    ESP_LOGI(TAG, "page %s（%s）：%d widgets、%d bindings、%d nav、update %d tick、errors %u",
             s_page_id, src, s_nwidgets, s_nbinds, s_nnav, s_update_every,
             (unsigned)page_errors);
    if (page_errors > 0) {
        ESP_LOGE(TAG, "spec 有 %u 個錯（畫面可能唔完整；唔會靜默）", (unsigned)page_errors);
    }
    return s_nwidgets > 0;
}

static bool load_embedded_page(void)
{
    return build_page((const char *)_binary_ui_page_settings_json_start,
                      emb_len(_binary_ui_page_settings_json_start,
                              _binary_ui_page_settings_json_end),
                      "embed", false);
}

static bool load_fat_page(void)
{
    struct stat st;
    if (stat(UI_PAGE_PATH, &st) != 0) {
        return false;
    }
    size_t len = 0;
    char *buf = read_file(UI_PAGE_PATH, UI_BUF_MAX, &len);
    if (buf == NULL) {
        ESP_LOGE(TAG, "%s 讀唔到（>%u B？）", UI_PAGE_PATH, (unsigned)UI_BUF_MAX);
        s_errors++;
        return false;
    }
    const bool ok = build_page(buf, len, "fat", true);
    free(buf);
    if (ok) {
        s_fat_mtime = (uint32_t)st.st_mtime;
        s_fat_size = (long)st.st_size;
        s_reloads++;
    }
    return ok;
}

// ───────────────────────── 對外 ─────────────────────────

bool nc_ui_init(void)
{
    if (s_inited) {
        return true;
    }
    nc_ui_data_init();
    if (!load_fonts()) {
        return false;
    }
    if (!load_theme_icons()) {
        return false;
    }
    s_inited = true;
    ESP_LOGI(TAG, "UI runtime 就緒（LVGL JSON spec v1；%d 個 binding key、%d 個 action）",
             NC_UI_MAX_BIND_KEYS, nc_ui_action_count());
    return true;
}

int nc_ui_load(void)
{
    if (!s_inited && !nc_ui_init()) {
        return 0;
    }
    if (load_fat_page()) {
        ESP_LOGI(TAG, "spec 來源：FAT %s（熱載入）", UI_PAGE_PATH);
        return s_nwidgets;
    }
    ESP_LOGI(TAG, "spec 來源：內嵌 ui_design/pages/settings.json");
    if (load_embedded_page()) {
        return s_nwidgets;
    }
    return 0;
}

void nc_ui_request_reload(void)
{
    s_reload_req = true;
}

void nc_ui_tick(uint32_t now_ms)
{
    if (!s_loaded) {
        return;
    }
    s_tick++;
    if (s_reload_req) {
        s_reload_req = false;
        ESP_LOGI(TAG, "熱載入：ui.reload action");
        if (!load_fat_page()) {
            ESP_LOGW(TAG, "FAT page 載入失敗 → 保留目前畫面");
        }
    } else if (now_ms - s_last_watch_ms >= 1000u) {
        s_last_watch_ms = now_ms;
        struct stat st;
        if (stat(UI_PAGE_PATH, &st) == 0) {
            if ((uint32_t)st.st_mtime != s_fat_mtime || (long)st.st_size != s_fat_size) {
                ESP_LOGI(TAG, "熱載入：%s 有變（mtime %u→%u size %ld→%ld）",
                         UI_PAGE_PATH, (unsigned)s_fat_mtime, (unsigned)st.st_mtime,
                         s_fat_size, (long)st.st_size);
                if (!load_fat_page()) {
                    ESP_LOGW(TAG, "FAT page 載入失敗 → 保留目前畫面");
                }
            }
        }
    }
    if (s_update_every > 0 && (s_tick % (uint32_t)s_update_every) == 0) {
        for (int i = 0; i < s_nbinds; i++) {
            apply_bind(&s_binds[i]);
        }
    }
}

void nc_ui_focus_next(int delta)
{
    if (s_nnav <= 0) {
        return;
    }
    s_nav_focus = (s_nav_focus + delta) % s_nnav;
    if (s_nav_focus < 0) {
        s_nav_focus += s_nnav;
    }
    focus_apply();
}

void nc_ui_confirm(void)
{
    if (s_nnav <= 0) {
        return;
    }
    lv_obj_t *o = s_nav[s_nav_focus];
    if (lv_obj_check_type(o, &lv_switch_class)) {
        s_apply_guard = true;
        lv_obj_set_checked(o, !lv_obj_is_checked(o));
        s_apply_guard = false;
        lv_obj_send_event(o, LV_EVENT_VALUE_CHANGED, NULL);
    } else {
        lv_obj_send_event(o, LV_EVENT_CLICKED, NULL);
    }
}

bool nc_ui_exit(void)
{
    return false;   // 單頁；多頁導覽 M3
}

void nc_ui_stat(nc_ui_stat_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->loaded = s_loaded;
    out->from_fat = s_from_fat;
    out->page_id = s_page_id;
    out->src = s_from_fat ? "fat" : "embed";
    out->widgets = s_nwidgets;
    out->bindings = s_nbinds;
    out->nav = s_nnav;
    out->reloads = s_reloads;
    out->errors = s_errors;
    out->loads = s_loads;
}
