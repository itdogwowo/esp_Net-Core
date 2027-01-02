// nc_ui_spec.c — JSON spec → LVGL（設計層解釋器）。
//
// 輸入（優先次序）：
//   pages：FAT `/data/ui/pages/<id>.json`（熱載入）→ 內嵌 `firmware/components/ui/lvgl/pages/*.json` pack；
//          開機頁 = FAT `/data/ui/start`（純文字 id）→ project.json 的 start／pages[0]。
//          舊 `/data/ui/page.json` 仍然支援（當係 settings 頁覆蓋，dev 相容）。
//   theme：FAT `/data/ui/theme.json` → 內嵌 `firmware/components/ui/lvgl/theme.json`
//   icons：FAT `/data/ui/icons.json` → 內嵌 `firmware/components/ui/lvgl/icons.json`
//   fonts：FAT `/data/ui/fonts/*.bin`（zh／icon／zh_s）有就用，否則內嵌
//          `firmware/components/ui/lvgl/fonts/*.bin`；三顆都 1 s watch＋熱載入。
//
// 只支援 spec v1 的子集（同 `firmware/components/ui/lvgl/README.md` 一致）：
//   screen／obj／label／icon／switch／bar／arc／button；
//   bind: text／checked／value（單 key 或 {fmt,args}，%s）；
//   on_change（switch）／on_press（button）→ 具名 action；
//   nav[]：只做焦點外框（輸入 M3 才接）；update.every：每 N tick 套 bindings。
// 未知 type／token／key／action／缺字一律大聲報錯，唔會靜默畫錯。
#include "nc_ui_spec.h"
#include "nc_mode_catalog.h"
#include "nc_mode_state.h"
#include "nc_state_db.h"
#include "nc_state_var.h"
#include <stdatomic.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

// UI（控制面板）→ pixel 管線：產品冇 pixel 時呢兩個符號唔存在（weak → NULL），
// 卡片就只顯示；有 pixel（Show／測試映像）就真係「選了就播」。
__attribute__((weak)) esp_err_t nc_px_paint_request_mode(uint16_t id, uint16_t delay_ms);
__attribute__((weak)) uint16_t  nc_px_paint_current_mode(void);
__attribute__((weak)) uint16_t  nc_px_paint_pending_mode(void);
__attribute__((weak)) int32_t   nc_px_paint_pending_ms(void);
// 效果步數／時間：效果以「步」定義，實際時間 = 步數 × frame_interval_ms（2026-12-08）。
__attribute__((weak)) uint32_t  nc_px_paint_steps_played(void);
__attribute__((weak)) uint32_t  nc_px_paint_steps_total(void);
__attribute__((weak)) uint16_t  nc_px_paint_interval_ms(void);
// 播放狀態：0=PLAYING、1=PAUSED、2=STOPPED（停＝保持最後一格，唔熄燈）。
__attribute__((weak)) uint8_t   nc_px_paint_play_state(void);

// NCSTORE 的 key：上次選的模式（(type<<8)|id；0 = 未選）。
// key 定義搬去 nc_mode_catalog.h（paint 開機要用同一條；唔好兩邊各自寫死）。
static void cp_draw_wheel(void);
static const char *cp_mode_name_by_id(uint16_t id)
{
    for (uint32_t i = 0; i < nc_mode_catalog_count(); i++) {
        const nc_mode_ent_t *e = nc_mode_catalog_at(i);
        if (e != NULL && e->id == id) {
            return e->name;
        }
    }
    return NULL;
}

static int cp_mode_count(void);
static const char *cp_mode_name(int idx);

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "cJSON.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "lvgl.h"
#include "nc_ui_data.h"
#include "nc_ui_registry.h"
#include "nc_ui_watch.h"
#include "nc4_bus.h"
#include "nc4_espnow.h"
#include "nc_clock.h"
#include "nc_display_settings.h"
#include "nc_state.h"
#include "nc_ui_pages_gen.h"

static const char *TAG = "ui_spec";

// 一個圖層一個 stamp；唔再共用 struct stat 的輸出（之前 theme 對比值被
// icons stat 覆蓋，結果 theme 每秒都「有變」→ 全層 reload + 洗版）。
static nc_ui_file_stamp_t s_watch_theme;
static nc_ui_file_stamp_t s_watch_icons;
static nc_ui_file_stamp_t s_watch_osd;
static nc_ui_file_stamp_t s_watch_font_zh;
static nc_ui_file_stamp_t s_watch_font_icon;
static nc_ui_file_stamp_t s_watch_font_zh_s;

#define UI_PAGE_PATH   "/data/ui/page.json"        // 舊：settings 頁覆蓋（dev 相容）
#define UI_PAGES_DIR   "/data/ui/pages"            // <id>.json（熱載入）
#define UI_START_PATH  "/data/ui/start"            // 純文字 page id（dev 熱切頁）
#define UI_ACTION_PATH "/data/ui/action"           // 純文字 "action [arg]"（dev 觸發 action）
#define UI_THEME_PATH  "/data/ui/theme.json"
#define UI_ICONS_PATH  "/data/ui/icons.json"
#define UI_OSD_PATH    "/data/ui/osd.json"
#define UI_FONT_ZH_PATH    "/data/ui/fonts/zh_hant_16.bin"
#define UI_FONT_ICON_PATH  "/data/ui/fonts/icons_16.bin"
#define UI_FONT_ZH_S_PATH  "/data/ui/fonts/zh_hant_12.bin"
#define UI_FONT_MAX_BYTES  (256u * 1024u)
#define UI_PAGE_PATH_MAX 64

#define UI_MAX_WIDGETS  64
#define UI_MAX_BINDINGS 24
#define UI_MAX_NAV      32
#define UI_MAX_COLORS   20
#define UI_MAX_NUMS     10
#define UI_MAX_ICONS    80
#define UI_ID_MAX       32
#define UI_PAGE_ID_MAX  24
#define UI_KEY_MAX      32
#define UI_FMT_MAX      56
#define UI_ARG_MAX      4
#define UI_NAME_MAX     24
#define UI_BUF_MAX      (24 * 1024)   // page.json 上限；超過就明示拒絕

// 前置宣告（theme 熱載入會 rebuild 當前 page）
static bool load_page_any(const char *id);
static bool build_page(const char *json, size_t len, const char *src, bool from_fat);
static bool rebuild_page_in_place(void);
static void nc_cp_on_page_loaded(const char *id);
static void flow_page_loaded(const char *id);
static bool flow_confirm(void);
static bool flow_adjust(int delta);
static bool flow_exit(void);
static void flow_remote_sync(void);
static void flow_now_sync(void);
static bool s_cp_pending_init;
static int s_cp_section, s_cp_edit, s_cp_cursor, s_cp_active_idx, s_cp_bright;
static bool s_cp_need_final_refr;
static bool s_cp_need_snap;
static lv_obj_t *s_cp_target_card;
static void cp_place_frame(lv_obj_t *card, bool animate, bool edit);
static bool s_cp_active;
static void cp_rotary(int delta);
static void cp_confirm(void);
static bool cp_back(void);
static void nc_cp_reset(void);
static void cp_update_timer(void);
static void ui_ext_mode_poll(uint32_t now_ms);

// 計時卡（pixel_controller 底部）：步數 → 實際時間（步 × frame_interval_ms）。
static lv_obj_t *s_cp_timer_val, *s_cp_timer_chip, *s_cp_timer_bar;
// 進度條軌道：滿寬同左邊界**由設計稿決定**（track 的 w／x），C 側唔再寫死 276／10
// —— 設計改版面（例如卡片收窄）唔會令條靜靜爆界或者對唔齊。
static lv_obj_t *s_cp_timer_track;
static uint32_t s_cp_timer_seen = 0xFFFFFFFFu;
static int32_t  s_cp_timer_state = -1;
static int32_t  s_cp_timer_ps = -1;
static uint16_t s_cp_timer_cur;      // 計時卡上一次顯示的 mode（chip 文字用）
static uint32_t s_cp_timer_last_ms;
static uint32_t s_cp_timer_bar_w;    // 進度條目前寬度（px；滿 = track 寬，倒數要減）
static uint32_t s_cp_timer_log_bar = 0xFFFFFFFFu;
static bool     s_cp_timer_full_logged;   // 滿寬來源只 log 一次（版面／id 打錯要睇得出）
static uint32_t s_cp_timer_log_s = 0xFFFFFFFFu;

// CP-F（display-only）冇 pixel 管線：計時卡用「目錄所選 mode 的長度」做 UI 預覽倒數。
// 只影響顯示，唔會寫 content／paint 狀態。
static uint16_t s_cp_preview_id;
static uint32_t s_cp_preview_start_ms;
// 圈尾行為（loop／next／stop）：跟 ui.json 的 `on_end`（nc_ui_registry 解析）。
static bool     s_cp_preview_stopped;    // on_end=stop：凍結 00:00，直到轉模式

// ── 外部模式設定請求（display-only NC4 0x3105 → LVGL loop）────────────────
// NC4 handler 喺 decode 任務呼叫 nc_ui_mode_request()；LVGL 唔 thread-safe，所以用
// seqlock 交一個 pending request 畀 nc_ui_tick()，由 lvgl_task 真正套用（同 UI confirm
// 一樣更新輪盤／NCSTORE last mode／倒數），但唔入 edit 模式、唔會郁游標。
static _Atomic uint32_t s_ext_mode_seq;
static uint16_t s_ext_mode_req_id;
static uint16_t s_ext_mode_req_delay;
static uint8_t  s_ext_mode_req_bright;
static uint32_t s_ext_mode_seen_seq;
static bool     s_ext_mode_pending;
static uint16_t s_ext_mode_pending_id;
static uint8_t  s_ext_mode_pending_bright;
static uint32_t s_ext_mode_apply_at;

// firmware 內嵌設計（lvgl_task/CMakeLists.txt 的 target_add_binary_data）
extern const uint8_t _binary_ui_theme_json_start[];
extern const uint8_t _binary_ui_theme_json_end[];
extern const uint8_t _binary_ui_theme_dark_json_start[];
extern const uint8_t _binary_ui_theme_dark_json_end[];
extern const uint8_t _binary_ui_osd_json_start[];
extern const uint8_t _binary_ui_osd_json_end[];
extern const uint8_t _binary_ui_icons_json_start[];
extern const uint8_t _binary_ui_icons_json_end[];
extern const uint8_t _binary_ui_font_zh_bin_start[];
extern const uint8_t _binary_ui_font_zh_bin_end[];
extern const uint8_t _binary_ui_font_icon_bin_start[];
extern const uint8_t _binary_ui_font_icon_bin_end[];
extern const uint8_t _binary_ui_font_zh_s_bin_start[];
extern const uint8_t _binary_ui_font_zh_s_bin_end[];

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
    BIND_CHART,        // 每次 update 推一個 sample 入 lv_chart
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
    lv_chart_series_t *series;    // BIND_CHART
    uint32_t        chart_max;
    uint32_t        chart_div;    // 原始值 ÷ div（heap bytes → KB）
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
static lv_font_t *s_font_zh_s;

// ── page ──
static cJSON    *s_page;
static char      s_page_id[24];
static bool      s_loaded;
static bool      s_from_fat;
static bool      s_focus_color_set;
static lv_color_t s_focus_color;
static bool      s_use_list_frame;      // home：用一個移動 focus frame（同 control panel 手法）
static bool      s_cp_page;             // pixel_controller：自己個綠色 frame，唔用 generic outline
static lv_obj_t *s_list_frame;
static bool      s_list_frame_shown;
static int s_lf_from_x, s_lf_from_y, s_lf_from_w, s_lf_from_h;
static int s_lf_to_x, s_lf_to_y, s_lf_to_w, s_lf_to_h;
static bool      s_apply_guard;         // 程式改 state 時唔好觸發 action
static lv_obj_t *s_widgets[UI_MAX_WIDGETS];
static char      s_widget_ids[UI_MAX_WIDGETS][UI_ID_MAX];
static uint8_t   s_widget_press[UI_MAX_WIDGETS];   // widget 有 on_press → nav_auto_rows 自動可選
static int       s_nwidgets;
// 8 KB static BSS；只喺 LVGL task／event 用，放 PSRAM 以留 internal RAM 畀
// WiFi／TinyUSB CDC（EXT_RAM_BSS_ATTR 冇開時自動照舊 internal BSS）。
static ui_bind_t s_binds[UI_MAX_BINDINGS] EXT_RAM_BSS_ATTR;
static int       s_nbinds;
static lv_obj_t *s_nav[UI_MAX_NAV];
static int       s_nnav;
static int       s_nav_focus;
static lv_obj_t *s_edit_obj;   // 正在用旋鈕改值的 slider（NULL = 唔係 edit）
static int       s_flow_edit_code;  // RenderDock flow 第二層：0 none、1 now channel、2 now opt、3 now sel、4 remote nodes
static int       s_update_every = 20;
static uint32_t  s_tick;
static uint32_t  s_reloads;
static uint32_t  s_errors;
static uint32_t  s_loads;
static bool      s_reload_req;
static uint32_t  s_selftest_pages;
static uint32_t  s_selftest_fails;
static int       s_selftest_left;
static int       s_selftest_idx;
static int       s_selftest_cycles;
static char      s_selftest_restore[UI_PAGE_ID_MAX];
static uint32_t  s_selftest_themes;
static uint32_t  s_selftest_fonts;
static int       s_theme_soak_left;
static int       s_font_soak_left;
static uint32_t  s_font_soak_fails;
static int       s_input_soak_left;
static int       s_input_soak_step;
static int       s_input_soak_cycle;
static uint32_t  s_selftest_inputs;
static uint32_t  s_selftest_input_fails;
static int       s_slider_soak_left;
static int       s_slider_soak_step;
static int       s_slider_soak_orig;
static bool      s_soak_active;
static char      s_slider_restore[UI_PAGE_ID_MAX];
static uint32_t  s_selftest_sliders;
static uint32_t  s_selftest_slider_fails;
static char      s_theme_id[24];
static bool      s_theme_dark;          // 內嵌主題選擇：false=light、true=dark
static uint8_t   s_theme_dark_saved;    // NVS 持久值
static nc_state_t *s_theme_nvs;
static nc_ui_osd_cfg_t s_osd_cfg;
static uint32_t  s_osd_gen = 1;
static bool      s_font_zh_fat;
static bool      s_font_icon_fat;
static bool      s_font_zh_s_fat;
static bool      s_inited;
static uint32_t  s_last_watch_ms;
static uint32_t  s_fat_mtime;
static long      s_fat_size;
static char      s_fat_path[UI_PAGE_PATH_MAX];   // 現時 page 的 FAT 路徑（"" = 內嵌）
static uint32_t  s_start_mtime;
static long      s_start_size;
static uint32_t  s_action_mtime;
static long      s_action_size;
static char      s_history[8][24];               // page 返回棧
static int       s_history_focus[8];             // 對應 s_history：離開時嘅 nav focus index
static int       s_history_n;
static int       s_pending_focus = -1;           // page.back：load 前先放返入去，避免首幀 focus 0
static bool      s_focus_no_anim;                // build／restore：第一幀要即刻到位，唔好由 0 動畫滑去

// 具名 action 綁定（可以有 arg，例如 page.enter "settings"）
#define UI_MAX_ACTION_BINDS 24
typedef struct {
    int  idx;
    bool pass_value;        // slider on_change：用當前 value 做 arg
    char arg[UI_ID_MAX];
} ui_action_bind_t;
static ui_action_bind_t s_action_binds[UI_MAX_ACTION_BINDS];
static int s_n_action_binds;

// ── 直接 command descriptor（唔經具名 action）──
// JSON：
//   "on_press": { "cmd":"0x3105", "data":[3, {"from":"self.value"}] }
//   "on_press": [ {"cmd":"0x3105","data":[3]}, {"cmd":"0x1501","data":[100]} ]
// data item：byte literal／self.value／item.id／state:<key>／{"from":...}
#define UI_MAX_CMD_BINDS 16
#define UI_MAX_CMD_STEPS 4
#define UI_MAX_CMD_ARGS  8
typedef enum {
    CMD_ARG_LIT = 0,
    CMD_ARG_SELF,
    CMD_ARG_ITEM,
    CMD_ARG_STATE,
    CMD_ARG_STATEVAR,
} ui_cmd_arg_kind_t;
typedef struct {
    uint8_t kind;
    uint8_t lit;
    char    key[UI_KEY_MAX];
} ui_cmd_arg_t;
typedef struct {
    uint16_t cmd;
    uint8_t  nargs;
    ui_cmd_arg_t args[UI_MAX_CMD_ARGS];
} ui_cmd_step_t;
typedef struct {
    bool     pass_value;
    char     item_arg[UI_ID_MAX];
    uint8_t  nsteps;
    ui_cmd_step_t steps[UI_MAX_CMD_STEPS];
} ui_cmd_bind_t;
// 18 KB 靜態陣列唔要再佔 internal RAM；第一次有 page 用 direct command
// descriptor 才由 PSRAM 配一次（default 8 頁全部冇用，0 B）。事件 callback
// 會保存 &s_cmd_binds[i]，所以 lifetime 要跟成個 runtime（唔 free）。
static ui_cmd_bind_t *s_cmd_binds;
static int s_n_cmd_binds;

static const char *jstr(const cJSON *o, const char *k);
static bool ui_arg_resolve(const char *raw, char *out, size_t cap);

// ── page-scoped timers（JSON timers；render 只負責 due，UI 負責 dispatch）──
#define UI_MAX_PAGE_TIMERS 8
typedef struct {
    uint32_t timer_id;
    int      action_idx;
    bool     one_shot;
    char     arg[UI_ID_MAX];
} ui_page_timer_t;
static ui_page_timer_t s_page_timers[UI_MAX_PAGE_TIMERS];
static int s_n_page_timers;

static void page_timers_stop(void)
{
    for (int i = 0; i < s_n_page_timers; i++) {
        if (s_page_timers[i].timer_id != 0) {
            (void)nc_timer_cancel(s_page_timers[i].timer_id);
            s_page_timers[i].timer_id = 0;
        }
    }
    s_n_page_timers = 0;
}

static void page_timers_poll(void)
{
    if (s_n_page_timers <= 0) {
        return;
    }
    nc_timer_due_t due[UI_MAX_PAGE_TIMERS];
    const int n = nc_timer_take_due(due, UI_MAX_PAGE_TIMERS);
    for (int i = 0; i < n; i++) {
        for (int j = 0; j < s_n_page_timers; j++) {
            ui_page_timer_t *t = &s_page_timers[j];
            if (t->timer_id != due[i].id) {
                continue;
            }
            const int action_idx = t->action_idx;
            char arg[UI_ID_MAX];
            snprintf(arg, sizeof(arg), "%s", t->arg);
            if (t->one_shot) {
                t->timer_id = 0;      // timer 已 inactive；清 record
            }
            if (action_idx >= 0) {
                if (arg[0] == '\0') {
                    nc_ui_action_call(action_idx, NULL);
                } else {
                    char av[UI_ID_MAX];
                    if (ui_arg_resolve(arg, av, sizeof(av))) {
                        nc_ui_action_call(action_idx, av);
                    }
                }
            }
            break;
        }
    }
    // compact records（page timers 少，直接重建）
    int w = 0;
    for (int i = 0; i < s_n_page_timers; i++) {
        if (s_page_timers[i].timer_id != 0) {
            if (w != i) {
                s_page_timers[w] = s_page_timers[i];
            }
            w++;
        }
    }
    s_n_page_timers = w;
}

static void page_timers_start(const cJSON *page)
{
    page_timers_stop();
    const cJSON *timers = cJSON_GetObjectItemCaseSensitive(page, "timers");
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, timers) {
        if (s_n_page_timers >= UI_MAX_PAGE_TIMERS || !cJSON_IsObject(it)) {
            break;
        }
        const cJSON *every = cJSON_GetObjectItemCaseSensitive(it, "every");
        const cJSON *after = cJSON_GetObjectItemCaseSensitive(it, "after");
        const bool repeat = cJSON_IsNumber(every);
        const int ms = cJSON_IsNumber(every) ? every->valueint
                     : (cJSON_IsNumber(after) ? after->valueint : 0);
        const char *action = jstr(it, "action");
        if (ms < 50 || action == NULL || action[0] == '\0') {
            ESP_LOGE(TAG, "timers[%d]：every/after（≥50 ms）或 action 缺失", s_n_page_timers);
            s_errors++;
            continue;
        }
        const int aidx = nc_ui_action_find(action);
        if (aidx < 0) {
            ESP_LOGE(TAG, "timers[%d]：未知 action %s", s_n_page_timers, action);
            s_errors++;
            continue;
        }
        const uint64_t due = nc_clock_now_us() + (uint64_t)ms * 1000u;
        const int id = nc_timer_add(due, (uint32_t)ms * 1000u, repeat, 0);
        if (id < 0) {
            ESP_LOGE(TAG, "timers[%d]：timer 表滿", s_n_page_timers);
            s_errors++;
            continue;
        }
        ui_page_timer_t *t = &s_page_timers[s_n_page_timers++];
        memset(t, 0, sizeof(*t));
        t->timer_id = (uint32_t)id;
        t->action_idx = aidx;
        t->one_shot = !repeat;
        const char *arg = jstr(it, "arg");
        if (arg != NULL) {
            if (strncmp(arg, "var:", 4) == 0) {
                uint32_t id = 0;
                if (!nc_state_var_key(arg + 4, &id)) {
                    ESP_LOGE(TAG, "timers[%d]：未知 state 變量 %s", s_n_page_timers,
                             arg + 4);
                    s_errors++;
                    continue;
                }
            }
            snprintf(t->arg, sizeof(t->arg), "%s", arg);
        }
    }
}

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

// 動態文字（mode 名、list title／desc、頁面 meta）唔喺 pages JSON，build-time
// validator 掃唔到；真機遇到字型冇嘅字只會畫方框。用 LVGL 同一個 glyph lookup
// 大聲 warn（同一字串只 warn 一次，避免每 tick 洗版），方便日後補字型。
static void ui_warn_missing_glyphs(const char *where, const lv_font_t *f, const char *text)
{
    if (f == NULL || text == NULL || text[0] == '\0') {
        return;
    }
    char miss[48];
    size_t n = 0;
    const unsigned char *p = (const unsigned char *)text;
    while (*p != '\0') {
        uint32_t cp;
        int len;
        if (*p < 0x80) {
            cp = *p;
            len = 1;
        } else if ((*p & 0xE0) == 0xC0 && p[1] != '\0') {
            cp = ((uint32_t)(*p & 0x1F) << 6) | (p[1] & 0x3F);
            len = 2;
        } else if ((*p & 0xF0) == 0xE0 && p[1] != '\0' && p[2] != '\0') {
            cp = ((uint32_t)(*p & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) |
                 (p[2] & 0x3F);
            len = 3;
        } else if ((*p & 0xF8) == 0xF0 && p[1] != '\0' && p[2] != '\0' &&
                   p[3] != '\0') {
            cp = ((uint32_t)(*p & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12) |
                 ((uint32_t)(p[2] & 0x3F) << 6) | (p[3] & 0x3F);
            len = 4;
        } else {
            cp = *p;
            len = 1;
        }
        if (cp >= 0x80) {
            lv_font_glyph_dsc_t d;
            const bool ok = lv_font_get_glyph_dsc(f, &d, cp, 0);
            if (!ok || d.is_placeholder) {
                if (n + (size_t)len < sizeof(miss)) {
                    memcpy(miss + n, p, (size_t)len);
                    n += (size_t)len;
                }
            }
        }
        p += len;
    }
    if (n == 0) {
        return;
    }
    miss[n] = '\0';
    static uint32_t s_last_missing_hash;
    uint32_t h = 2166136261u;
    for (const char *q = where; q != NULL && *q != '\0'; q++) {
        h = (h ^ (uint8_t)*q) * 16777619u;
    }
    for (const char *q = text; *q != '\0'; q++) {
        h = (h ^ (uint8_t)*q) * 16777619u;
    }
    h = (h ^ (uint32_t)(uintptr_t)f) * 16777619u;
    if (h == s_last_missing_hash) {
        return;
    }
    s_last_missing_hash = h;
    ESP_LOGW(TAG, "%s：字型缺字「%s」（原文：%s）→ 真機會變方框，要補字型",
             where, miss, text);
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
    if (strcmp(role, "zh_s") == 0) {
        return (s_font_zh_s != NULL) ? s_font_zh_s : s_font_zh;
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
    case 48: return &lv_font_montserrat_48;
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

static nc_ui_file_stamp_t ui_file_stamp_now(const char *path)
{
    nc_ui_file_stamp_t now = {0};
    struct stat st;
    if (stat(path, &st) == 0) {
        now.present = true;
        now.mtime = (uint32_t)st.st_mtime;
        now.size = (long)st.st_size;
    }
    return now;
}

// 載入成功定失敗都好，同步「已處理版本」：同一個壞檔只會試一次／warn 一次，
// 檔案再改（mtime 或 size 唔同）先再試。
static void ui_watch_snapshot(nc_ui_file_stamp_t *seen, const char *path)
{
    const nc_ui_file_stamp_t now = ui_file_stamp_now(path);
    nc_ui_stamp_store(seen, &now);
}

// 每個圖層自己 poll 自己嘅 stamp；有變先 TRUE，並即刻記低呢個版本。
static bool ui_watch_poll(nc_ui_file_stamp_t *seen, const char *path)
{
    const nc_ui_file_stamp_t now = ui_file_stamp_now(path);
    if (!nc_ui_stamp_changed(seen, &now)) {
        return false;
    }
    nc_ui_stamp_store(seen, &now);
    return true;
}

static bool parse_theme(const char *json, size_t len)
{
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (root == NULL) {
        ESP_LOGE(TAG, "theme.json 不是合法 JSON");
        return false;
    }
    // 先 parse 落 temporary，通過驗證才一次過 commit：壞 theme 唔會留低半套色。
    // 唔用 static BSS：呢幾支 temporary 只在 parse 其間用得著（最多 ~3.4 KB），
    // 用完 free；唔好長期佔 internal RAM（WiFi 已編入的 16 MB 版本要留位）。
    ui_color_t *tmp_colors = malloc(sizeof(*tmp_colors) * UI_MAX_COLORS);
    ui_num_t *tmp_radii = malloc(sizeof(*tmp_radii) * UI_MAX_NUMS);
    ui_num_t *tmp_fonts = malloc(sizeof(*tmp_fonts) * UI_MAX_NUMS);
    if (tmp_colors == NULL || tmp_radii == NULL || tmp_fonts == NULL) {
        ESP_LOGE(TAG, "theme temp 配置失敗（%u bytes）",
                 (unsigned)(sizeof(*tmp_colors) * UI_MAX_COLORS +
                            sizeof(*tmp_radii) * UI_MAX_NUMS +
                            sizeof(*tmp_fonts) * UI_MAX_NUMS));
        cJSON_Delete(root);
        free(tmp_colors);
        free(tmp_radii);
        free(tmp_fonts);
        return false;
    }
    char id[sizeof(s_theme_id)];
    int ncolors = 0;
    int nradii = 0;
    int nfonts = 0;
    int focus_w = s_focus_w;
    int focus_pad = s_focus_pad;
    const cJSON *tid = cJSON_GetObjectItemCaseSensitive(root, "id");
    if (cJSON_IsString(tid) && tid->valuestring != NULL) {
        snprintf(id, sizeof(id), "%s", tid->valuestring);
    } else {
        snprintf(id, sizeof(id), "?");
    }
    const cJSON *colors = cJSON_GetObjectItemCaseSensitive(root, "colors");
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, colors) {
        if (ncolors >= UI_MAX_COLORS || it->string == NULL) {
            continue;
        }
        if (!cJSON_IsString(it) || it->valuestring == NULL) {
            continue;
        }
        snprintf(tmp_colors[ncolors].name, sizeof(tmp_colors[ncolors].name), "%s", it->string);
        tmp_colors[ncolors].color =
            lv_color_hex((uint32_t)strtoul(it->valuestring, NULL, 16));
        ncolors++;
    }
    const cJSON *radii = cJSON_GetObjectItemCaseSensitive(root, "radii");
    cJSON_ArrayForEach(it, radii) {
        if (nradii >= UI_MAX_NUMS || it->string == NULL || !cJSON_IsNumber(it)) {
            continue;
        }
        snprintf(tmp_radii[nradii].name, sizeof(tmp_radii[nradii].name), "%s", it->string);
        tmp_radii[nradii].v = it->valueint;
        nradii++;
    }
    const cJSON *fonts = cJSON_GetObjectItemCaseSensitive(root, "fonts");
    cJSON_ArrayForEach(it, fonts) {
        if (nfonts >= UI_MAX_NUMS || it->string == NULL || !cJSON_IsNumber(it)) {
            continue;
        }
        snprintf(tmp_fonts[nfonts].name, sizeof(tmp_fonts[nfonts].name), "%s",
                 it->string);
        tmp_fonts[nfonts].v = it->valueint;
        nfonts++;
    }
    const cJSON *focus = cJSON_GetObjectItemCaseSensitive(root, "focus");
    if (cJSON_IsObject(focus)) {
        focus_w = jint(focus, "width", focus_w);
        focus_pad = jint(focus, "pad", focus_pad);
    }
    cJSON_Delete(root);
    if (ncolors == 0) {
        ESP_LOGE(TAG, "theme.json 冇 colors");
        free(tmp_colors);
        free(tmp_radii);
        free(tmp_fonts);
        return false;
    }
    memcpy(s_colors, tmp_colors, (size_t)ncolors * sizeof(s_colors[0]));
    s_ncolors = ncolors;
    memcpy(s_radii, tmp_radii, (size_t)nradii * sizeof(s_radii[0]));
    s_nradii = nradii;
    memcpy(s_theme_fonts, tmp_fonts, (size_t)nfonts * sizeof(s_theme_fonts[0]));
    s_nfonts = nfonts;
    snprintf(s_theme_id, sizeof(s_theme_id), "%s", id);
    s_focus_w = focus_w;
    s_focus_pad = focus_pad;
    free(tmp_colors);
    free(tmp_radii);
    free(tmp_fonts);
    return true;
}

static bool parse_icons(const char *json, size_t len)
{
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (root == NULL) {
        ESP_LOGE(TAG, "icons.json 不是合法 JSON");
        return false;
    }
    ui_icon_t *tmp_icons = malloc(sizeof(*tmp_icons) * UI_MAX_ICONS);
    if (tmp_icons == NULL) {
        ESP_LOGE(TAG, "icons temp 配置失敗（%u bytes）",
                 (unsigned)(sizeof(*tmp_icons) * UI_MAX_ICONS));
        cJSON_Delete(root);
        return false;
    }
    int nicons = 0;
    const cJSON *icons = cJSON_GetObjectItemCaseSensitive(root, "icons");
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, icons) {
        if (nicons >= UI_MAX_ICONS || it->string == NULL || !cJSON_IsString(it)) {
            continue;
        }
        snprintf(tmp_icons[nicons].name, sizeof(tmp_icons[nicons].name), "%s", it->string);
        tmp_icons[nicons].cp = (uint32_t)strtoul(it->valuestring, NULL, 0);
        nicons++;
    }
    cJSON_Delete(root);
    if (nicons == 0) {
        ESP_LOGE(TAG, "icons.json 冇 icons");
        free(tmp_icons);
        return false;
    }
    memcpy(s_icons, tmp_icons, (size_t)nicons * sizeof(s_icons[0]));
    s_nicons = nicons;
    free(tmp_icons);
    return true;
}

static bool load_theme(void)
{
    size_t len = 0;
    char *buf = read_file(UI_THEME_PATH, 64 * 1024, &len);
    bool ok;
    if (buf != NULL) {
        ok = parse_theme(buf, len);
        free(buf);
        if (!ok) {
            goto out;
        }
    } else {
        const uint8_t *ts = s_theme_dark ? _binary_ui_theme_dark_json_start
                                         : _binary_ui_theme_json_start;
        const uint8_t *te = s_theme_dark ? _binary_ui_theme_dark_json_end
                                         : _binary_ui_theme_json_end;
        ok = parse_theme((const char *)ts, emb_len(ts, te));
    }
    if (ok) {
        ESP_LOGD(TAG, "theme=%s（%s）：%d 色／%d radius／%d 字級／focus %d+%d",
                 s_theme_id, s_watch_theme.present ? "FAT" : "embed",
                 s_ncolors, s_nradii, s_nfonts, s_focus_w, s_focus_pad);
    }
out:
    ui_watch_snapshot(&s_watch_theme, UI_THEME_PATH);
    return ok;
}

static bool load_icons(void)
{
    size_t len = 0;
    char *buf = read_file(UI_ICONS_PATH, 64 * 1024, &len);
    bool ok;
    if (buf != NULL) {
        ok = parse_icons(buf, len);
        free(buf);
    } else {
        ok = parse_icons((const char *)_binary_ui_icons_json_start,
                         emb_len(_binary_ui_icons_json_start, _binary_ui_icons_json_end));
    }
    ui_watch_snapshot(&s_watch_icons, UI_ICONS_PATH);
    if (ok) {
        ESP_LOGD(TAG, "icons：%d 個（%s）", s_nicons,
                 s_watch_icons.present ? "FAT" : "embed");
    }
    return ok;
}

static uint16_t osd_color565(const char *token, const char *def_token)
{
    return lv_color_to_u16(resolve_color(token, def_token));
}

static void osd_defaults(nc_ui_osd_cfg_t *c)
{
    memset(c, 0, sizeof(*c));
    c->bars = true;
    c->w = 320;
    c->h = 18;
    c->bg565 = 0x0861u;
    c->fg565 = 0xEF5Du;
    snprintf(c->prefix, sizeof(c->prefix), "OSD");
    c->n_fields = 3;
    snprintf(c->fields[0], sizeof(c->fields[0]), "heap");
    snprintf(c->fields[1], sizeof(c->fields[1]), "bright");
    snprintf(c->fields[2], sizeof(c->fields[2]), "fps");
    c->n_bars = 3;
    c->bar565[0] = osd_color565("success", "success");
    c->bar565[1] = osd_color565("warning", "warning");
    c->bar565[2] = osd_color565("primary", "primary");
}

// 讀 /ui/osd.json（冇就用內嵌）；parse 失敗保留舊 cfg。
static bool load_osd_config(void)
{
    size_t len = 0;
    char *buf = read_file(UI_OSD_PATH, 16 * 1024, &len);
    const char *json = buf;
    const uint8_t *emb_s = _binary_ui_osd_json_start;
    size_t emb_len_v = emb_len(emb_s, _binary_ui_osd_json_end);
    if (json == NULL) {
        json = (const char *)emb_s;
        len = emb_len_v;
    }
    cJSON *root = cJSON_ParseWithLength(json, len);
    if (root == NULL) {
        ESP_LOGE(TAG, "osd.json 不是合法 JSON%s", buf ? "（FAT）" : "（內嵌）");
        free(buf);
        ui_watch_snapshot(&s_watch_osd, UI_OSD_PATH);
        return false;
    }
    nc_ui_osd_cfg_t c;
    osd_defaults(&c);
    const cJSON *align = cJSON_GetObjectItemCaseSensitive(root, "align");
    if (cJSON_IsString(align) && align->valuestring != NULL) {
        c.align = (strcmp(align->valuestring, "bottom") == 0) ? 1u : 0u;
    }
    c.x = (int16_t)jint(root, "x", c.x);
    c.y = (int16_t)jint(root, "y", c.y);
    c.w = (uint16_t)jint(root, "w", c.w);
    c.h = (uint16_t)jint(root, "h", c.h);
    const cJSON *bg = cJSON_GetObjectItemCaseSensitive(root, "bg");
    const cJSON *fg = cJSON_GetObjectItemCaseSensitive(root, "fg");
    c.bg565 = osd_color565(cJSON_IsString(bg) ? bg->valuestring : NULL, "surface");
    c.fg565 = osd_color565(cJSON_IsString(fg) ? fg->valuestring : NULL, "text");
    const cJSON *bars = cJSON_GetObjectItemCaseSensitive(root, "bars");
    if (cJSON_IsBool(bars)) {
        c.bars = cJSON_IsTrue(bars);
    }
    const cJSON *pre = cJSON_GetObjectItemCaseSensitive(root, "prefix");
    if (cJSON_IsString(pre) && pre->valuestring != NULL) {
        snprintf(c.prefix, sizeof(c.prefix), "%s", pre->valuestring);
    }
    const cJSON *fields = cJSON_GetObjectItemCaseSensitive(root, "fields");
    c.n_fields = 0;
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, fields) {
        if (c.n_fields >= NC_UI_OSD_FIELDS_MAX || !cJSON_IsString(it)) {
            break;
        }
        if (strcmp(it->valuestring, "heap") != 0 && strcmp(it->valuestring, "bright") != 0 &&
            strcmp(it->valuestring, "fps") != 0) {
            ESP_LOGW(TAG, "osd.json fields 有未知項 %s（略過）", it->valuestring);
            continue;
        }
        snprintf(c.fields[c.n_fields], sizeof(c.fields[0]), "%s", it->valuestring);
        c.n_fields++;
    }
    if (c.n_fields == 0) {
        snprintf(c.fields[0], sizeof(c.fields[0]), "heap");
        c.n_fields = 1;
    }
    const cJSON *bcs = cJSON_GetObjectItemCaseSensitive(root, "bar_colors");
    c.n_bars = 0;
    cJSON_ArrayForEach(it, bcs) {
        if (c.n_bars >= 3 || !cJSON_IsString(it)) {
            break;
        }
        c.bar565[c.n_bars] = osd_color565(it->valuestring, "primary");
        c.n_bars++;
    }
    if (c.n_bars == 0) {
        c.n_bars = 3;
        c.bar565[0] = osd_color565("success", "success");
        c.bar565[1] = osd_color565("warning", "warning");
        c.bar565[2] = osd_color565("primary", "primary");
    }
    if (c.w < 80) {
        c.w = 80;
    }
    if (c.h < 8) {
        c.h = 8;
    }
    if (c.h > 64) {
        c.h = 64;
    }
    s_osd_cfg = c;
    s_osd_gen++;
    ui_watch_snapshot(&s_watch_osd, UI_OSD_PATH);
    ESP_LOGD(TAG, "OSD 配置%s：%s %ux%u y=%d、fields=%u、bars=%u",
             s_watch_osd.present ? "（FAT）" : "（內嵌）", c.align ? "bottom" : "top",
             (unsigned)c.w, (unsigned)c.h, (int)c.y, (unsigned)c.n_fields,
             (unsigned)(c.bars ? c.n_bars : 0));
    cJSON_Delete(root);
    free(buf);
    return true;
}

// 換 theme（dark/light 或 theme.set）：只重讀 theme 一層，再令 OSD 依新 token
// 重算顏色、用新 theme rebuild 當前 page。icons 無變就唔會再 parse icons。
static bool reload_theme_and_page(const char *why)
{
    if (!load_theme()) {
        ESP_LOGW(TAG, "theme 熱載入失敗（%s）→ 保留舊主題", why);
        return false;
    }
    (void)load_osd_config();     // theme token 可能變咗，顏色要重新解析
    if (!rebuild_page_in_place()) {
        ESP_LOGW(TAG, "theme 換咗但 page %s rebuild 失敗", s_page_id);
        return false;
    }
    ESP_LOGI(TAG, "熱載入：%s（theme=%s）", why, s_theme_id);
    return true;
}

// ui.reload action：開發用「強制由 FAT 重新載入圖層」。正常自動熱載入唔行呢條，
// 佢只會 reload 真正變咗嘅 layer。
static bool reload_ui_from_disk(const char *why)
{
    const bool theme_ok = load_theme();
    const bool icons_ok = load_icons();
    const bool osd_ok = load_osd_config();
    if (!theme_ok || !icons_ok) {
        ESP_LOGW(TAG, "%s：theme／icons 無效 → 保留舊設定", why);
        return false;
    }
    if (s_page_id[0] != '\0' && !load_page_any(s_page_id)) {
        ESP_LOGW(TAG, "%s：page %s reload 失敗", why, s_page_id);
        return false;
    }
    ESP_LOGI(TAG, "熱載入：%s（theme=%s、icons=%d、osd=%s）", why, s_theme_id,
             s_nicons, osd_ok ? "ok" : "FAIL");
    return true;
}

static lv_font_t *create_font(const char *name, const char *path,
                              const uint8_t *start, const uint8_t *end, bool *from_fat)
{
    // 靜態載入：glyph bitmap 一次過 copy 出來（zh glyf ~100 KB → libc malloc 落 PSRAM）。
    // FAT `/data/ui/fonts/*.bin` 有就用 FAT（讀入 buffer 再 create，create 完可 free；
    // 靜態載入唔會保留 buffer），否則用內嵌。
    // FAT 檔壞（例如上傳到一半／格式錯）→ 明示 warn 再用內嵌，唔好令成個 UI 跌落
    // demo 頁或者靜靜用錯字型。
    *from_fat = false;
    size_t len = 0;
    char *buf = read_file(path, UI_FONT_MAX_BYTES, &len);
    const void *src = start;
    size_t src_len = emb_len(start, end);
    lv_binfont_dsc_t dsc;
    lv_font_t *f = NULL;
    if (buf != NULL) {
        memset(&dsc, 0, sizeof(dsc));
        dsc.buffer = buf;
        dsc.buffer_size = (uint32_t)len;
        dsc.dynamic_glyph_load = false;
        f = lv_binfont_create_ex(&dsc);
        if (f != NULL) {
            *from_fat = true;
            src_len = len;
        } else {
            ESP_LOGW(TAG, "binfont %s：FAT %s 載入失敗（%u B）→ 用內嵌",
                     name, path, (unsigned)len);
        }
        free(buf);
    }
    if (f == NULL) {
        memset(&dsc, 0, sizeof(dsc));
        dsc.buffer = src;
        dsc.buffer_size = (uint32_t)src_len;
        dsc.dynamic_glyph_load = false;
        f = lv_binfont_create_ex(&dsc);
    }
    if (f == NULL) {
        ESP_LOGE(TAG, "binfont %s：內嵌字型都載入失敗（%u B）", name, (unsigned)src_len);
    }
    ESP_LOGD(TAG, "binfont %s：%u B（%s）→ %p（line %d）", name, (unsigned)src_len,
             *from_fat ? "fat" : "embed", (void *)f, f ? (int)f->line_height : -1);
    return f;
}

static void font_watch_snapshot(void)
{
    ui_watch_snapshot(&s_watch_font_zh, UI_FONT_ZH_PATH);
    ui_watch_snapshot(&s_watch_font_icon, UI_FONT_ICON_PATH);
    ui_watch_snapshot(&s_watch_font_zh_s, UI_FONT_ZH_S_PATH);
}

static bool load_fonts(void)
{
    s_font_zh = create_font("zh", UI_FONT_ZH_PATH, _binary_ui_font_zh_bin_start,
                            _binary_ui_font_zh_bin_end, &s_font_zh_fat);
    s_font_icon = create_font("icon", UI_FONT_ICON_PATH, _binary_ui_font_icon_bin_start,
                              _binary_ui_font_icon_bin_end, &s_font_icon_fat);
    s_font_zh_s = create_font("zh_s", UI_FONT_ZH_S_PATH, _binary_ui_font_zh_s_bin_start,
                              _binary_ui_font_zh_s_bin_end, &s_font_zh_s_fat);
    if (s_font_zh == NULL || s_font_icon == NULL || s_font_zh_s == NULL) {
        ESP_LOGE(TAG, "binfont 載入失敗（zh=%p icon=%p zh_s=%p）", (void *)s_font_zh,
                 (void *)s_font_icon, (void *)s_font_zh_s);
        return false;
    }
    font_watch_snapshot();
    return true;
}

// 舊字型要等新 page 建好才可以 destroy（舊 widgets 仲用住佢）。
static lv_font_t *s_font_zh_retired;
static lv_font_t *s_font_icon_retired;
static lv_font_t *s_font_zh_s_retired;

static void fonts_destroy_retired(void)
{
    if (s_font_zh_retired != NULL) {
        lv_binfont_destroy(s_font_zh_retired);
        s_font_zh_retired = NULL;
    }
    if (s_font_icon_retired != NULL) {
        lv_binfont_destroy(s_font_icon_retired);
        s_font_icon_retired = NULL;
    }
    if (s_font_zh_s_retired != NULL) {
        lv_binfont_destroy(s_font_zh_s_retired);
        s_font_zh_s_retired = NULL;
    }
}

// 只換字型圖層（唔重建 page）；舊字型留到 caller rebuild 完再 destroy。
static bool reload_fonts(const char *why)
{
    bool zh_fat = false, icon_fat = false, zh_s_fat = false;
    lv_font_t *zh = create_font("zh", UI_FONT_ZH_PATH, _binary_ui_font_zh_bin_start,
                                _binary_ui_font_zh_bin_end, &zh_fat);
    lv_font_t *icon = create_font("icon", UI_FONT_ICON_PATH, _binary_ui_font_icon_bin_start,
                                  _binary_ui_font_icon_bin_end, &icon_fat);
    lv_font_t *zh_s = create_font("zh_s", UI_FONT_ZH_S_PATH, _binary_ui_font_zh_s_bin_start,
                                  _binary_ui_font_zh_s_bin_end, &zh_s_fat);
    if (zh == NULL || icon == NULL || zh_s == NULL) {
        if (zh != NULL) {
            lv_binfont_destroy(zh);
        }
        if (icon != NULL) {
            lv_binfont_destroy(icon);
        }
        if (zh_s != NULL) {
            lv_binfont_destroy(zh_s);
        }
        ESP_LOGW(TAG, "字型熱載入失敗（%s）→ 保留舊字型", why);
        font_watch_snapshot();   // 避免同一壞檔每秒重試
        return false;
    }
    s_font_zh_retired = s_font_zh;
    s_font_icon_retired = s_font_icon;
    s_font_zh_s_retired = s_font_zh_s;
    s_font_zh = zh;
    s_font_icon = icon;
    s_font_zh_s = zh_s;
    s_font_zh_fat = zh_fat;
    s_font_icon_fat = icon_fat;
    s_font_zh_s_fat = zh_s_fat;
    font_watch_snapshot();
    ESP_LOGD(TAG, "字型載入：%s（zh %s／icon %s／zh_s %s）", why,
             zh_fat ? "fat" : "embed", icon_fat ? "fat" : "embed",
             zh_s_fat ? "fat" : "embed");
    return true;
}

// 換新字型＋rebuild 當前頁（soak 等手動路徑）。
static bool reload_fonts_and_page(const char *why)
{
    if (!reload_fonts(why)) {
        return false;
    }
    const bool ok = rebuild_page_in_place();
    fonts_destroy_retired();
    if (!ok) {
        ESP_LOGW(TAG, "新字型 rebuild page 失敗（page %s）", s_page_id);
        return false;
    }
    ESP_LOGI(TAG, "字型熱載入：%s（zh %s／icon %s／zh_s %s）", why,
             s_font_zh_fat ? "fat" : "embed", s_font_icon_fat ? "fat" : "embed",
             s_font_zh_s_fat ? "fat" : "embed");
    return true;
}

// ───────────────────────── binding ─────────────────────────

// binding／input 值來源：變量 → NCSTATE store（唯一）；其他 → 現有 UI data key。
static bool ui_value_str(const char *key, char *out, size_t cap)
{
    if (strncmp(key, "var:", 4) == 0) {
        return nc_state_var_get_str(key + 4, out, cap);
    }
    return nc_ui_key_str(key, out, cap);
}

static bool ui_value_u32(const char *key, uint32_t *out)
{
    if (strncmp(key, "var:", 4) == 0) {
        int64_t v = 0;
        if (!nc_state_var_get_i64(key + 4, &v)) {
            return false;
        }
        *out = (uint32_t)v;
        return true;
    }
    return nc_ui_key_u32(key, out);
}

static bool ui_value_bool(const char *key, bool *out)
{
    if (strncmp(key, "var:", 4) == 0) {
        int64_t v = 0;
        if (!nc_state_var_get_i64(key + 4, &v)) {
            return false;
        }
        *out = (v != 0);
        return true;
    }
    return nc_ui_key_bool(key, out);
}

// named action arg／timer arg：字面字串，或者 "var:<name>"（讀 NCSTATE store）。
static bool ui_arg_resolve(const char *raw, char *out, size_t cap)
{
    if (raw == NULL) {
        return false;
    }
    if (strncmp(raw, "var:", 4) == 0) {
        if (!nc_state_var_get_str(raw + 4, out, cap)) {
            ESP_LOGW(TAG, "state 變量 %s 讀唔到（SSOT 冇值／名錯）", raw + 4);
            return false;
        }
        return true;
    }
    snprintf(out, cap, "%s", raw);
    return true;
}

static void format_bind(const ui_bind_t *b, char *out, size_t cap)
{
    if (b->fmt[0] == '\0') {
        if (!ui_value_str(b->key, out, cap)) {
            snprintf(out, cap, "?%s", b->key);
        }
        return;
    }
    char argv[UI_ARG_MAX][48];
    for (int i = 0; i < b->nargs; i++) {
        if (!ui_value_str(b->args[i], argv[i], sizeof(argv[i]))) {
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
        if (!ui_value_bool(b->key, &v)) {
            return;
        }
        if (v != b->last_b) {
            s_apply_guard = true;
            lv_obj_set_checked(b->obj, v);
            s_apply_guard = false;
            b->last_b = v;
        }
    } else if (b->kind == BIND_CHART) {
        uint32_t v = 0;
        if (!ui_value_u32(b->key, &v) || b->series == NULL) {
            return;
        }
        if (b->chart_div > 1) {
            v /= b->chart_div;
        }
        if (v > b->chart_max) {
            v = b->chart_max;
        }
        lv_chart_set_next_value((lv_obj_t *)b->obj, b->series, (int32_t)v);
    } else {
        uint32_t v = 0;
        if (!ui_value_u32(b->key, &v)) {
            return;
        }
        if ((int32_t)v > 100) {
            v = 100;
        }
        if (v != b->last_u) {
            if (lv_obj_check_type(b->obj, &lv_bar_class)) {
                lv_bar_set_value(b->obj, (int32_t)v, LV_ANIM_OFF);
            } else if (lv_obj_check_type(b->obj, &lv_slider_class)) {
                if ((uint32_t)lv_slider_get_value(b->obj) != v) {
                    lv_slider_set_value(b->obj, (int32_t)v, LV_ANIM_OFF);
                }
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
    if (strncmp(key, "var:", 4) == 0) {
        uint32_t id = 0;
        if (!nc_state_var_key(key + 4, &id)) {
            ESP_LOGE(TAG, "%s：未知 state 變量 %s（NCSTATE 冇）", where, key + 4);
            s_errors++;
            return false;
        }
        return true;
    }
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

static bool cmd_parse_u16(const cJSON *v, uint16_t *out)
{
    if (cJSON_IsNumber(v)) {
        *out = (uint16_t)v->valueint;
        return true;
    }
    if (cJSON_IsString(v) && v->valuestring != NULL) {
        char *end = NULL;
        const unsigned long n = strtoul(v->valuestring, &end, 0);
        if (end != v->valuestring && *end == '\0') {
            *out = (uint16_t)n;
            return true;
        }
    }
    return false;
}

static bool cmd_arg_parse(const cJSON *v, ui_cmd_arg_t *out)
{
    const char *from = NULL;
    if (cJSON_IsObject(v)) {
        from = jstr(v, "from");
        if (from == NULL) {
            return false;
        }
    } else if (cJSON_IsString(v)) {
        from = v->valuestring;
    } else if (cJSON_IsNumber(v)) {
        out->kind = CMD_ARG_LIT;
        out->lit = (uint8_t)(v->valueint & 0xFF);
        return true;
    } else {
        return false;
    }
    if (strcmp(from, "self.value") == 0) {
        out->kind = CMD_ARG_SELF;
        return true;
    }
    if (strcmp(from, "item.id") == 0) {
        out->kind = CMD_ARG_ITEM;
        return true;
    }
    if (strncmp(from, "state:", 6) == 0 && from[6] != '\0') {
        if (!nc_ui_key_known(from + 6)) {
            ESP_LOGE(TAG, "command data：未知 state key %s（nc_ui_data.c 冇）", from + 6);
            return false;
        }
        out->kind = CMD_ARG_STATE;
        snprintf(out->key, sizeof(out->key), "%s", from + 6);
        return true;
    }
    if (strncmp(from, "var:", 4) == 0 && from[4] != '\0') {
        uint32_t id = 0;
        if (!nc_state_var_key(from + 4, &id)) {
            ESP_LOGE(TAG, "command data：未知 state 變量 %s（NCSTATE 冇）", from + 4);
            return false;
        }
        out->kind = CMD_ARG_STATEVAR;
        snprintf(out->key, sizeof(out->key), "%s", from + 4);
        return true;
    }
    char *end = NULL;
    const unsigned long n = strtoul(from, &end, 0);
    if (end != from && *end == '\0') {
        out->kind = CMD_ARG_LIT;
        out->lit = (uint8_t)(n & 0xFF);
        return true;
    }
    return false;
}

static bool cmd_step_parse(const cJSON *o, ui_cmd_step_t *st)
{
    const cJSON *cv = cJSON_GetObjectItemCaseSensitive(o, "cmd");
    if (!cmd_parse_u16(cv, &st->cmd)) {
        return false;
    }
    st->nargs = 0;
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(o, "data");
    const cJSON *d = NULL;
    cJSON_ArrayForEach(d, data) {
        if (st->nargs >= UI_MAX_CMD_ARGS) {
            return false;
        }
        if (!cmd_arg_parse(d, &st->args[st->nargs])) {
            return false;
        }
        st->nargs++;
    }
    return true;
}

static void cmd_event_cb(lv_event_t *e)
{
    if (s_apply_guard) {
        return;
    }
    const ui_cmd_bind_t *b = (const ui_cmd_bind_t *)lv_event_get_user_data(e);
    if (b == NULL) {
        return;
    }
    lv_obj_t *obj = lv_event_get_target(e);
    int self_val = b->pass_value ? (int)lv_slider_get_value(obj) : 0;
    unsigned long item_val = strtoul(b->item_arg, NULL, 0);
    for (int si = 0; si < b->nsteps; si++) {
        const ui_cmd_step_t *st = &b->steps[si];
        uint8_t payload[UI_MAX_CMD_ARGS];
        bool bad_var = false;
        for (int ai = 0; ai < st->nargs; ai++) {
            const ui_cmd_arg_t *a = &st->args[ai];
            uint32_t v = 0;
            switch (a->kind) {
            case CMD_ARG_SELF: v = (uint32_t)self_val; break;
            case CMD_ARG_ITEM: v = (uint32_t)item_val; break;
            case CMD_ARG_STATE: (void)nc_ui_key_u32(a->key, &v); break;
            case CMD_ARG_STATEVAR: {
                int64_t sv = 0;
                if (!nc_state_var_get_i64(a->key, &sv)) {
                    ESP_LOGW(TAG, "cmd 0x%04X：state 變量 %s 讀唔到（跳過）",
                             (unsigned)st->cmd, a->key);
                    bad_var = true;
                } else {
                    v = (uint32_t)sv;
                }
                break;
            }
            default: v = a->lit; break;
            }
            payload[ai] = (uint8_t)(v & 0xFF);
        }
        if (bad_var) {
            continue;
        }
        const esp_err_t err = nc4_bus_local_send(st->cmd, payload, st->nargs);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "cmd 0x%04X 送出失敗：%s",
                     (unsigned)st->cmd, esp_err_to_name(err));
        } else {
            ESP_LOGI(TAG, "cmd 0x%04X → nctx（%u B）", (unsigned)st->cmd,
                     (unsigned)st->nargs);
        }
    }
}

static void action_event_cb(lv_event_t *e)
{
    if (s_apply_guard) {
        return;
    }
    const ui_action_bind_t *b = (const ui_action_bind_t *)lv_event_get_user_data(e);
    if (b == NULL || b->idx < 0) {
        return;
    }
    if (b->pass_value) {
        lv_obj_t *obj = lv_event_get_target(e);
        char val[12];
        snprintf(val, sizeof(val), "%d", (int)lv_slider_get_value(obj));
        nc_ui_action_call(b->idx, val);
        return;
    }
    if (b->arg[0] == '\0') {
        nc_ui_action_call(b->idx, NULL);
        return;
    }
    char av[UI_ID_MAX];
    if (ui_arg_resolve(b->arg, av, sizeof(av))) {
        nc_ui_action_call(b->idx, av);
    }
}

// spec 的 on_press／on_change 可以係：
//   "page.enter"                                   → 無 arg
//   { "action":"page.enter", "arg":"settings" }    → 有 arg
static void attach_action(lv_obj_t *obj, const cJSON *spec, lv_event_code_t code,
                          const char *where, bool pass_value, const char *item_arg)
{
    if (spec == NULL) {
        return;
    }
    // 直接 command descriptor（object 有 cmd，或 array of steps）。
    if ((cJSON_IsObject(spec) && cJSON_GetObjectItemCaseSensitive(spec, "cmd") != NULL) ||
        cJSON_IsArray(spec)) {
        if (s_n_cmd_binds >= UI_MAX_CMD_BINDS) {
            ESP_LOGE(TAG, "%s：command 綁定超過 %d 個", where, UI_MAX_CMD_BINDS);
            s_errors++;
            return;
        }
        if (s_cmd_binds == NULL) {
            s_cmd_binds = heap_caps_malloc(sizeof(*s_cmd_binds) * UI_MAX_CMD_BINDS,
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (s_cmd_binds == NULL) {
                s_cmd_binds = malloc(sizeof(*s_cmd_binds) * UI_MAX_CMD_BINDS);
            }
            if (s_cmd_binds == NULL) {
                ESP_LOGE(TAG, "%s：command 綁定 buffer 配置失敗（%u B）", where,
                         (unsigned)(sizeof(*s_cmd_binds) * UI_MAX_CMD_BINDS));
                s_errors++;
                return;
            }
        }
        ui_cmd_bind_t *cb = &s_cmd_binds[s_n_cmd_binds];
        memset(cb, 0, sizeof(*cb));
        cb->pass_value = pass_value;
        if (item_arg != NULL) {
            snprintf(cb->item_arg, sizeof(cb->item_arg), "%s", item_arg);
        }
        if (cJSON_IsArray(spec)) {
            const cJSON *st = NULL;
            cJSON_ArrayForEach(st, spec) {
                if (cb->nsteps >= UI_MAX_CMD_STEPS ||
                    !cJSON_IsObject(st) ||
                    !cmd_step_parse(st, &cb->steps[cb->nsteps])) {
                    ESP_LOGE(TAG, "%s：command step 唔合法", where);
                    s_errors++;
                    return;
                }
                cb->nsteps++;
            }
        } else if (!cmd_step_parse(spec, &cb->steps[0])) {
            ESP_LOGE(TAG, "%s：command descriptor 唔合法", where);
            s_errors++;
            return;
        } else {
            cb->nsteps = 1;
        }
        if (cb->nsteps == 0) {
            ESP_LOGE(TAG, "%s：command 冇 step", where);
            s_errors++;
            return;
        }
        s_n_cmd_binds++;
        lv_obj_add_event_cb(obj, cmd_event_cb, code, cb);
        return;
    }
    const char *name = NULL;
    const char *arg = NULL;
    if (cJSON_IsString(spec)) {
        name = spec->valuestring;
    } else if (cJSON_IsObject(spec)) {
        name = jstr(spec, "action");
        arg = jstr(spec, "arg");
    } else {
        ESP_LOGE(TAG, "%s：action 要字串或 {action,arg}", where);
        s_errors++;
        return;
    }
    if (name == NULL) {
        ESP_LOGE(TAG, "%s：action 缺 name", where);
        s_errors++;
        return;
    }
    if (arg != NULL && strlen(arg) >= UI_ID_MAX) {
        ESP_LOGE(TAG, "%s：action arg 太長", where);
        s_errors++;
        return;
    }
    if (arg != NULL && strncmp(arg, "var:", 4) == 0) {
        uint32_t id = 0;
        if (!nc_state_var_key(arg + 4, &id)) {
            ESP_LOGE(TAG, "%s：未知 state 變量 %s（NCSTATE 冇）", where, arg + 4);
            s_errors++;
            return;
        }
    }
    if (s_n_action_binds >= UI_MAX_ACTION_BINDS) {
        ESP_LOGE(TAG, "%s：action 綁定超過 %d 個", where, UI_MAX_ACTION_BINDS);
        s_errors++;
        return;
    }
    const int idx = nc_ui_action_find(name);
    if (idx < 0) {
        ESP_LOGE(TAG, "%s：未知 action %s（nc_ui_data.c 冇）", where, name);
        s_errors++;
        return;
    }
    ui_action_bind_t *b = &s_action_binds[s_n_action_binds++];
    b->idx = idx;
    b->pass_value = pass_value;
    const char *use_arg = (arg != NULL) ? arg : item_arg;
    if (use_arg != NULL) {
        snprintf(b->arg, sizeof(b->arg), "%s", use_arg);
    }
    lv_obj_add_event_cb(obj, action_event_cb, code, b);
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
        const char *bg2 = jstr(st, "bg2");
        const char *grad = jstr(st, "grad");
        if (bg2 != NULL && grad != NULL) {
            lv_obj_set_style_bg_grad_color(o, resolve_color(bg2, "surface"), 0);
            lv_obj_set_style_bg_grad_dir(o, strcmp(grad, "hor") == 0 ? LV_GRAD_DIR_HOR : LV_GRAD_DIR_VER, 0);
        }
    }
    const cJSON *opa = cJSON_GetObjectItemCaseSensitive(st, "opa");
    if (cJSON_IsNumber(opa)) {
        lv_obj_set_style_bg_opa(o, (lv_opa_t)opa->valueint, 0);
    }
    lv_obj_set_style_pad_all(o, 0, 0);
    const cJSON *rad = cJSON_GetObjectItemCaseSensitive(st, "radius");
    if (cJSON_IsNumber(rad)) {
        lv_obj_set_style_radius(o, (lv_coord_t)rad->valueint, 0);
    } else {
        const char *radius = jstr(st, "radius");
        if (radius != NULL) {
            lv_obj_set_style_radius(o, resolve_radius(radius, 0), 0);
        }
    }
    const cJSON *border = cJSON_GetObjectItemCaseSensitive(st, "border");
    if (cJSON_IsNumber(border)) {
        lv_obj_set_style_border_width(o, border->valueint, 0);
        const char *bc = jstr(st, "border_color");
        lv_obj_set_style_border_color(o, resolve_color(bc, "border"), 0);
        int bopa = jint(st, "border_opa", 255);
        lv_obj_set_style_border_opa(o, (lv_opa_t)bopa, 0);
    }
    int shadow = jint(st, "shadow", 0);
    if (shadow > 0) {
        lv_obj_set_style_shadow_width(o, shadow, 0);
        lv_obj_set_style_shadow_color(o, resolve_color(jstr(st, "shadow_color"), "border"), 0);
        lv_obj_set_style_shadow_opa(o, (lv_opa_t)jint(st, "shadow_opa", 120), 0);
        lv_obj_set_style_shadow_ofs_y(o, jint(st, "shadow_y", 6), 0);
    }
    const cJSON *pad = cJSON_GetObjectItemCaseSensitive(st, "pad");
    if (cJSON_IsNumber(pad)) {
        lv_obj_set_style_pad_all(o, pad->valueint, 0);
    }
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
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
    s_widget_press[s_nwidgets] =
        (cJSON_GetObjectItemCaseSensitive(node, "on_press") != NULL) ? 1u : 0u;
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
        const char *align = jstr(node, "align");
        if (align != NULL && strcmp(align, "center") == 0) {
            lv_obj_align(lb, LV_ALIGN_CENTER, jint(node, "dx", 0), jint(node, "dy", 0));
        } else {
            lv_obj_set_pos(lb, x, y);
        }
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
        const char *align = jstr(node, "align");
        if (align != NULL && strcmp(align, "center") == 0) {
            lv_obj_align(lb, LV_ALIGN_CENTER, jint(node, "dx", 0), jint(node, "dy", 0));
        } else {
            lv_obj_set_pos(lb, x, y);
        }
        remember_widget(lb, node);
        return lb;
    }
    if (strcmp(type, "list") == 0) {
        const char *items_key = jstr(node, "items");
        if (items_key == NULL || !nc_ui_items_known(items_key)) {
            ESP_LOGE(TAG, "%s：items=%s 唔係已知 provider", where,
                     items_key ? items_key : "(null)");
            s_errors++;
            return NULL;
        }
        const int nitems = nc_ui_items_count(items_key);
        if (nitems <= 0) {
            ESP_LOGW(TAG, "%s：items %s 有 0 項", where, items_key);
        }
        const int w = jint(node, "w", 296);
        const int row_h = jint(node, "row_h", 24);
        const int h = jint(node, "h", (nitems > 0 ? nitems : 1) * row_h);
        // 2026-12-09（renderdock home 設計）：
        //   · show_desc：每行多一行 12 px 描述（設計稿的「模式 · 計時 · 亮度」）
        //   · flat     ：行本身透明、無邊框（由 list 容器做「玻璃面板」），focus 靠 outline
        const bool show_desc = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(node, "show_desc"));
        const bool flat = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(node, "flat"));
        const bool icon_tile = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(node, "icon_tile"));
        const int pad = jint(node, "pad", 0);
        const int row_radius = jint(node, "row_radius", -1);
        const int row_opa = jint(node, "row_opa", flat ? 0 : 255);
        const char *c_row_bg = jstr(node, "row_bg");
        // 深色底頁（renderdock）：行內文字色可以由 spec 覆寫（唔跟 theme 的淺色系）。
        const char *c_text = jstr(node, "row_text");
        const char *c_desc = jstr(node, "row_desc");
        const char *c_icon = jstr(node, "row_icon");
        const char *c_chev = jstr(node, "row_chev");
        lv_obj_t *box = lv_obj_create(parent);
        lv_obj_set_pos(box, x, y);
        lv_obj_set_size(box, w, h);
        apply_obj_style(box, node);
        const cJSON *scroll = cJSON_GetObjectItemCaseSensitive(node, "scroll");
        lv_obj_set_scrollable(box, cJSON_IsBool(scroll) && cJSON_IsTrue(scroll));
        lv_obj_set_scrollbar_mode(box, LV_SCROLLBAR_MODE_OFF);   // 設計稿右側冇 scrollbar
        remember_widget(box, node);
        const cJSON *on_press = cJSON_GetObjectItemCaseSensitive(node, "on_press");
        for (int i = 0; i < nitems; i++) {
            nc_ui_item_t it;
            if (!nc_ui_items_get(items_key, i, &it)) {
                continue;
            }
            const int rw = w - 2 * pad;
            const int rh = row_h - 2;          // 2 px gap（設計稿 row stride 44／高 42）
            lv_obj_t *row = lv_obj_create(box);
            lv_obj_set_pos(row, pad, pad + i * row_h);
            lv_obj_set_size(row, rw, rh);
            lv_obj_set_scrollable(row, false);
            lv_obj_set_style_bg_color(row,
                resolve_color(c_row_bg != NULL ? c_row_bg : "surface", "surface"), 0);
            lv_obj_set_style_bg_opa(row, (lv_opa_t)row_opa, 0);
            lv_obj_set_style_border_width(row, flat ? 0 : 1, 0);
            lv_obj_set_style_border_color(row, resolve_color("border", "border"), 0);
            lv_obj_set_style_radius(row,
                row_radius >= 0 ? (lv_coord_t)row_radius : resolve_radius("list", 3), 0);
            lv_obj_set_style_pad_all(row, 0, 0);
            const uint32_t cp = icon_codepoint(it.icon);
            const int text_x = icon_tile ? 46 : 32;
            const int text_y = show_desc ? (rh >= 42 ? 6 : 0) : (rh - 19) / 2;
            const lv_color_t acc = resolve_color(
                it.accent[0] != '\0' ? it.accent : (c_icon != NULL ? c_icon : "primary"),
                "primary");
            if (cp != 0 && icon_tile) {
                lv_obj_t *tile = lv_obj_create(row);
                lv_obj_set_pos(tile, 6, (rh - 30) / 2);
                lv_obj_set_size(tile, 30, 30);
                lv_obj_set_scrollable(tile, false);
                lv_obj_set_style_bg_color(tile, acc, 0);
                lv_obj_set_style_bg_opa(tile, 24, 0);
                lv_obj_set_style_radius(tile, 9, 0);
                lv_obj_set_style_border_width(tile, 1, 0);
                lv_obj_set_style_border_color(tile, acc, 0);
                lv_obj_set_style_border_opa(tile, 60, 0);
                lv_obj_set_style_pad_all(tile, 0, 0);
                char utf8[8];
                utf8_encode(cp, utf8, sizeof(utf8));
                lv_obj_t *ic = lv_label_create(tile);
                lv_label_set_text(ic, utf8);
                lv_obj_set_style_text_font(ic, s_font_icon, 0);
                lv_obj_set_style_text_color(ic, acc, 0);
                lv_obj_center(ic);
            } else if (cp != 0) {
                char utf8[8];
                utf8_encode(cp, utf8, sizeof(utf8));
                lv_obj_t *ic = lv_label_create(row);
                lv_label_set_text(ic, utf8);
                lv_obj_set_style_text_font(ic, s_font_icon, 0);
                lv_obj_set_style_text_color(ic, resolve_color(c_icon, "text2"), 0);
                lv_obj_set_pos(ic, 8, show_desc ? (rh - 18) / 2 : (rh - 18) / 2);
            }
            lv_obj_t *tt = lv_label_create(row);
            lv_label_set_text(tt, it.title);
            ui_warn_missing_glyphs("list.title", s_font_zh, it.title);
            lv_obj_set_style_text_font(tt, s_font_zh, 0);
            lv_obj_set_style_text_color(tt, resolve_color(c_text, "text"), 0);
            lv_obj_set_pos(tt, text_x, text_y);
            if (show_desc && it.desc[0] != '\0') {
                lv_obj_t *ds = lv_label_create(row);
                lv_label_set_text(ds, it.desc);
                ui_warn_missing_glyphs("list.desc", s_font_zh_s, it.desc);
                lv_obj_set_style_text_font(ds, resolve_font("zh_s"), 0);
                lv_obj_set_style_text_color(ds, resolve_color(c_desc, "text3"), 0);
                lv_obj_set_pos(ds, text_x, rh >= 42 ? 25 : 17);
            }
            const uint32_t chev = icon_codepoint("chevron-right");
            if (chev != 0) {
                char utf8[8];
                utf8_encode(chev, utf8, sizeof(utf8));
                lv_obj_t *ch = lv_label_create(row);
                lv_label_set_text(ch, utf8);
                lv_obj_set_style_text_font(ch, s_font_icon, 0);
                lv_obj_set_style_text_color(ch, resolve_color(c_chev, "text3"), 0);
                lv_obj_set_pos(ch, rw - 20, (rh - 18) / 2);
            }
            if (on_press != NULL) {
                lv_obj_set_clickable(row, true);
                attach_action(row, on_press, LV_EVENT_CLICKED, where, false, it.id);
            }
            if (s_nnav < UI_MAX_NAV) {
                s_nav[s_nnav++] = row;
            } else {
                ESP_LOGE(TAG, "%s：list nav 超過 %d 行", where, UI_MAX_NAV);
                s_errors++;
                break;
            }
        }
        return box;
    }
    if (strcmp(type, "obj") == 0) {
        lv_obj_t *o = lv_obj_create(parent);
        lv_obj_set_pos(o, x, y);
        lv_obj_set_size(o, jint(node, "w", 100), jint(node, "h", 40));
        apply_obj_style(o, node);
        // 2026-12-20：RenderDock home menu 用 generic obj scroll:true（舊 list widget 除外）。
        const cJSON *scroll = cJSON_GetObjectItemCaseSensitive(node, "scroll");
        const bool scroll_ok = cJSON_IsTrue(scroll);
        lv_obj_set_scrollable(o, scroll_ok);
        if (scroll_ok) {
            lv_obj_set_scroll_dir(o, LV_DIR_VER);
            lv_obj_set_scrollbar_mode(o, LV_SCROLLBAR_MODE_OFF);
        }
        const cJSON *on_press = cJSON_GetObjectItemCaseSensitive(node, "on_press");
        if (on_press != NULL) {
            lv_obj_set_clickable(o, true);
            attach_action(o, on_press, LV_EVENT_CLICKED, where, false, NULL);
        }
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
        attach_action(sw, cJSON_GetObjectItemCaseSensitive(node, "on_change"),
                      LV_EVENT_VALUE_CHANGED, where, false, NULL);
        return sw;
    }
    if (strcmp(type, "chart") == 0) {
        lv_obj_t *ch = lv_chart_create(parent);
        const int w = jint(node, "w", 280);
        const int h = jint(node, "h", 100);
        lv_obj_set_pos(ch, x, y);
        lv_obj_set_size(ch, w, h);
        lv_chart_set_type(ch, LV_CHART_TYPE_LINE);
        lv_chart_set_point_count(ch, (uint32_t)jint(node, "points", 32));
        lv_chart_set_range(ch, LV_CHART_AXIS_PRIMARY_Y, 0, (int32_t)jint(node, "range_max", 120));
        lv_chart_set_div_line_count(ch, 4, 4);
        lv_obj_set_style_bg_color(ch, resolve_color("surface", "surface"), 0);
        lv_obj_set_style_bg_opa(ch, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(ch, 1, 0);
        lv_obj_set_style_border_color(ch, resolve_color("border", "border"), 0);
        lv_obj_set_style_radius(ch, resolve_radius("card", 0), 0);
        lv_obj_set_style_line_width(ch, 2, LV_PART_ITEMS);
        lv_obj_set_style_line_color(ch, resolve_color("primary", "primary"), LV_PART_ITEMS);
        lv_obj_set_style_size(ch, 0, 0, LV_PART_INDICATOR);
        lv_obj_set_style_line_color(ch, resolve_color("border", "border"), LV_PART_MAIN);
        remember_widget(ch, node);
        const char *src = jstr(node, "source");
        if (src == NULL) {
            ESP_LOGE(TAG, "%s：chart 要 source key", where);
            s_errors++;
            return ch;
        }
        if (s_nbinds >= UI_MAX_BINDINGS) {
            ESP_LOGE(TAG, "%s：binding 超過 %d 條", where, UI_MAX_BINDINGS);
            s_errors++;
            return ch;
        }
        ui_bind_t *b = &s_binds[s_nbinds++];
        memset(b, 0, sizeof(*b));
        b->obj = ch;
        b->kind = BIND_CHART;
        snprintf(b->key, sizeof(b->key), "%s", strip_state(src));
        if (!bind_key_ok(b->key, where)) {
            s_nbinds--;
            return ch;
        }
        b->chart_max = (uint32_t)jint(node, "range_max", 120);
        const int div = jint(node, "div", 1);
        b->chart_div = (div > 0) ? (uint32_t)div : 1u;
        lv_chart_series_t *se = lv_chart_add_series(ch, resolve_color("primary", "primary"),
                                                   LV_CHART_AXIS_PRIMARY_Y);
        b->series = se;
        if (se == NULL) {
            ESP_LOGE(TAG, "%s：chart add_series 失敗", where);
            s_errors++;
        }
        return ch;
    }
    if (strcmp(type, "slider") == 0) {
        lv_obj_t *sl = lv_slider_create(parent);
        const int w = jint(node, "w", 160);
        const int h = jint(node, "h", 16);
        lv_obj_set_pos(sl, x, y);
        lv_obj_set_size(sl, w, h);
        lv_slider_set_range(sl, 0, 100);
        const int kn = jint(node, "knob_px", 18);
        lv_obj_set_style_bg_color(sl, resolve_color(jstr(node, "track"), "track"),
                                  LV_PART_MAIN);
        lv_obj_set_style_radius(sl, h / 2, LV_PART_MAIN);
        lv_obj_set_style_bg_color(sl, resolve_color(jstr(node, "color"), "primary"),
                                  LV_PART_INDICATOR);
        lv_obj_set_style_radius(sl, h / 2, LV_PART_INDICATOR);
        lv_obj_set_style_bg_color(sl, resolve_color(jstr(node, "knob"), "primary"),
                                  LV_PART_KNOB);
        lv_obj_set_style_pad_all(sl, kn / 4, LV_PART_KNOB);
        lv_obj_set_style_radius(sl, LV_RADIUS_CIRCLE, LV_PART_KNOB);
        remember_widget(sl, node);
        const cJSON *bind = cJSON_GetObjectItemCaseSensitive(node, "bind");
        if (cJSON_IsObject(bind)) {
            const cJSON *vs = cJSON_GetObjectItemCaseSensitive(bind, "value");
            if (vs != NULL) {
                add_bind(sl, BIND_VALUE, vs, where);
            }
        }
        attach_action(sl, cJSON_GetObjectItemCaseSensitive(node, "on_change"),
                      LV_EVENT_VALUE_CHANGED, where, true, NULL);
        return sl;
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
        lv_color_t fg = lv_color_white();
        if (kind != NULL && strcmp(kind, "secondary") == 0) {
            fg = resolve_color("text", "text");
        } else if (kind != NULL && strcmp(kind, "danger") == 0) {
            fg = resolve_color("danger", "danger");
        }
        lv_obj_set_style_text_color(lb, fg, 0);
        lv_obj_center(lb);
        remember_widget(btn, node);
        attach_action(btn, cJSON_GetObjectItemCaseSensitive(node, "on_press"),
                      LV_EVENT_CLICKED, where, false, NULL);
        return btn;
    }

    ESP_LOGE(TAG, "%s：未知 type %s", where, type);
    s_errors++;
    return NULL;
}

// ───────────────────────── nav／focus ─────────────────────────

// 選取框由 0 寬／0 pad 展開＋fade in；比直接切換柔和。
static void focus_anim_cb(void *var, int32_t v)
{
    lv_obj_t *o = (lv_obj_t *)var;
    const int32_t w = (v * s_focus_w) / 1000;
    const int32_t p = (v * s_focus_pad) / 1000;
    lv_obj_set_style_outline_width(o, (lv_coord_t)w, 0);
    lv_obj_set_style_outline_pad(o, (lv_coord_t)p, 0);
    lv_obj_set_style_outline_opa(o, (lv_opa_t)((v * 255) / 1000), 0);
}

static void focus_anim_start(lv_obj_t *o)
{
    lv_anim_delete(o, focus_anim_cb);
    lv_obj_set_style_outline_width(o, 0, 0);
    lv_obj_set_style_outline_pad(o, 0, 0);
    lv_obj_set_style_outline_opa(o, 0, 0);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, o);
    lv_anim_set_values(&a, 0, 1000);
    lv_anim_set_time(&a, 150);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&a, focus_anim_cb);
    lv_anim_start(&a);
}

static void list_frame_anim_cb(void *var, int32_t p)
{
    lv_obj_t *f = (lv_obj_t *)var;
    const int x = s_lf_from_x + (s_lf_to_x - s_lf_from_x) * p / 1000;
    const int y = s_lf_from_y + (s_lf_to_y - s_lf_from_y) * p / 1000;
    const int w = s_lf_from_w + (s_lf_to_w - s_lf_from_w) * p / 1000;
    const int h = s_lf_from_h + (s_lf_to_h - s_lf_from_h) * p / 1000;
    lv_obj_set_pos(f, x, y);
    lv_obj_set_size(f, w, h);
}

// 一個半透明圓角框由上一行滑去新一行；比每行自己 outline 展開更似
// pixel_controller 的 focus frame。frame 係 list box 的 child，所以跟住 scroll。
static void list_frame_place(lv_obj_t *row, bool animate)
{
    lv_obj_t *parent = lv_obj_get_parent(row);
    if (parent == NULL) {
        return;
    }
    if (s_list_frame == NULL || lv_obj_get_parent(s_list_frame) != parent) {
        if (s_list_frame != NULL) {
            lv_obj_delete(s_list_frame);
            s_list_frame = NULL;
        }
        s_list_frame = lv_obj_create(parent);
        lv_obj_remove_flag(s_list_frame, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(s_list_frame, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_bg_opa(s_list_frame, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(s_list_frame, 2, 0);
        lv_obj_set_style_border_opa(s_list_frame, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(s_list_frame, 12, 0);
        lv_obj_set_style_pad_all(s_list_frame, 0, 0);
        lv_obj_move_foreground(s_list_frame);
        s_list_frame_shown = false;
    }
    lv_obj_set_style_border_color(s_list_frame,
        s_focus_color_set ? s_focus_color : resolve_color("primary", "primary"), 0);
    const int tx = lv_obj_get_x(row) - 2;
    const int ty = lv_obj_get_y(row) - 2;
    const int tw = lv_obj_get_width(row) + 4;
    const int th = lv_obj_get_height(row) + 4;
    if (!animate || !s_list_frame_shown) {
        lv_anim_delete(s_list_frame, list_frame_anim_cb);
        lv_obj_set_pos(s_list_frame, tx, ty);
        lv_obj_set_size(s_list_frame, tw, th);
        s_list_frame_shown = true;
        lv_obj_invalidate(s_list_frame);     // 開機第一次：唔可以等下一次 scroll 才畫框
        return;
    }
    s_lf_from_x = lv_obj_get_x(s_list_frame);
    s_lf_from_y = lv_obj_get_y(s_list_frame);
    s_lf_from_w = lv_obj_get_width(s_list_frame);
    s_lf_from_h = lv_obj_get_height(s_list_frame);
    s_lf_to_x = tx; s_lf_to_y = ty; s_lf_to_w = tw; s_lf_to_h = th;
    lv_anim_delete(s_list_frame, list_frame_anim_cb);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_list_frame);
    lv_anim_set_values(&a, 0, 1000);
    lv_anim_set_time(&a, 160);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&a, list_frame_anim_cb);
    lv_anim_start(&a);
}

// home 的 focus 行要喺可視範圍中間（clamp 至 scroll 邊界），咁向下／向上
// 每一步都會跟住郁。舊做法 `lv_obj_scroll_to_view` 只保證「已經 visible」的
// 行唔再捲：由底部向上行，焦點會連續幾步停喺同一 scroll offset，睇落就係
// 「落到去但捲唔返上」。注意 row 的 y 係 parent content 座標，唔受 scroll 影響。
static void list_scroll_focus(lv_obj_t *o, bool animate)
{
    lv_obj_t *p = (o != NULL) ? lv_obj_get_parent(o) : NULL;
    if (p == NULL) {
        return;
    }
    const lv_anim_enable_t an = animate ? LV_ANIM_ON : LV_ANIM_OFF;
    if (!s_use_list_frame) {
        lv_obj_scroll_to_view(o, an);
        return;
    }
    const lv_coord_t vh = lv_obj_get_height(p);
    const lv_coord_t rh = lv_obj_get_height(o);
    lv_coord_t target = lv_obj_get_y(o) - (vh - rh) / 2;
    if (target < 0) target = 0;
    lv_obj_scroll_to_y(p, target, an);
}

static void focus_apply(void)
{
    if (s_cp_page) {
        // Control panel 有自己嘅 cp_frame；generic 的藍色 outline 唔要。
        for (int i = 0; i < s_nnav; i++) {
            lv_anim_delete(s_nav[i], focus_anim_cb);
            lv_obj_set_style_outline_width(s_nav[i], 0, 0);
            lv_obj_set_style_outline_opa(s_nav[i], 0, 0);
        }
        return;
    }
    for (int i = 0; i < s_nnav; i++) {
        lv_anim_delete(s_nav[i], focus_anim_cb);
        lv_obj_set_style_outline_width(s_nav[i], 0, 0);
        lv_obj_set_style_outline_opa(s_nav[i], 0, 0);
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
    lv_obj_t *o = (s_edit_obj != NULL) ? s_edit_obj : s_nav[s_nav_focus];
    if (s_use_list_frame && s_edit_obj == NULL) {
        list_frame_place(o, !s_focus_no_anim);
        if (lv_obj_get_parent(o) != NULL) {
            list_scroll_focus(o, !s_focus_no_anim);
        }
        return;
    }
    lv_obj_set_style_outline_color(o,
        (s_edit_obj != NULL || s_flow_edit_code != 0) ? resolve_color("warning", "warning")
                   : (s_focus_color_set ? s_focus_color
                                        : resolve_color("primary", "primary")), 0);
    if (s_focus_no_anim) {
        focus_anim_cb(o, 1000);       // 第一幀就要完整個框，唔好由 0 淡入
    } else {
        focus_anim_start(o);
    }
    if (lv_obj_get_parent(o) != NULL) {
        lv_obj_scroll_to_view(o, s_focus_no_anim ? LV_ANIM_OFF : LV_ANIM_ON);
    }
}

static void load_nav(const cJSON *page)
{
    // 唔可以清零：list widget 喺 build 期間已經加咗 row 落 nav（page_reset 已經清過）。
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
    // 2026-12-27：nav_auto_rows=true → 唔使再手動列 nav[]；任何有 on_press 嘅
    // widget（按 build 次序）若未喺 nav 就自動補入。首頁 add row 只需加 widget。
    // （row_* 命名都唔再係必要條件；media list 等由 list widget 自己加。）
    const cJSON *auto_rows = cJSON_GetObjectItemCaseSensitive(page, "nav_auto_rows");
    if (cJSON_IsTrue(auto_rows)) {
        for (int i = 0; i < s_nwidgets; i++) {
            if (!s_widget_press[i]) {
                continue;
            }
            bool exists = false;
            for (int k = 0; k < s_nnav; k++) {
                if (s_nav[k] == s_widgets[i]) {
                    exists = true;
                    break;
                }
            }
            if (exists) {
                continue;
            }
            if (s_nnav >= UI_MAX_NAV) {
                ESP_LOGE(TAG, "nav_auto_rows 超過 %d（%s）", UI_MAX_NAV, s_widget_ids[i]);
                s_errors++;
                break;
            }
            s_nav[s_nnav++] = s_widgets[i];
        }
    }
    s_nav_focus = 0;
}

// ───────────────────────── page load ─────────────────────────

static void page_reset(void)
{
    page_timers_stop();
    if (s_list_frame != NULL) {
        lv_anim_delete(s_list_frame, list_frame_anim_cb);
        lv_obj_delete(s_list_frame);
        s_list_frame = NULL;
    }
    s_list_frame_shown = false;
    s_use_list_frame = false;
    s_cp_page = false;
    for (int i = 0; i < s_nnav; i++) {
        lv_anim_delete(s_nav[i], focus_anim_cb);
    }
    lv_obj_t *scr = lv_screen_active();
    lv_obj_clean(scr);
    s_nwidgets = 0;
    s_nbinds = 0;
    s_nnav = 0;
    s_nav_focus = 0;
    s_edit_obj = NULL;
    s_flow_edit_code = 0;
    s_focus_color_set = false;
    s_n_action_binds = 0;   // 舊 widget 已刪；action 綁定表可以重用（唔清會累積爆 24 條）
    s_n_cmd_binds = 0;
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

    // Home 係單層清單：由 category 頁返回時要清 filter，否則會只剩該分類。
    if (strcmp(pid, "home") == 0) {
        nc_ui_registry_set_category("");
    }
    page_reset();
    s_focus_no_anim = false;
    s_use_list_frame = (strcmp(pid, "home") == 0);
    s_cp_page = (strcmp(pid, "pixel_controller") == 0);
    const char *fc = jstr(page, "focus_color");
    if (fc != NULL) {
        s_focus_color = resolve_color(fc, "primary");
        s_focus_color_set = true;
    }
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
    if (s_pending_focus >= 0) {
        if (s_nnav > 0) {
            int want = s_pending_focus;
            if (want >= s_nnav) want = s_nnav - 1;
            s_nav_focus = want;
        }
        s_pending_focus = -1;
    }
    s_focus_no_anim = true;
    lv_obj_update_layout(lv_screen_active());   // scroll 範圍／row coords 未計好之前 scroll_to_y 會 clamp 0
    focus_apply();

    if (s_page != NULL) {
        cJSON_Delete(s_page);
    }
    s_page = page;
    snprintf(s_page_id, sizeof(s_page_id), "%s", pid);
    page_timers_start(page);
    nc_cp_on_page_loaded(pid);
    flow_page_loaded(pid);
    if (!s_cp_page) {
        lv_obj_update_layout(lv_screen_active()); // flow 改完 text／visibility 後重新 layout
        focus_apply();                     // flow 改完 style 之後再畫一次 focus（開機首頁都要）
    }
    s_focus_no_anim = false;
    s_loaded = true;
    s_from_fat = from_fat;
    s_loads++;
    const uint32_t page_errors = s_errors - err0;
    ESP_LOGD(TAG, "page %s（%s）：%d widgets、%d bindings、%d nav、update %d tick、errors %u",
             s_page_id, src, s_nwidgets, s_nbinds, s_nnav, s_update_every,
             (unsigned)page_errors);
    if (page_errors > 0) {
        ESP_LOGE(TAG, "spec 有 %u 個錯（畫面可能唔完整；唔會靜默）", (unsigned)page_errors);
    }
    // 有任何 spec error 都唔算成功：呼叫者（尤其 FAT 熱更新）要保留上一頁，
    // 唔可以靜靜接受一個半完成畫面。
    return page_errors == 0 && s_nwidgets > 0;
}

// 視覺圖層（theme／icons／fonts）變更後，用記憶體入面同一份 page JSON 重建；
// 唔重讀 page 檔（page 層自己嘅 watch 會處理），亦避免壞 page 時 fallback 內嵌。
static bool rebuild_page_in_place(void)
{
    if (s_page == NULL || s_page_id[0] == '\0') {
        return true;
    }
    char *json = cJSON_PrintUnformatted(s_page);
    if (json == NULL) {
        ESP_LOGE(TAG, "page %s JSON 副本失敗 → 保留現有畫面", s_page_id);
        return false;
    }
    const bool from_fat = s_from_fat;
    s_pending_focus = s_nav_focus;
    const bool ok = build_page(json, strlen(json), from_fat ? "fat" : "embed", from_fat);
    cJSON_free(json);
    if (!ok) {
        ESP_LOGW(TAG, "page %s 用新視覺層 rebuild 失敗", s_page_id);
    }
    return ok;
}

static const nc_ui_page_src_t *find_page_src(const char *id)
{
    size_t n = 0;
    const nc_ui_page_src_t *all = nc_ui_pages_all(&n);
    for (size_t i = 0; i < n; i++) {
        if (strcmp(all[i].id, id) == 0) {
            return &all[i];
        }
    }
    return NULL;
}

// /data/ui/start：純文字 page id（dev 熱切頁；有就優先過 project start）。
static bool read_start_file(char *out, size_t cap)
{
    FILE *f = fopen(UI_START_PATH, "rb");
    if (f == NULL) {
        return false;
    }
    char buf[UI_ID_MAX];
    const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    size_t len = strcspn(buf, "\r\n \t");
    if (len == 0 || len >= cap) {
        return false;
    }
    memcpy(out, buf, len);
    out[len] = '\0';
    return true;
}

static bool read_action_file(char *out, size_t cap)
{
    FILE *f = fopen(UI_ACTION_PATH, "rb");
    if (f == NULL) {
        return false;
    }
    char buf[96];
    const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    size_t len = strcspn(buf, "\r\n");
    if (len == 0 || len >= cap) {
        return false;
    }
    memcpy(out, buf, len);
    out[len] = '\0';
    return true;
}

static void action_watch_snapshot(void)
{
    struct stat st;
    if (stat(UI_ACTION_PATH, &st) == 0) {
        s_action_mtime = (uint32_t)st.st_mtime;
        s_action_size = (long)st.st_size;
    } else {
        s_action_mtime = 0;
        s_action_size = 0;
    }
}

void nc_ui_theme_soak_start(int times)
{
    if (times <= 0) {
        return;
    }
    s_theme_soak_left = times;
    ESP_LOGI(TAG, "theme soak 開始：%d 次（非阻塞）", times);
}

void nc_ui_font_soak_start(int times)
{
    if (times <= 0) {
        return;
    }
    s_font_soak_left = times;
    s_font_soak_fails = 0;
    ESP_LOGI(TAG, "font soak 開始：%d 次（非阻塞）", times);
}

void nc_ui_input_soak_start(int cycles)
{
    if (cycles <= 0) {
        return;
    }
    s_input_soak_left = cycles;
    s_input_soak_step = 0;
    s_input_soak_cycle = 0;
    ESP_LOGI(TAG, "輸入 soak 開始：%d 輪（home→rotate→confirm→back；非阻塞）", cycles);
}

static void input_soak_step(void)
{
    if (s_input_soak_left <= 0) {
        return;
    }
    switch (s_input_soak_step) {
    case 0:
        (void)nc_ui_home();
        break;
    case 1:
        nc_ui_adjust(1 + (s_input_soak_cycle % 9));   // home list 焦點
        break;
    case 2:
        nc_ui_confirm();                              // 入頁
        break;
    default:
        (void)nc_ui_exit();                           // 回 home
        if (strcmp(nc_ui_page_current(), "home") != 0) {
            s_selftest_input_fails++;
        }
        break;
    }
    s_input_soak_step++;
    if (s_input_soak_step >= 4) {
        s_input_soak_step = 0;
        s_input_soak_cycle++;
        s_input_soak_left--;
        s_selftest_inputs++;
        if (s_input_soak_left == 0) {
            ESP_LOGI(TAG, "輸入 soak 完成：%u 輪、失敗 %u", (unsigned)s_selftest_inputs,
                     (unsigned)s_selftest_input_fails);
        }
    }
}

void nc_ui_slider_soak_start(int cycles)
{
    if (cycles <= 0) {
        return;
    }
    s_slider_soak_left = cycles;
    s_slider_soak_step = 0;
    s_slider_soak_orig = (int)nc_display_brightness_get();
    s_soak_active = true;
    snprintf(s_slider_restore, sizeof(s_slider_restore), "%s",
             s_page_id[0] ? s_page_id : nc_ui_start_page());
    if (!load_page_any("pixel_controller")) {
        s_selftest_slider_fails++;
        ESP_LOGE(TAG, "slider soak：載入 pixel_controller 失敗");
        s_slider_soak_left = 0;
        s_soak_active = false;
        return;
    }
    ESP_LOGI(TAG, "slider soak 開始：%d 次（brightness=%d%%，volatile）", cycles,
             s_slider_soak_orig);
}

static void slider_soak_step(void)
{
    if (s_slider_soak_left <= 0) {
        return;
    }
    switch (s_slider_soak_step) {
    case 0:
        nc_ui_confirm();
        if (!nc_ui_editing()) {
            s_selftest_slider_fails++;
            ESP_LOGW(TAG, "slider soak：confirm 之後冇入 edit");
        }
        break;
    case 1:
        nc_ui_adjust(5);
        break;
    case 2:
        nc_ui_adjust(-5);
        break;
    case 3:
        nc_ui_confirm();
        if (nc_ui_editing()) {
            s_selftest_slider_fails++;
            ESP_LOGW(TAG, "slider soak：confirm 之後仍在 edit");
        }
        break;
    default:
        s_slider_soak_step = 0;
        s_slider_soak_left--;
        s_selftest_sliders++;
        if (s_slider_soak_left == 0) {
            (void)nc_display_brightness_apply((uint8_t)s_slider_soak_orig, false);
            s_soak_active = false;
            (void)load_page_any(s_slider_restore);
            ESP_LOGI(TAG, "slider soak 完成：%u 次、失敗 %u（brightness 還原 %d%%）",
                     (unsigned)s_selftest_sliders, (unsigned)s_selftest_slider_fails,
                     s_slider_soak_orig);
        }
        return;
    }
    s_slider_soak_step++;
}

bool nc_ui_soak_active(void)
{
    return s_soak_active;
}

static void soak_step(void)
{
    if (s_theme_soak_left > 0) {
        s_theme_soak_left--;
        s_selftest_themes++;
        s_theme_dark = !s_theme_dark;
        if (!reload_theme_and_page(s_theme_dark ? "soak → dark" : "soak → light")) {
            ESP_LOGW(TAG, "theme soak 一次失敗");
        }
        if (s_theme_soak_left == 0) {
            ESP_LOGI(TAG, "theme soak 完成：累計 %u 次", (unsigned)s_selftest_themes);
        }
        return;
    }
    if (s_font_soak_left > 0) {
        s_font_soak_left--;
        s_selftest_fonts++;
        if (!reload_fonts_and_page("soak font reload")) {
            s_font_soak_fails++;
        }
        if (s_font_soak_left == 0) {
            ESP_LOGI(TAG, "font soak 完成：累計 %u 次、失敗 %u",
                     (unsigned)s_selftest_fonts, (unsigned)s_font_soak_fails);
        }
    }
}

bool nc_ui_theme_toggle(void)
{
    s_theme_dark = !s_theme_dark;
    if (s_theme_nvs != NULL) {
        s_theme_dark_saved = s_theme_dark ? 1u : 0u;
        (void)nc_state_set(s_theme_nvs, &s_theme_dark_saved, NC_ST_BY_USER);
        const esp_err_t e = nc_state_commit();
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "主題偏好寫 NVS 失敗：%s", esp_err_to_name(e));
        }
    }
    return reload_theme_and_page(s_theme_dark ? "theme.toggle → dark" : "theme.toggle → light");
}

bool nc_ui_theme_set(const char *mode)
{
    if (mode == NULL) {
        return false;
    }
    if (strcmp(mode, "dark") == 0) {
        s_theme_dark = true;
    } else if (strcmp(mode, "light") == 0) {
        s_theme_dark = false;
    } else {
        ESP_LOGE(TAG, "theme.set：未知 mode %s（light／dark）", mode);
        return false;
    }
    if (s_theme_nvs != NULL) {
        s_theme_dark_saved = s_theme_dark ? 1u : 0u;
        (void)nc_state_set(s_theme_nvs, &s_theme_dark_saved, NC_ST_BY_USER);
        (void)nc_state_commit();
    }
    return reload_theme_and_page("theme.set");
}

const nc_ui_osd_cfg_t *nc_ui_osd_cfg(void)
{
    return &s_osd_cfg;
}

uint32_t nc_ui_osd_gen(void)
{
    return s_osd_gen;
}

const lv_font_t *nc_ui_font_zh(void)
{
    return s_font_zh;
}

const char *nc_ui_theme_mode(void)
{
    return s_theme_dark ? "dark" : "light";
}

static void start_watch_snapshot(void)
{
    struct stat st;
    if (stat(UI_START_PATH, &st) == 0) {
        s_start_mtime = (uint32_t)st.st_mtime;
        s_start_size = (long)st.st_size;
    } else {
        s_start_mtime = 0;
        s_start_size = 0;
    }
}

static bool load_page_from_fat(const char *id)
{
    char path[UI_PAGE_PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s.json", UI_PAGES_DIR, id);
    struct stat st;
    if (stat(path, &st) != 0) {
        return false;   // 冇 FAT 覆蓋
    }
    size_t len = 0;
    char *buf = read_file(path, UI_BUF_MAX, &len);
    if (buf == NULL) {
        ESP_LOGE(TAG, "%s 讀唔到（>%u B？）", path, (unsigned)UI_BUF_MAX);
        s_errors++;
        return false;
    }
    // build_page() 會先 page_reset()（清目前的 screen）。為咗遇到壞檔都可以
    // 保留上一頁，先抄低上一頁的 JSON；新頁被拒就由呢份 RAM 副本重建返。
    // 正常成功路徑唔會用副本，所以零額外 flash 讀取。
    char *prev_json = (s_page != NULL) ? cJSON_PrintUnformatted(s_page) : NULL;
    const uint32_t prev_loads = s_loads;
    const bool prev_from_fat = s_from_fat;
    const int prev_focus = s_nav_focus;
    const bool ok = build_page(buf, len, "fat", true);
    free(buf);
    // s_loads 只會喺 build_page 行到 commit（已 page_reset／換咗 s_page）才 ++；
    // 用佢判有冇破壞性 commit，唔好對 freed 指針做比較。
    if (!ok && s_loads != prev_loads) {
        ESP_LOGW(TAG, "FAT page %s 無效 → rollback 上一頁", path);
        if (prev_json != NULL) {
            s_pending_focus = prev_focus;
            if (!build_page(prev_json, strlen(prev_json), "rollback", prev_from_fat)) {
                ESP_LOGE(TAG, "rollback page %s 都失敗", id);
            }
        }
    }
    if (prev_json != NULL) {
        cJSON_free(prev_json);
    }
    if (ok) {
        snprintf(s_fat_path, sizeof(s_fat_path), "%s", path);
        s_fat_mtime = (uint32_t)st.st_mtime;
        s_fat_size = (long)st.st_size;
        s_reloads++;
    } else if (strcmp(id, s_page_id) == 0) {
        // 同一個壞版本只試一次；等檔案再變（mtime／size）才重試，唔好每秒刷 log／重繪。
        snprintf(s_fat_path, sizeof(s_fat_path), "%s", path);
        s_fat_mtime = (uint32_t)st.st_mtime;
        s_fat_size = (long)st.st_size;
    }
    return ok;
}

static bool load_page_embedded(const char *id)
{
    const nc_ui_page_src_t *src = find_page_src(id);
    if (src == NULL) {
        ESP_LOGE(TAG, "內嵌 pack 冇 page %s（firmware/components/ui/lvgl/project.json pages[]）", id);
        s_errors++;
        return false;
    }
    if (!build_page(src->json, src->len, "embed", false)) {
        return false;
    }
    // 就算而家由內嵌供應，仍然監察同名 FAT 路徑：外部檔一出現就係覆蓋，
    // 唔需要切頁／手動 ui.reload 才會生效。mtime=0 = 呢刻未有 FAT 覆蓋。
    snprintf(s_fat_path, sizeof(s_fat_path), "%s/%s.json", UI_PAGES_DIR, id);
    struct stat st;
    if (stat(s_fat_path, &st) == 0) {
        s_fat_mtime = (uint32_t)st.st_mtime;
        s_fat_size = (long)st.st_size;
    } else {
        s_fat_mtime = 0;
        s_fat_size = 0;
    }
    return true;
}

// 載入指定 page：FAT pages/<id>.json → 舊 /data/ui/page.json（只當 settings 覆蓋）→ 內嵌 pack。
static bool load_page_any(const char *id)
{
    if (id == NULL || id[0] == '\0') {
        return false;
    }
    if (load_page_from_fat(id)) {
        return true;
    }
    if (strcmp(id, "settings") == 0) {
        struct stat st;
        if (stat(UI_PAGE_PATH, &st) == 0) {
            size_t len = 0;
            char *buf = read_file(UI_PAGE_PATH, UI_BUF_MAX, &len);
            if (buf != NULL) {
                const bool ok = build_page(buf, len, "fat", true);
                free(buf);
                if (ok) {
                    snprintf(s_fat_path, sizeof(s_fat_path), "%s", UI_PAGE_PATH);
                    s_fat_mtime = (uint32_t)st.st_mtime;
                    s_fat_size = (long)st.st_size;
                    s_reloads++;
                    return true;
                }
                ESP_LOGW(TAG, "舊 %s 載入失敗 → 用內嵌", UI_PAGE_PATH);
            }
        }
    }
    return load_page_embedded(id);
}

// 內嵌 UI 係開機 fallback，同時要係「可外部編輯」的起點：新 /data／factory reset
// 之後，將目前 build 內嵌 page pack、theme、icons、OSD、fonts 寫落 FAT。
// 只補缺失（或之前失敗留低的 0-byte 檔），絕不覆蓋使用者已改過嘅 external 檔。
static bool seed_fat_file_if_missing(const char *path, const void *data, size_t len)
{
    struct stat st;
    if (stat(path, &st) == 0 && st.st_size > 0) {
        return true;
    }
    FILE *f = fopen(path, "wb");
    if (f == NULL) {
        ESP_LOGW(TAG, "FAT seed 開唔到 %s", path);
        return false;
    }
    const size_t n = fwrite(data, 1, len, f);
    const bool closed = (fclose(f) == 0);
    if (n != len || !closed) {
        ESP_LOGW(TAG, "FAT seed 寫唔完 %s（%u/%u B）", path,
                 (unsigned)n, (unsigned)len);
        return false;
    }
    ESP_LOGD(TAG, "FAT seed %s（%u B）", path, (unsigned)len);
    return true;
}

static void seed_fat_ui_files(void)
{
    size_t n = 0;
    const nc_ui_page_src_t *pages = nc_ui_pages_all(&n);
    unsigned seeded = 0;
    for (size_t i = 0; i < n; i++) {
        char path[UI_PAGE_PATH_MAX];
        snprintf(path, sizeof(path), "%s/%s.json", UI_PAGES_DIR, pages[i].id);
        struct stat st;
        const bool missing = !(stat(path, &st) == 0 && st.st_size > 0);
        if (seed_fat_file_if_missing(path, pages[i].json, pages[i].len) && missing) {
            seeded++;
        }
    }
    seed_fat_file_if_missing(UI_THEME_PATH, _binary_ui_theme_json_start,
                             emb_len(_binary_ui_theme_json_start, _binary_ui_theme_json_end));
    seed_fat_file_if_missing(UI_ICONS_PATH, _binary_ui_icons_json_start,
                             emb_len(_binary_ui_icons_json_start, _binary_ui_icons_json_end));
    seed_fat_file_if_missing(UI_OSD_PATH, _binary_ui_osd_json_start,
                             emb_len(_binary_ui_osd_json_start, _binary_ui_osd_json_end));
    seed_fat_file_if_missing(UI_FONT_ZH_PATH, _binary_ui_font_zh_bin_start,
                             emb_len(_binary_ui_font_zh_bin_start, _binary_ui_font_zh_bin_end));
    seed_fat_file_if_missing(UI_FONT_ICON_PATH, _binary_ui_font_icon_bin_start,
                             emb_len(_binary_ui_font_icon_bin_start, _binary_ui_font_icon_bin_end));
    seed_fat_file_if_missing(UI_FONT_ZH_S_PATH, _binary_ui_font_zh_s_bin_start,
                             emb_len(_binary_ui_font_zh_s_bin_start, _binary_ui_font_zh_s_bin_end));
    if (seeded > 0) {
        ESP_LOGI(TAG, "FAT UI seed：補回 %u/%u 個內嵌 page（其餘已存在嘅 external 檔不動）",
                 seeded, (unsigned)n);
    }
}

// ───────────────────────── 對外 ─────────────────────────

bool nc_ui_init(void)
{
    if (s_inited) {
        return true;
    }
    // 一定要早過 registry_init／load_fonts：第一次 boot 的 startup page 同
    // theme/fonts 就直接由 FAT 讀，唔係先 embed 後等熱載。
    seed_fat_ui_files();
    nc_ui_data_init();
    nc_ui_registry_init();
    if (!load_fonts()) {
        return false;
    }
    // 主題偏好：NVS display/theme（0=light、1=dark）；FAT /ui/theme.json 有檔就優先。
    s_theme_dark_saved = 0;
    s_theme_nvs = nc_state_add(&(nc_state_desc_t){
        .name = "disp.theme",
        .persist = NC_ST_PERSIST_NVS,
        .writer = NC_ST_BY_USER,
        .value = &s_theme_dark_saved,
        .size = sizeof(s_theme_dark_saved),
        .nvs_ns = "display",
        .nvs_key = "theme",
    });
    if (s_theme_nvs != NULL) {
        (void)nc_state_load_one(s_theme_nvs);
    }
    s_theme_dark = (s_theme_dark_saved != 0);
    if (!load_theme()) {
        return false;
    }
    if (!load_icons()) {
        return false;
    }
    if (!load_osd_config()) {
        return false;
    }
    ESP_LOGD(TAG, "主題偏好：%s%s", s_theme_dark ? "dark" : "light",
             s_watch_theme.present ? "（FAT 覆蓋）" : "");
    s_inited = true;
    ESP_LOGI(TAG, "UI runtime 就緒（LVGL JSON spec v1；%d 個 binding key、%d 個 action）",
             NC_UI_MAX_BIND_KEYS, nc_ui_action_count());
    return true;
}

int nc_ui_load_page(const char *id)
{
    if (!s_inited && !nc_ui_init()) {
        return 0;
    }
    if (!load_page_any(id)) {
        return 0;
    }
    return s_nwidgets;
}

int nc_ui_load(void)
{
    if (!s_inited && !nc_ui_init()) {
        return 0;
    }
    char id[UI_ID_MAX];
    if (!read_start_file(id, sizeof(id))) {
        snprintf(id, sizeof(id), "%s", nc_ui_registry_start_page());
        if (nc_ui_registry_find(id) == NULL) {
            ESP_LOGW(TAG, "start page %s 唔在 registry → fallback home", id);
            snprintf(id, sizeof(id), "home");
        }
    }
    start_watch_snapshot();
    action_watch_snapshot();
    ESP_LOGI(TAG, "UI start page：%s（FAT %s %s）", id, UI_START_PATH,
             s_start_size > 0 ? "有" : "冇");
    const int n = nc_ui_load_page(id);
    if (n == 0) {
        ESP_LOGE(TAG, "載入 start page %s 失敗", id);
    }
    return n;
}

bool nc_ui_page_enter(const char *id)
{
    if (id == NULL || id[0] == '\0') {
        ESP_LOGE(TAG, "page.enter：冇 page id");
        return false;
    }
    if (strcmp(id, s_page_id) == 0) {
        return true;
    }
    char prev[UI_PAGE_ID_MAX];
    snprintf(prev, sizeof(prev), "%s", s_page_id);
    const int prev_focus = s_nav_focus;
    const int n = nc_ui_load_page(id);
    if (n <= 0) {
        ESP_LOGE(TAG, "page.enter %s 失敗（保留目前頁）", id);
        return false;
    }
    if (prev[0] != '\0' && s_history_n < (int)(sizeof(s_history) / sizeof(s_history[0]))) {
        snprintf(s_history[s_history_n], sizeof(s_history[0]), "%s", prev);
        s_history_focus[s_history_n] = prev_focus;
        s_history_n++;
    }
    ESP_LOGI(TAG, "page：%s → %s（history %d）", prev, id, s_history_n);
    return true;
}

void nc_ui_selftest_start(int cycles)
{
    size_t n = 0;
    (void)nc_ui_pages_meta(&n);
    if (cycles <= 0 || n == 0) {
        return;
    }
    s_selftest_cycles = cycles;
    s_selftest_idx = 0;
    s_selftest_left = cycles * (int)n;
    snprintf(s_selftest_restore, sizeof(s_selftest_restore), "%s",
             s_page_id[0] ? s_page_id : nc_ui_start_page());
    ESP_LOGI(TAG, "自測開始：%d 輪 × %u 頁（非阻塞；每 tick 1 頁）", cycles, (unsigned)n);
}

// 每 tick 做一頁；全部完成先還原原本頁。
static void selftest_step(void)
{
    if (s_selftest_left <= 0) {
        return;
    }
    size_t n = 0;
    const nc_ui_page_meta_t *meta = nc_ui_pages_meta(&n);
    if (n == 0) {
        s_selftest_left = 0;
        return;
    }
    const char *id = meta[s_selftest_idx].id;
    if (id != NULL && !load_page_any(id)) {
        s_selftest_fails++;
    }
    s_selftest_pages++;
    s_selftest_left--;
    s_selftest_idx++;
    if ((size_t)s_selftest_idx >= n) {
        s_selftest_idx = 0;
        s_selftest_cycles--;
    }
    if (s_selftest_left <= 0) {
        (void)load_page_any(s_selftest_restore);
        ESP_LOGI(TAG, "自測完成：累計 %u 頁、失敗 %u（已還原 %s）",
                 (unsigned)s_selftest_pages, (unsigned)s_selftest_fails,
                 s_selftest_restore);
    }
}

bool nc_ui_home(void)
{
    s_history_n = 0;
    const int n = nc_ui_load_page(nc_ui_start_page());
    if (n <= 0) {
        ESP_LOGE(TAG, "home：載入 start page %s 失敗", nc_ui_start_page());
        return false;
    }
    ESP_LOGI(TAG, "home → %s", nc_ui_start_page());
    return true;
}

bool nc_ui_page_back(void)
{
    if (s_cp_active) {
        if (cp_back()) return true;          // 先退出 edit
        if (s_history_n <= 0) {
            // 開機直入 pixel_controller 主頁（冇 history）：back 要返 home（主頁），
            // 唔可以卡死在控制頁。
            const int n = nc_ui_load_page("home");
            if (n > 0) {
            ESP_LOGI(TAG, "CP back（無 history）→ home");
                return true;
            }
            return false;
        }
        // 唔係 edit、有 history：fall through 去正常 page.back
    }
    if (s_history_n <= 0) {
        return false;
    }
    char id[UI_PAGE_ID_MAX];
    const int back_n = s_history_n - 1;
    const int restore_focus = s_history_focus[back_n];
    snprintf(id, sizeof(id), "%s", s_history[back_n]);
    s_history_n = back_n;
    s_pending_focus = (restore_focus >= 0) ? restore_focus : -1;
    const int n = nc_ui_load_page(id);
    if (n <= 0) {
        s_pending_focus = -1;
        ESP_LOGE(TAG, "page.back %s 失敗", id);
        return false;
    }
    ESP_LOGI(TAG, "page.back → %s（history %d, focus %d）", id, s_history_n, s_nav_focus);
    return true;
}

const char *nc_ui_page_current(void)
{
    return s_page_id;
}

int nc_ui_page_count(void)
{
    return nc_ui_registry_count();
}

void nc_ui_request_reload(void)
{
    s_reload_req = true;
}

// ── mode schedule subscriber（lvgl_task 嘅 local mirror）────────────────
// 用家 2026-12-17 修正：LVGL fps 同效果步數／計時無關；timer step 只跟
// manager 發佈的 observed step（每 tick reconcile），唔用 elapsed／fps 造 step。
// LVGL 只 cache current/next + token 做顯示／對比；唔收 completion 通知。
static nc_mode_mirror_t s_ui_mode_mirror;

static uint16_t ui_mode_current_mode(void)
{
    if (s_ui_mode_mirror.initialized && s_ui_mode_mirror.mode != 0u) {
        return s_ui_mode_mirror.mode;
    }
    return (nc_px_paint_current_mode != NULL) ? nc_px_paint_current_mode() : 0u;
}

static void ui_mode_mirror_tick(void)
{
    if (!s_ui_mode_mirror.initialized) {
        nc_mode_mirror_init(&s_ui_mode_mirror);
        s_ui_mode_mirror.follow_observed = 1u;
    }
    nc_mode_state_t st;
    if (nc_mode_state_get(&st)) {
        const uint32_t ev = nc_mode_mirror_sync(&s_ui_mode_mirror, &st);
        if ((ev & (NC_MODE_MIRROR_EV_INIT | NC_MODE_MIRROR_EV_RESYNC |
                   NC_MODE_MIRROR_EV_ADVANCE | NC_MODE_MIRROR_EV_STOP |
                   NC_MODE_MIRROR_EV_END)) != 0u) {
            ESP_LOGD(TAG, "mode mirror ev=0x%02x → token=%u mode=0x%04x step=%u/%u",
                     (unsigned)ev, (unsigned)s_ui_mode_mirror.token,
                     (unsigned)s_ui_mode_mirror.mode,
                     (unsigned)s_ui_mode_mirror.step,
                     (unsigned)s_ui_mode_mirror.steps_total);
        }
        // 用家 2026-12-17：fps 同報數無關，唔准用 elapsed／wall clock 自己
        // 造 step。LVGL 的 local mirror 每 tick 對比 manager 已發佈的 logical
        // step，跟住同一個 step；token 亦只會跟 manager 發佈的換。
        (void)nc_mode_mirror_reconcile_step(&s_ui_mode_mirror, &st);
    }
}

// 計時卡：由 mode schedule mirror 的 current step／total 推實際時間。
// 2026-12-17 用家定案：fps 同報數無關。LVGL 保留 local mirror，但唔用
// elapsed／wall clock 造 step；每 tick compare manager 發佈的 logical step
// （nc_mode_mirror_reconcile_step）。token／mode 亦只跟 manager。
// 冇 pixel 管線／冇 mode 時仍退回目錄預覽。
static void cp_update_timer(void)
{
    if (!s_cp_active) {
        return;
    }
    // mode schedule 有 current mode 時，計時卡用 LVGL 自己的 mirror／count；
    // 冇 pixel 管線（display-only）就沿用 weak wrapper／目錄預覽。
    const bool has_mirror = s_ui_mode_mirror.initialized &&
                            s_ui_mode_mirror.mode != 0u;
    const bool has_paint = (nc_px_paint_steps_played != NULL);
        uint32_t played = 0;
    uint32_t total = 0;
    uint32_t fms = 20u;
    uint16_t cur = 0;
    uint8_t ps = 0;
    if (has_mirror) {
        played = s_ui_mode_mirror.step;
        total = s_ui_mode_mirror.steps_total;
        fms = s_ui_mode_mirror.frame_ms ? s_ui_mode_mirror.frame_ms : 20u;
        cur = s_ui_mode_mirror.mode;
        ps = s_ui_mode_mirror.play_state;
    } else if (has_paint) {
        played = nc_px_paint_steps_played();
        total = (nc_px_paint_steps_total != NULL) ? nc_px_paint_steps_total() : 0u;
        fms = (nc_px_paint_interval_ms != NULL) ? nc_px_paint_interval_ms() : 20u;
        cur = (nc_px_paint_current_mode != NULL) ? nc_px_paint_current_mode() : 0u;
        ps = (nc_px_paint_play_state != NULL) ? nc_px_paint_play_state() : 0u;
    }
    bool preview = false;
    // 冇 pixel 管線（production／display-only）一定走目錄預覽。
    // 有管線但**冇任何播放中嘅 mode**（cur==0 或 total==0，例如面板只餵過目錄、
    // 未有真 /pixel/modes 資產）都退回目錄預覽 —— 否則計時卡永遠 00:00 待機，
    // 用家餵咗 mode 都見唔到倒數。真實播放中（cur/total 有值）就照跟步數。
    if ((!has_mirror && !has_paint) || cur == 0 || total == 0) {
        const uint32_t n = nc_mode_catalog_count();
        if (n > 0) {
            // 用「已確認」嘅 active mode，唔用游標：轉旋鈕調節期間倒數要停住，
            // 一直轉一路跳（用家 2026-12-13：「調節後確定才會跳進去」）。
            // 確認嗰下 cp_confirm() 會更新 s_cp_active_idx 並重設 preview id → 重新倒。
            uint32_t idx = (s_cp_active_idx >= 0) ? (uint32_t)s_cp_active_idx : 0u;
            if (idx >= n) {
                idx = n - 1;
            }
            const nc_mode_ent_t *e = nc_mode_catalog_at(idx);
            if (e != NULL && e->id != 0) {
                cur = e->id;
                total = e->steps;
                preview = true;
            }
        }
    }
    int32_t state;          // 0 = 待機、1 = 倒數中、2 = 計時中（未知長度／無限）
    uint32_t secs;
    uint32_t pos;
    if (cur == 0 || total == 0) {
        // 冇所選模式（或長度未知）＝ 待機 00:00（用家 2026-12-12：預設應該係零）。
        state = 0;
        secs = 0;
        pos = 0;
    } else if (preview) {
        // UI 預覽倒數：wall clock 按所選 mode 總長 loop（同播放 loop 一致），
        // 只改顯示，唔會令 content state 變 PLAYING。
        const uint32_t total_ms = (uint32_t)((uint64_t)total * fms);
        const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000u);
        if (s_cp_preview_id != cur || s_cp_preview_start_ms == 0u) {
            s_cp_preview_id = cur;
            s_cp_preview_start_ms = now_ms;
            s_cp_preview_stopped = false;   // 轉模式 → 重新倒數
        }
        uint32_t elapsed = now_ms - s_cp_preview_start_ms;
        if (s_cp_preview_stopped) {
            elapsed = total_ms;          // on_end=stop：凍結 00:00／bar 0（唔好 underflow）
        } else if (elapsed >= total_ms) {
            const uint32_t ncat = nc_mode_catalog_count();
            const int8_t cp_oe = nc_ui_registry_mode_on_end();   // ui.json on_end
            if (cp_oe == 2) {
                // stop：凍結喺 00:00（同 pixel 板「停＝保持最後一格」一致）
                s_cp_preview_stopped = true;
                elapsed = total_ms;
            } else if (cp_oe == 1 && ncat > 1) {
                // next：跳去目錄下一個 mode（wrap），由新模式長度重新倒數
                uint32_t ci = (s_cp_cursor >= 0) ? (uint32_t)s_cp_cursor : 0u;
                if (ci >= ncat) {
                    ci = ncat - 1;
                }
                s_cp_cursor = (int)((ci + 1u) % ncat);
                cp_draw_wheel();
                s_cp_preview_start_ms = now_ms;
                elapsed = 0;
            } else {
                // loop（預設）：同一隻重頭倒數
                s_cp_preview_start_ms = now_ms;
                elapsed = 0;
            }
        }
        state = 1;
        total = total_ms;          // 以下 bar／秒數用 ms 做單位
        pos = elapsed;
        secs = (total_ms - elapsed) / 1000u;
    } else if (total > 0) {
        state = 1;
        // 圈尾（played >= total）：pos 當 total → 剩 0、bar 0（唔好 wrap 返滿圈）。
        pos = (played >= total) ? total : (played % total);
        // **倒數用 floor**（2026-12-08 用家：要減、要見到 00:00）：5.12 s 圈由
        // 00:05 落到 00:00（最後 1 秒顯示 0），唔會 ceil 到永遠見唔到 0。
        secs = (uint32_t)(((uint64_t)(total - pos) * fms) / 1000u);
    } else {
        state = 2;
        pos = 0;
        secs = (uint32_t)(((uint64_t)played * fms) / 1000u);
    }
    // 進度條寬度：剩餘比例（滿 → 0）。**要先計**，因為圈尾「00:00」時 secs 可能
    // 同上一 tick 一樣（0），但 bar 仲要繼續縮到 0（用家：0 要隱形，唔好跳 100%）。
    // 滿寬／左邊界由設計稿的 track 決定；冇 track（舊版面）就退回 276／10。
    uint32_t full = 276u;
    int32_t  bar_x = 10;
    if (s_cp_timer_track != NULL) {
        const int32_t tw = lv_obj_get_width(s_cp_timer_track);
        if (tw > 0) {
            full = (uint32_t)tw;
        }
        bar_x = lv_obj_get_x(s_cp_timer_track);
    }
    // 一次性記錄滿寬來源（設計稿改壞／id 打錯時，log 一眼睇得出用咗預設值）。
    if (!s_cp_timer_full_logged) {
        s_cp_timer_full_logged = true;
        if (s_cp_timer_track != NULL && lv_obj_get_width(s_cp_timer_track) > 0) {
            ESP_LOGD(TAG, "計時卡：進度條滿寬 %u @x=%d（由設計稿 timer_track）",
                     (unsigned)full, (int)bar_x);
        } else {
            ESP_LOGW(TAG, "計時卡：timer_track 唔存在或者未 layout，進度條用預設 276 @x=10");
        }
    }
    uint32_t bar_w = 0;
    if (state == 1) {
        const uint32_t t = (total != 0) ? total : 1u;
        const uint32_t left = (pos < t) ? (t - pos) : 0u;
        bar_w = (uint32_t)(((uint64_t)left * full) / t);
        if (bar_w > full) bar_w = full;
    } else if (state == 2) {
        bar_w = full;                        // 未知長度：冇比例可減，保持滿
    }
    // 文字（秒數／狀態／mode 名）同進度條**分開判斷**：條每次 tick 都可能變 1 px，
    // 但 label 只會每秒變一次——唔好因為條變就每次都重畫文字（會令細字閃／多 dirty 區）。
    const bool text_changed = (secs != s_cp_timer_seen) || (state != s_cp_timer_state) ||
                              (ps != s_cp_timer_ps) || (cur != s_cp_timer_cur) ||
                              (preview && s_cp_preview_stopped != (s_cp_timer_state == 3));
    const bool bar_changed = (bar_w != s_cp_timer_bar_w);
    if (!text_changed && !bar_changed) {
        return;
    }
    char buf[12];
    snprintf(buf, sizeof buf, "%02u:%02u",
             (unsigned)(secs / 60u), (unsigned)(secs % 60u));
    // chip 只顯示狀態（唔重複模式卡的名稱；用家 2026-12-11 指正）。
    const char *chip = (preview && s_cp_preview_stopped)
                           ? "停止"
                           : (state == 0)
                                 ? "待機"
                                 : (ps == 2)
                                       ? "停止"
                                       : (ps == 1)
                                             ? "暫停"
                                             : (state == 2) ? "計時中" : "倒數中";
    if (text_changed) {
        s_cp_timer_seen = secs;
        s_cp_timer_state = (preview && s_cp_preview_stopped) ? 3 : state;
        s_cp_timer_ps = ps;
        s_cp_timer_cur = cur;
        if (s_cp_timer_val != NULL) {
            lv_label_set_text(s_cp_timer_val, buf);
        }
        if (s_cp_timer_chip != NULL) {
            lv_label_set_text(s_cp_timer_chip, chip);
        }
    }
    if (bar_changed && s_cp_timer_bar != NULL) {
        // 原來的「由右邊減到左邊」：只改寬度（LVGL 左對齊，左端固定 bar_x），
        // 右邊縮入，到 0 就完全見唔到。
        lv_obj_set_x(s_cp_timer_bar, bar_x);
        lv_obj_set_width(s_cp_timer_bar, (int32_t)bar_w);
        s_cp_timer_bar_w = bar_w;
    }
    // 記錄：每秒（secs 變）一條；另外「圈尾 bar 0」「新圈 bar 滿」兩次邊界一定記。
    // 之前每個 250 ms tick 都 log（bar 一直變），會淹沒其他 log；邊界條件保留，
    // 所以仍然睇得到「縮到 0 → 由滿開始」。
    const bool bar_zero_edge = (bar_w == 0) != (s_cp_timer_log_bar == 0);
    const bool bar_full_edge = (bar_w == full) != (s_cp_timer_log_bar == full);
    const bool preview_log_tick = !preview || (secs % 5u) == 0u || secs <= 2u ||
                                  (state != s_cp_timer_state);
    if ((secs != s_cp_timer_log_s && preview_log_tick) || bar_zero_edge || bar_full_edge) {
        s_cp_timer_log_s = secs;
        s_cp_timer_log_bar = bar_w;
        if (preview) {
            ESP_LOGD(TAG, "計時（預覽）：%s（mode 0x%04X、%u ms 一圈、state %u、bar %u/%u）",
                     buf, (unsigned)cur, (unsigned)total, (unsigned)state,
                     (unsigned)s_cp_timer_bar_w, (unsigned)full);
        } else {
            ESP_LOGD(TAG, "計時：%s（步 %u/%u × %u ms = 總 %u ms、mode %u %s、state %u、bar %u/%u）",
                     buf, (unsigned)played, (unsigned)total,
                     (unsigned)fms, (unsigned)((uint64_t)total * fms),
                     (unsigned)cur, chip, (unsigned)ps, (unsigned)s_cp_timer_bar_w,
                     (unsigned)full);
        }
    }
}

static void ui_reload_list_add(char *out, size_t cap, const char *name)
{
    const size_t used = strlen(out);
    if (used == 0) {
        snprintf(out, cap, "%s", name);
    } else if (used + 1 < cap) {
        snprintf(out + used, cap - used, "＋%s", name);
    }
}

// FAT 圖層熱載入：每個檔自己一個 stamp，只有真係變（或出現／消失）嘅 layer
// 才 parse；theme/icons/fonts 有成功變更才 rebuild 一次 page，osd 獨立。
// INFO 只出「已 commit 嘅圖層摘要」一行；parse 細節留 DEBUG（max level=INFO
// 時 compile 走，唔會洗版）。
static void ui_watch_layers(void)
{
    const bool theme_changed = ui_watch_poll(&s_watch_theme, UI_THEME_PATH);
    const bool icons_changed = ui_watch_poll(&s_watch_icons, UI_ICONS_PATH);
    const bool osd_changed = ui_watch_poll(&s_watch_osd, UI_OSD_PATH);
    const bool zh_changed = ui_watch_poll(&s_watch_font_zh, UI_FONT_ZH_PATH);
    const bool icon_changed = ui_watch_poll(&s_watch_font_icon, UI_FONT_ICON_PATH);
    const bool zh_s_changed = ui_watch_poll(&s_watch_font_zh_s, UI_FONT_ZH_S_PATH);

    bool need_page = false;
    bool osd_recolor = false;
    char applied[80] = "";

    if (theme_changed) {
        if (load_theme()) {
            ui_reload_list_add(applied, sizeof(applied), "theme.json");
            need_page = true;
            osd_recolor = true;
        } else {
            ESP_LOGW(TAG, "theme.json 新版無效 → 保留舊主題");
        }
    }
    if (icons_changed) {
        if (load_icons()) {
            ui_reload_list_add(applied, sizeof(applied), "icons.json");
            need_page = true;
        } else {
            ESP_LOGW(TAG, "icons.json 新版無效 → 保留舊 icons");
        }
    }
    if (zh_changed || icon_changed || zh_s_changed) {
        if (reload_fonts("font .bin 有變")) {
            ui_reload_list_add(applied, sizeof(applied), "fonts");
            need_page = true;
        }
    }
    if (osd_changed || osd_recolor) {
        if (load_osd_config()) {
            if (osd_changed) {
                ui_reload_list_add(applied, sizeof(applied), "osd.json");
            }
        } else {
            ESP_LOGW(TAG, "osd.json 新版無效 → 保留舊設定");
        }
    }

    if (need_page) {
        const bool page_ok = rebuild_page_in_place();
        fonts_destroy_retired();
        if (applied[0] != '\0') {
            ESP_LOGI(TAG, "UI 熱載入：%s → page %s %s", applied, s_page_id,
                     page_ok ? "已重建" : "重建失敗");
        }
    } else if (applied[0] != '\0') {
        ESP_LOGI(TAG, "UI 熱載入：%s", applied);
    }
}

void nc_ui_tick(uint32_t now_ms)
{
    if (!s_loaded) {
        return;
    }
    ui_mode_mirror_tick();
    ui_ext_mode_poll(now_ms);
    nc_ui_registry_tick(now_ms);
    page_timers_poll();
    static uint32_t s_reg_gen_seen;
    static bool s_reg_gen_init;
    const uint32_t reg_gen = nc_ui_registry_gen();
    if (!s_reg_gen_init) {
        s_reg_gen_init = true;
        s_reg_gen_seen = reg_gen;
    } else if (reg_gen != s_reg_gen_seen) {
        s_reg_gen_seen = reg_gen;
        // 新頁／刪頁／meta 變：home／category 清單要即時重建；
        // 如果 current page 係 FAT-only 而且被刪，fallback 開機頁。
        if (nc_ui_registry_find(s_page_id) == NULL) {
            ESP_LOGW(TAG, "目前頁 %s 已被移除 → fallback start", s_page_id);
            (void)load_page_any(nc_ui_registry_start_page());
        } else if (strcmp(s_page_id, "home") == 0 ||
                   strcmp(s_page_id, "category") == 0) {
            ESP_LOGI(TAG, "registry gen=%u → 重建 %s", (unsigned)reg_gen, s_page_id);
            // Current 已經係 FAT：只可以經 transaction reload 同一份 FAT。
            // load_page_any() 失敗會 fallback embedded，會蓋走壞檔 rollback 留低嘅
            // 舊 FAT 畫面（真機 2026-12-23 捉到）。
            if (s_from_fat && strcmp(s_fat_path, UI_PAGE_PATH) != 0) {
                if (!load_page_from_fat(s_page_id)) {
                    ESP_LOGW(TAG, "registry 更新：FAT %s 無效 → 保留舊頁", s_page_id);
                }
            } else {
                (void)load_page_any(s_page_id);
            }
        }
    }
    // Remote peer registry 由 ESP-NOW RX 非同步更新（掃描回覆 0x100E）；每 250 ms 重讀。
    if (strcmp(s_page_id, "remote") == 0) {
        static uint32_t s_remote_sync_ms;
        if ((uint32_t)(now_ms - s_remote_sync_ms) >= 250u) {
            s_remote_sync_ms = now_ms;
            flow_remote_sync();
        }
    }
    // ESP-NOW scan 回覆（0x100E）同 channel／enable 狀態非同步變；now_setting
    // 同樣每 250 ms 重讀 transport 真狀態（否則 scan 完清單永遠唔會出現）。
    if (strcmp(s_page_id, "now_setting") == 0) {
        static uint32_t s_now_sync_ms;
        if ((uint32_t)(now_ms - s_now_sync_ms) >= 250u) {
            s_now_sync_ms = now_ms;
            flow_now_sync();
        }
    }
    // 模式卡：目錄被 local 掃描／remote 查詢更新、或者播放中的 mode 變了 → 重畫。
    if (s_cp_active) {
        static uint32_t s_cp_seen_ms;
        static int      s_cp_seen_n = -1;
        static uint16_t s_cp_seen_cur = 0xFFFF;
        static int32_t  s_cp_seen_secs = -1;
        static uint32_t s_cp_seen_gen = 0xFFFFFFFFu;
        const uint16_t pend = (nc_px_paint_pending_mode != NULL)
                                  ? nc_px_paint_pending_mode() : 0xFFFF;
        const int32_t left = (nc_px_paint_pending_ms != NULL)
                                 ? nc_px_paint_pending_ms() : -1;
        // 模式卡跟隨實際播放：以前冇倒數時 1 s 一次，換 mode 嗰下模式卡最多遲 1 s
        // 才轉，計時卡（250 ms）已經開始 → 用家睇落「先計時、後轉畫面」（2026-12-08）。
        // 統一 250 ms：兩張卡同一個 tick 更新，視覺上同步。
        const uint32_t period = 250u;
        if ((uint32_t)(now_ms - s_cp_seen_ms) >= period) {
            s_cp_seen_ms = now_ms;
            const int n = cp_mode_count();
            const uint16_t cur = ui_mode_current_mode();
            const int32_t secs = (left > 0) ? (left + 999) / 1000 : -1;
            const uint32_t gen = nc_mode_catalog_gen();
            if (n != s_cp_seen_n || cur != s_cp_seen_cur || secs != s_cp_seen_secs ||
                gen != s_cp_seen_gen) {
                s_cp_seen_n = n;
                s_cp_seen_cur = cur;
                s_cp_seen_secs = secs;
                if (gen != s_cp_seen_gen) {
                    s_cp_seen_gen = gen;
                    ESP_LOGI(TAG, "模式目錄已更新（gen=%u、%d 筆）→ 重畫模式卡",
                             (unsigned)gen, n);
                }
                if (pend != 0xFFFF && left > 0) {
                    ESP_LOGD(TAG, "UI 倒數 %d s（mode %u）", (int)secs,
                             (unsigned)pend);
                }
                cp_draw_wheel();
                // 換 mode／目錄變 → 同一個 tick 即刻更新計時卡，兩張卡同一個 LVGL
                // 刷新週期出街（唔會「計時先、模式卡後」）。
                s_cp_timer_last_ms = now_ms;
                cp_update_timer();
            }
        }
        // 計時卡：每個 LVGL 刷新週期（~16 ms）由步數更新一次。
        // 舊版 250 ms 一次 → 進度條每跳 ~13 px（用家 2026-12-09：一格一格咁縮）。
        // 條本身只有 276×3 px（~1.7 KB），每 px 一次重畫成本細；
        // 而且 cp_update_timer() 內部只喺 bar_w 真係變（約每步／20 ms）才 set_width。
        if ((uint32_t)(now_ms - s_cp_timer_last_ms) >= 16u) {
            s_cp_timer_last_ms = now_ms;
            cp_update_timer();
        }
    }
    if (s_cp_pending_init && s_cp_active) {
        s_cp_pending_init = false;
        lv_obj_update_layout(lv_screen_active());   // 確保 card coords 已計好
        lv_obj_t *mc = find_widget("mode_card");
        if (mc != NULL && lv_obj_get_width(mc) > 0 && lv_obj_get_height(mc) > 0) {
            cp_place_frame(mc, false, false);
        } else {
            s_cp_pending_init = true;   // 未 layout 好，下一 tick 再試
        }
    }
    if (s_cp_need_snap && s_cp_target_card != NULL) {
        s_cp_need_snap = false;
        cp_place_frame(s_cp_target_card, false, s_cp_edit != 0);
        s_cp_need_final_refr = true;
    }
    if (s_cp_need_final_refr) {
        s_cp_need_final_refr = false;
        lv_obj_invalidate(lv_layer_top());   // 交 display loop 下一個 refresh 送（唔喺 tick 內同步等）
    }
    s_tick++;
    selftest_step();
    soak_step();
    input_soak_step();
    slider_soak_step();
    if (s_reload_req) {
        s_reload_req = false;
        (void)reload_ui_from_disk("ui.reload action");
    } else if (now_ms - s_last_watch_ms >= 1000u) {
        s_last_watch_ms = now_ms;
        // (1) 現時 page 的 FAT 覆蓋有變 → 熱載入同一頁。
        // 監察由「上次成功／失敗的檔案版本」出發，所以三種變化都追到：
        //   embed → 出現 FAT 覆蓋、FAT 檔案有變、FAT 被刪 → 回到 embed。
        // 注意：呢度唔可以 call load_page_any()！佢失敗會 fallback 去內嵌，
        // 而熱更新規矩係壞檔要保留「而家」嘅舊畫面，唔係換板。
        struct stat st;
        if (s_fat_path[0] != '\0') {
            if (stat(s_fat_path, &st) == 0) {
                if ((uint32_t)st.st_mtime != s_fat_mtime || (long)st.st_size != s_fat_size) {
                    ESP_LOGI(TAG, "熱載入：%s 有變%s", s_fat_path,
                             s_from_fat ? "" : "（外部覆蓋出現）");
                    bool ok;
                    if (strcmp(s_fat_path, UI_PAGE_PATH) == 0) {
                        ok = load_page_any(s_page_id);   // 舊 settings dev 路徑
                    } else {
                        ok = load_page_from_fat(s_page_id);
                    }
                    if (!ok) {
                        // load_page_from_fat 已經 rollback 上一頁。記住呢個壞版本
                        // 的 mtime／size，檔案唔再變就唔會每秒重試。
                        s_fat_mtime = (uint32_t)st.st_mtime;
                        s_fat_size = (long)st.st_size;
                        ESP_LOGW(TAG, "FAT page 載入失敗 → 保留目前畫面");
                    }
                }
            } else if (s_from_fat || s_fat_mtime != 0 || s_fat_size != 0) {
                s_fat_mtime = 0;
                s_fat_size = 0;
                if (s_from_fat) {
                    ESP_LOGI(TAG, "FAT 覆蓋已刪 → 回到內嵌 %s", s_page_id);
                    if (!load_page_embedded(s_page_id)) {
                        ESP_LOGW(TAG, "FAT 覆蓋刪除後載入內嵌失敗 → 保留目前畫面");
                    }
                }
            }
        }
        // (1b) theme／icons／fonts／osd 各自一個 stamp，只有真變嘅 layer 重載。
        ui_watch_layers();
        // (2) /data/ui/start 有變 → 切換 page（dev／自動化測試用）
        if (stat(UI_START_PATH, &st) == 0 &&
            ((uint32_t)st.st_mtime != s_start_mtime || (long)st.st_size != s_start_size)) {
            char id[UI_ID_MAX];
            if (read_start_file(id, sizeof(id)) && strcmp(id, s_page_id) != 0) {
                ESP_LOGI(TAG, "FAT %s 要求切去 page %s", UI_START_PATH, id);
                (void)nc_ui_page_enter(id);
            }
            start_watch_snapshot();
        }
        // (3) /data/ui/action 有變 → 觸發一個具名 action（dev／自動化測試用）
        if (stat(UI_ACTION_PATH, &st) == 0 &&
            ((uint32_t)st.st_mtime != s_action_mtime || (long)st.st_size != s_action_size)) {
            char line[64];
            action_watch_snapshot();
            // 只靠 mtime／size 判斷「有人寫過」；同一個 action 可以連續叫人做
            // （例如兩次 osd.toggle），唔可以比對內容。
            if (read_action_file(line, sizeof(line))) {
                char *sp = strchr(line, ' ');
                const char *arg = NULL;
                if (sp != NULL) {
                    *sp = '\0';
                    arg = sp + 1;
                }
                const int idx = nc_ui_action_find(line);
                if (idx < 0) {
                    ESP_LOGE(TAG, "FAT %s：未知 action %s", UI_ACTION_PATH, line);
                } else {
                    ESP_LOGI(TAG, "FAT %s 觸發 action %s%s%s", UI_ACTION_PATH, line,
                             arg ? " arg=" : "", arg ? arg : "");
                    nc_ui_action_call(idx, arg);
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
    // 用家要求：上／下到列表邊界要停住，唔可以由最頂 wrap 去最底。
    // （2026-12-20：focus 0 收到 -1 會跳去第 6 行並 scroll_y 0→124，睇落似
    //「方向反轉」；中間緩衝／decoder 本身冇反轉，UI 呢度 clamp 就夠。）
    int next = s_nav_focus + delta;
    if (next < 0) {
        next = 0;
    } else if (next >= s_nnav) {
        next = s_nnav - 1;
    }
    if (next == s_nav_focus) {
        return;
    }
    s_nav_focus = next;
    focus_apply();
}

static const char *find_widget_id(const lv_obj_t *o)
{
    for (int i = 0; i < s_nwidgets; i++) {
        if (s_widgets[i] == o) {
            return s_widget_ids[i];
        }
    }
    return "?";
}


// ── RenderDock flow：now_setting（ESP-NOW 設定）／remote（遠端遙控）─────────
// 對齊 79-lvgl.js 的 nowFlow／remoteFlow：
//   第一層 focus block → confirm 入 edit（channel／opt／sel／node list）
//   → 旋鈕改 → confirm 或 back 出。動作字串由 nc_ui_data.c 的 act_* 轉入。
//   狀態唔再係假資料：now_setting／remote 讀 nc4_espnow 的真 peer registry
//   （peer cid/MAC/bound、channel、enabled、target）；動作直接叫 transport。
//   下面兩個 cursor 只係 UI focus（跨頁保留），唔係事實來源。
enum { FLOW_EDIT_NONE = 0, FLOW_EDIT_NOW_CHANNEL = 1, FLOW_EDIT_NOW_OPT = 2,
       FLOW_EDIT_NOW_SEL = 3, FLOW_EDIT_REMOTE_NODES = 4,
       FLOW_EDIT_PCA_TARGETS = 5, FLOW_EDIT_PCA_CHANNEL = 6,
       FLOW_EDIT_LAB_TARGETS = 7, FLOW_EDIT_LAB_INDEX = 8 };
static int s_now_opt_sel = -1;   // 可選 cursor（peer registry index；只顯示頭 3 個）
static int s_now_sel_sel = 0;    // 已選 cursor：0=FF 廣播，1..n=bound peers
static int s_remote_sel = 0;

// pca_channel_val／lab_index_txt 係 numXL（Montserrat48）大字：
// 3 位內沿用 48，4 位轉 28，5 位以上轉 22／16，避免「四位數」頂爆／疊去旁邊卡。
// 只換 font，唔改 placeholder 長度（--／--- 只係未初始化，唔係上限）。
static void flow_numxl_fit(const char *id)
{
    if (strcmp(id, "pca_channel_val") != 0 && strcmp(id, "lab_index_txt") != 0) return;
    lv_obj_t *o = find_widget(id);
    if (o == NULL || !lv_obj_check_type(o, &lv_label_class)) return;
    const char *t = lv_label_get_text(o);
    const size_t n = (t != NULL) ? strlen(t) : 0;
    const lv_font_t *f = &lv_font_montserrat_48;
    if (n == 4) f = &lv_font_montserrat_28;
    else if (n == 5) f = &lv_font_montserrat_22;
    else if (n >= 6) f = &lv_font_montserrat_16;
    lv_obj_set_style_text_font(o, f, 0);
}

static void flow_text(const char *id, const char *text)
{
    lv_obj_t *o = find_widget(id);
    if (o != NULL && lv_obj_check_type(o, &lv_label_class)) {
        lv_label_set_text(o, text);
        flow_numxl_fit(id);
    }
}

static void flow_text_color(const char *id, uint32_t rgb)
{
    lv_obj_t *o = find_widget(id);
    if (o != NULL) {
        lv_obj_set_style_text_color(o, lv_color_hex(rgb), 0);
    }
}

static void flow_bg(const char *id, uint32_t rgb, int opa)
{
    lv_obj_t *o = find_widget(id);
    if (o == NULL) return;
    lv_obj_set_style_bg_color(o, lv_color_hex(rgb), 0);
    lv_obj_set_style_bg_opa(o, (lv_opa_t)opa, 0);
}

static void flow_border(const char *id, uint32_t rgb, int width, int opa)
{
    lv_obj_t *o = find_widget(id);
    if (o == NULL) return;
    lv_obj_set_style_border_color(o, lv_color_hex(rgb), 0);
    lv_obj_set_style_border_width(o, (lv_coord_t)width, 0);
    lv_obj_set_style_border_opa(o, (lv_opa_t)opa, 0);
}

static int s_pca_target_sel;
static int s_lab_target_sel;
static bool flow_data_available(const char *key);

static void flow_show(const char *id, bool show)
{
    lv_obj_t *o = find_widget(id);
    if (o == NULL) return;
    if (show) lv_obj_remove_flag(o, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}

// 頁面 JSON 有 3 個 slot；只係設計預留，唔係已初始化資料。未初始化→0 行（唔好顯示假節點／假 target）。
static void flow_lab_unavailable_sync(void)
{
    if (strcmp(s_page_id, "pixel_lab_pca") == 0) {
        if (flow_data_available("pca.available")) return; // backend 有資料時才顯示實際 rows
        flow_text("pca_channel_val", "--");
        for (int i = 0; i < 3; i++) {
            char id[20]; snprintf(id, sizeof id, "tgt_%d", i); flow_show(id, false);
        }
    } else if (strcmp(s_page_id, "pixel_lab_rgb") == 0 || strcmp(s_page_id, "pixel_lab_apa") == 0) {
        if (flow_data_available("pixel.available")) return;
        flow_text("lab_index_txt", "---");
        const int n = (strcmp(s_page_id, "pixel_lab_apa") == 0) ? 2 : 3;
        for (int i = 0; i < n; i++) {
            char id[20]; snprintf(id, sizeof id, "lab_tgt_%d", i); flow_show(id, false);
        }
    }
}

static void flow_lab_target_highlight(void)
{
    const bool pca = (strcmp(s_page_id, "pixel_lab_pca") == 0);
    const bool apa = (strcmp(s_page_id, "pixel_lab_apa") == 0);
    const int count = pca ? 3 : (apa ? 2 : 3);
    const uint32_t accent = pca ? 0xD97706u : (apa ? 0xB18CFFu : 0x3DDC97u);
    const int sel = pca ? s_pca_target_sel : s_lab_target_sel;
    for (int i = 0; i < count; i++) {
        char row[20], txt[32];
        if (pca) snprintf(row, sizeof row, "tgt_%d", i);
        else snprintf(row, sizeof row, "lab_tgt_%d", i);
        flow_bg(row, accent, i == sel ? 20 : 0);
        flow_border(row, accent, i == sel ? 1 : 0, i == sel ? 60 : 0);
        if (pca) snprintf(txt, sizeof txt, "pca_tgt_%d_txt", i);
        else snprintf(txt, sizeof txt, "lab_tgt_%d_txt", i);
        flow_text_color(txt, i == sel ? accent : 0xE9EEF7u);
    }
}

static bool flow_data_available(const char *key)
{
    bool on = false;
    return nc_ui_key_bool(key, &on) && on;
}

// 已選清單 = peer registry 裡面 bound 咗嘅節點（同 remote.bind 係同一份）。
static int flow_now_bound_count(void)
{
    int n = 0;
    const int total = nc4_espnow_peer_count();
    for (int i = 0; i < total && i < NC4_ESPNOW_PEER_MAX; i++) {
        nc4_espnow_peer_t p;
        if (nc4_espnow_peer_get(i, &p) && p.bound) n++;
    }
    return n;
}

static int flow_now_bound_peer(int k)
{
    int seen = 0;
    const int total = nc4_espnow_peer_count();
    for (int i = 0; i < total && i < NC4_ESPNOW_PEER_MAX; i++) {
        nc4_espnow_peer_t p;
        if (nc4_espnow_peer_get(i, &p) && p.bound) {
            if (seen == k) return i;
            seen++;
        }
    }
    return -1;
}

static int flow_now_shown(void)
{
    const int total = nc4_espnow_peer_count();
    return (total > 3) ? 3 : total;      // UI 只有 3 個 row slot
}

static void flow_now_sync(void)
{
    char buf[64];
    if (!flow_data_available("now.available")) {
        flow_text("now_badge_txt", "未連");
        flow_text_color("now_badge_txt", 0x8B95A8u);
        flow_text("now_enable_val", "—");
        flow_text_color("now_enable_val", 0x8B95A8u);
        flow_text("now_channel_val", "—");
        flow_text("now_encrypt_val", "—");
        flow_text_color("now_encrypt_val", 0x8B95A8u);
        flow_text("now_opt_count", "可選 (0)");
        flow_text("now_sel_count", "已選 (0)");
        for (int i = 0; i < 3; i++) {
            char id[20];
            snprintf(id, sizeof id, "opt_lbl_%d", i);
            flow_text(id, "—");
            flow_text_color(id, 0x8B95A8u);
            snprintf(id, sizeof id, "opt_aux_%d", i);
            flow_text(id, "");
            snprintf(id, sizeof id, "opt_row_%d", i);
            flow_bg(id, 0x3DDC97u, 0);
            flow_show(id, false);              // 未初始化：0 行
        }
        flow_text("sel_nodes_txt", "—");
        flow_text_color("sel_nodes_txt", 0x8B95A8u);
        return;
    }
    const int total = nc4_espnow_peer_count();
    const int shown = flow_now_shown();
    if (s_now_opt_sel >= shown) s_now_opt_sel = shown ? 0 : -1;
    const int nbound = flow_now_bound_count();
    if (s_now_sel_sel < 0) s_now_sel_sel = 0;
    if (s_now_sel_sel > nbound) s_now_sel_sel = nbound;

    const bool en = nc4_espnow_enabled();
    flow_text("now_badge_txt", en ? "射頻 ON" : "射頻 OFF");
    flow_text_color("now_badge_txt", en ? 0x3DDC97u : 0x8B95A8u);
    flow_text("now_enable_val", en ? "ON" : "OFF");
    flow_text_color("now_enable_val", en ? 0x3DDC97u : 0x8B95A8u);
    snprintf(buf, sizeof buf, "%d", nc4_espnow_channel());
    flow_text("now_channel_val", buf);
    const bool enc = nc4_espnow_encrypt_on();
    flow_text("now_encrypt_val", enc ? "ON" : "OFF");
    flow_text_color("now_encrypt_val", enc ? 0x3DDC97u : 0x8B95A8u);
    snprintf(buf, sizeof buf, "可選 (%d)", total);
    flow_text("now_opt_count", buf);
    snprintf(buf, sizeof buf, "已選 (%d/%d)", nbound, NC4_ESPNOW_PEER_MAX);
    flow_text("now_sel_count", buf);
    for (int i = 0; i < 3; i++) {
        char id[20];
        snprintf(id, sizeof id, "opt_row_%d", i);
        if (i >= shown) { flow_show(id, false); flow_bg(id, 0x3DDC97u, 0); continue; }
        nc4_espnow_peer_t p;
        if (!nc4_espnow_peer_get(i, &p)) { flow_show(id, false); continue; }
        flow_show(id, true);
        flow_bg(id, 0x3DDC97u, s_now_opt_sel == i ? 14 : 0);
        snprintf(id, sizeof id, "opt_lbl_%d", i);
        snprintf(buf, sizeof buf, "node·%04X", (unsigned)p.cid);
        flow_text(id, buf);
        flow_text_color(id, s_now_opt_sel == i ? 0x3DDC97u : 0xE9EEF7u);
        snprintf(id, sizeof id, "opt_aux_%d", i);
        flow_text(id, p.bound ? "已選" : "");
    }
    flow_bg("sel_ff", 0x3DDC97u, s_now_sel_sel == 0 ? 16 : 0);
    flow_text_color("sel_ff_txt", s_now_sel_sel == 0 ? 0x3DDC97u : 0x8B95A8u);
    flow_text_color("sel_ff_tag", s_now_sel_sel == 0 ? 0x3DDC97u : 0x8B95A8u);
    char lines[256];
    size_t used = 0;
    lines[0] = '\0';
    for (int k = 0; k < nbound; k++) {
        nc4_espnow_peer_t p;
        const int idx = flow_now_bound_peer(k);
        if (idx < 0 || !nc4_espnow_peer_get(idx, &p)) continue;
        const int n = snprintf(lines + used, sizeof(lines) - used, "%s%snode·%04X",
                               k ? "\n" : "",
                               s_now_sel_sel == k + 1 ? "› " : "  ",
                               (unsigned)p.cid);
        if (n < 0 || (size_t)n >= sizeof(lines) - used) break;
        used += (size_t)n;
    }
    if (nbound == 0) snprintf(lines, sizeof lines, "—");
    flow_text("sel_nodes_txt", lines);
    flow_text_color("sel_nodes_txt", s_now_sel_sel > 0 ? 0x3DDC97u : 0xE9EEF7u);
}

static void flow_remote_sync(void)
{
    // 身份永遠跟實際 dev.id／MAC。
    char id[32], mac[32], line[72];
    if (nc_ui_key_str("dev.id", id, sizeof id)) {
        snprintf(line, sizeof line, "cID %s", id);
        flow_text("remote_cid_txt", line);
    }
    if (nc_ui_key_str("dev.mac", mac, sizeof mac)) {
        snprintf(line, sizeof line, "MAC %s", mac);
        flow_text("remote_mac_txt", line);
    }
    if (!flow_data_available("remote.available")) {
        flow_text("remote_count_txt", "0 節點");
        for (int i = 0; i < 3; i++) {
            char rowid[20]; snprintf(rowid, sizeof rowid, "node_%d", i);
            flow_show(rowid, false);
            char txtid[32], stid[32], row[20];
            snprintf(txtid, sizeof txtid, "remote_node_%d_txt", i);
            flow_text(txtid, "—");
            flow_text_color(txtid, 0x8B95A8u);
            snprintf(stid, sizeof stid, "remote_node_%d_status", i);
            flow_text(stid, "");
            snprintf(row, sizeof row, "node_%d", i);
            flow_bg(row, 0x42C2FFu, 0);
            flow_border(row, 0x42C2FFu, 0, 0);
        }
        flow_text("remote_target_txt", "目標 —");
        flow_text("remote_mode_0", "—");
        flow_text("remote_mode_1", "—");
        return;
    }

    // 真正 peer registry（0x100E）：有幾個就畫幾多，最多 3 個顯示 slot。
    const int total = nc4_espnow_peer_count();
    const int shown = (total > 3) ? 3 : total;
    if (s_remote_sel < 0) s_remote_sel = 0;
    if (shown == 0) s_remote_sel = 0;
    else if (s_remote_sel >= shown) s_remote_sel = shown - 1;
    char count[32];
    snprintf(count, sizeof count, "%d 節點", total);
    flow_text("remote_count_txt", count);

    for (int i = 0; i < 3; i++) {
        char rowid[20]; snprintf(rowid, sizeof rowid, "node_%d", i);
        if (i >= shown) { flow_show(rowid, false); continue; }
        nc4_espnow_peer_t peer;
        if (!nc4_espnow_peer_get(i, &peer)) { flow_show(rowid, false); continue; }
        flow_show(rowid, true);
        const bool sel = (i == s_remote_sel);
        char row[20], txtid[32], stid[32], label[32];
        snprintf(row, sizeof row, "node_%d", i);
        flow_bg(row, 0x42C2FFu, sel ? 18 : 0);
        flow_border(row, 0x42C2FFu, sel ? 1 : 0, sel ? 50 : 0);
        snprintf(label, sizeof label, "node·%04X", (unsigned)peer.cid);
        snprintf(txtid, sizeof txtid, "remote_node_%d_txt", i);
        flow_text(txtid, label);
        flow_text_color(txtid, sel ? 0x9FDCFFu : (peer.bound ? 0x3DDC97u : 0xE9EEF7u));
        snprintf(stid, sizeof stid, "remote_node_%d_status", i);
        flow_text(stid, peer.bound ? "已綁" : "");
        flow_text_color(stid, 0x3DDC97u);
    }
    if (shown == 0) {
        flow_text("remote_target_txt", "目標 —");
    } else {
        nc4_espnow_peer_t selp;
        if (nc4_espnow_peer_get(s_remote_sel, &selp)) {
            snprintf(line, sizeof line, "目標 node·%04X", (unsigned)selp.cid);
            flow_text("remote_target_txt", line);
        }
    }
    // 模式目錄（NCMODES）：remote 0x3101/0x3107 feed 之後喺呢度見第一、二個。
    for (int i = 0; i < 2; i++) {
        char mid[24];
        snprintf(mid, sizeof mid, "remote_mode_%d", i);
        const nc_mode_ent_t *e = ((uint32_t)i < nc_mode_catalog_count())
                                     ? nc_mode_catalog_at((uint32_t)i) : NULL;
        if (e == NULL) {
            flow_text(mid, "—");
        } else if (e->name[0] != '\0') {
            flow_text(mid, e->name);
        } else {
            char mb[24];
            snprintf(mb, sizeof mb, "mode·%04X", (unsigned)e->id);
            flow_text(mid, mb);
        }
    }
}

static void flow_sync_current(void)
{
    if (strcmp(s_page_id, "now_setting") == 0) {
        flow_now_sync();
    } else if (strcmp(s_page_id, "remote") == 0) {
        flow_remote_sync();
    }
}

static void flow_wifi_sync(void)
{
    if (strcmp(s_page_id, "settings") != 0) return;
    bool on = false;
    (void)nc_ui_key_bool("net.wifi.enable", &on);
    const uint32_t col = on ? 0x3DDC97u : 0x8B95A8u;
    flow_text("wifi_badge_txt", on ? "Wi-Fi ON" : "Wi-Fi OFF");
    flow_text_color("wifi_badge_txt", col);
    lv_obj_t *badge = find_widget("wifi_badge");
    if (badge != NULL) {
        lv_obj_set_style_bg_color(badge, lv_color_hex(col), 0);
        lv_obj_set_style_border_color(badge, lv_color_hex(col), 0);
    }
    flow_text("wifi_sw_txt", on ? "ON" : "OFF");
    flow_text_color("wifi_sw_txt", col);
}

void nc_ui_flow_wifi_sync(void)
{
    flow_wifi_sync();
}

static void flow_home_sync(void)
{
    uint32_t n = 0;
    if (nc_ui_key_u32("ui.pages.count", &n)) {
        char buf[48];
        snprintf(buf, sizeof buf, "%u 個功能頁 · 旋鈕選頁", (unsigned)n);
        flow_text("pages_count_txt", buf);
    }
}

static void flow_page_loaded(const char *id)
{
    s_flow_edit_code = FLOW_EDIT_NONE;
    if (id == NULL) return;
    if (strcmp(id, "home") == 0) {
        flow_home_sync();
        return;
    }
    if (strcmp(id, "now_setting") == 0) {
        flow_now_sync();
    } else if (strcmp(id, "remote") == 0) {
        flow_remote_sync();
    } else if (strcmp(id, "settings") == 0) {
        flow_wifi_sync();
    } else if (strcmp(id, "pixel_lab_pca") == 0 || strcmp(id, "pixel_lab_rgb") == 0 ||
               strcmp(id, "pixel_lab_apa") == 0) {
        flow_lab_unavailable_sync();
    }
}

static bool flow_exit(void)
{
    if (s_flow_edit_code == FLOW_EDIT_NONE) return false;
    s_flow_edit_code = FLOW_EDIT_NONE;
    flow_sync_current();
    focus_apply();
    return true;
}

static bool flow_confirm(void)
{
    if (s_nnav <= 0 || s_nav_focus < 0 || s_nav_focus >= s_nnav) return false;
    const char *id = find_widget_id(s_nav[s_nav_focus]);
    if (strcmp(s_page_id, "now_setting") == 0) {
        if (s_flow_edit_code != FLOW_EDIT_NONE) return flow_exit();
        if (!flow_data_available("now.available")) return true;  // 未連：唔入 edit
        if (strcmp(id, "now_channel") == 0) {
            s_flow_edit_code = FLOW_EDIT_NOW_CHANNEL;
        } else if (strcmp(id, "now_opt_panel") == 0) {
            if (flow_now_shown() <= 0) return true;            // 0 個可選
            s_flow_edit_code = FLOW_EDIT_NOW_OPT;
            if (s_now_opt_sel < 0 || s_now_opt_sel >= flow_now_shown()) s_now_opt_sel = 0;
        } else if (strcmp(id, "now_sel_panel") == 0) {
            if (flow_now_bound_count() <= 0) return true;     // 0 個已選
            s_flow_edit_code = FLOW_EDIT_NOW_SEL;
        } else return false;
        flow_now_sync();
        focus_apply();
        return true;
    }
    if (strcmp(s_page_id, "remote") == 0) {
        if (s_flow_edit_code != FLOW_EDIT_NONE) return flow_exit();
        if (strcmp(id, "remote_node_list") != 0) return false;
        if (nc4_espnow_peer_count() <= 0) return true;   // 空清單冇嘢入編輯
        s_flow_edit_code = FLOW_EDIT_REMOTE_NODES;
        focus_apply();
        return true;
    }
    if (strcmp(s_page_id, "pixel_lab_pca") == 0) {
        if (s_flow_edit_code != FLOW_EDIT_NONE) return flow_exit();
        if (!flow_data_available("pca.available")) return false;  // 未初始化：冇 selection layer
        if (strcmp(id, "pca_targets") == 0) s_flow_edit_code = FLOW_EDIT_PCA_TARGETS;
        else if (strcmp(id, "pca_channel_txt") == 0) s_flow_edit_code = FLOW_EDIT_PCA_CHANNEL;
        else return false;                      // scan 等 on_press 交返 action
        focus_apply();
        return true;
    }
    if (strcmp(s_page_id, "pixel_lab_rgb") == 0 || strcmp(s_page_id, "pixel_lab_apa") == 0) {
        if (s_flow_edit_code != FLOW_EDIT_NONE) return flow_exit();
        if (!flow_data_available("pixel.available")) return false;  // 未初始化：冇 selection layer
        if (strcmp(id, "lab_targets") == 0) s_flow_edit_code = FLOW_EDIT_LAB_TARGETS;
        else if (strcmp(id, "idx_box") == 0) s_flow_edit_code = FLOW_EDIT_LAB_INDEX;
        else return false;                      // apply 交返 lab.commit action
        focus_apply();
        return true;
    }
    return false;
}

static bool flow_adjust(int delta)
{
    if (s_flow_edit_code == FLOW_EDIT_NONE) return false;
    if (s_flow_edit_code == FLOW_EDIT_NOW_CHANNEL) {
        int ch = nc4_espnow_channel() - 1 + delta;
        ch %= 13;
        if (ch < 0) ch += 13;
        (void)nc4_espnow_set_channel(ch + 1);
    } else if (s_flow_edit_code == FLOW_EDIT_NOW_OPT) {
        const int n = flow_now_shown();
        if (n <= 0) {
            s_now_opt_sel = -1;
        } else {
            if (s_now_opt_sel < 0) s_now_opt_sel = 0;
            s_now_opt_sel = (s_now_opt_sel + delta) % n;
            if (s_now_opt_sel < 0) s_now_opt_sel += n;
        }
    } else if (s_flow_edit_code == FLOW_EDIT_NOW_SEL) {
        const int n = flow_now_bound_count() + 1;
        s_now_sel_sel = (s_now_sel_sel + delta) % n;
        if (s_now_sel_sel < 0) s_now_sel_sel += n;
    } else if (s_flow_edit_code == FLOW_EDIT_REMOTE_NODES) {
        const int n = nc4_espnow_peer_count();
        if (n <= 0) {
            s_remote_sel = 0;
        } else {
            s_remote_sel = (s_remote_sel + delta) % n;
            if (s_remote_sel < 0) s_remote_sel += n;
        }
    } else if (s_flow_edit_code == FLOW_EDIT_PCA_TARGETS) {
        s_pca_target_sel = (s_pca_target_sel + delta) % 3;
        if (s_pca_target_sel < 0) s_pca_target_sel += 3;
        flow_lab_target_highlight();
    } else if (s_flow_edit_code == FLOW_EDIT_LAB_TARGETS) {
        const int n = (strcmp(s_page_id, "pixel_lab_apa") == 0) ? 2 : 3;
        s_lab_target_sel = (s_lab_target_sel + delta) % n;
        if (s_lab_target_sel < 0) s_lab_target_sel += n;
        flow_lab_target_highlight();
    } else if (s_flow_edit_code == FLOW_EDIT_PCA_CHANNEL || s_flow_edit_code == FLOW_EDIT_LAB_INDEX) {
        // 未有真實 channel／index 資料：保留選取層，唔憑空改變顯示值。
    } else {
        return false;
    }
    ESP_LOGI(TAG, "flow adjust code=%d → now ch=%d opt=%d sel=%d／remote sel=%d",
             s_flow_edit_code, nc4_espnow_channel(), s_now_opt_sel, s_now_sel_sel, s_remote_sel);
    flow_sync_current();
    return true;
}

bool nc_ui_flow_action(const char *action, const char *arg)
{
    if (action == NULL) return false;
    if (strncmp(action, "now.", 4) == 0) {
        if (strcmp(action, "now.toggle_enable") == 0) {
            (void)nc4_espnow_set_enabled(!nc4_espnow_enabled());
        } else if (strcmp(action, "now.toggle_encrypt") == 0) {
            if (!nc4_espnow_set_encrypt(!nc4_espnow_encrypt_on())) {
                ESP_LOGW(TAG, "flow now.toggle_encrypt：未設 PMK/LMK → 保持 OFF");
            }
        } else if (strcmp(action, "now.channel_step") == 0) {
            int ch = nc4_espnow_channel();
            if (ch < 1 || ch > 13) ch = 1;
            (void)nc4_espnow_set_channel((ch % 13) + 1);
        } else if (strcmp(action, "now.pick_opt") == 0) {
            int i = atoi(arg ? arg : "0");
            if (i >= 0 && i < flow_now_shown()) s_now_opt_sel = i;
        } else if (strcmp(action, "now.select_ff") == 0) {
            s_now_sel_sel = 0;
            s_now_opt_sel = -1;
        } else if (strcmp(action, "now.scan") == 0) {
            const bool ok = nc4_espnow_scan();
            ESP_LOGI(TAG, "flow now.scan → ESP-NOW 0x100D：%s", ok ? "sent" : "FAIL");
            if (ok && s_now_opt_sel < 0) s_now_opt_sel = 0;
        } else if (strcmp(action, "now.add") == 0) {
            nc4_espnow_peer_t p;
            if (s_now_opt_sel < 0 || s_now_opt_sel >= flow_now_shown() ||
                !nc4_espnow_peer_get(s_now_opt_sel, &p)) {
                ESP_LOGW(TAG, "flow now.add：未揀可選節點");
                return true;
            }
            if (p.bound) {
                ESP_LOGW(TAG, "flow now.add：0x%04X 已在已選清單", (unsigned)p.cid);
                return true;
            }
            const bool ok = nc4_espnow_bind(s_now_opt_sel);
            ESP_LOGI(TAG, "flow now.add → 0x1016 綁定 0x%04X：%s",
                     (unsigned)p.cid, ok ? "sent" : "FAIL");
        } else if (strcmp(action, "now.remove") == 0) {
            if (s_now_sel_sel <= 0) {
                ESP_LOGW(TAG, "flow now.remove：先揀已選節點（FF 不可移除）");
                return true;
            }
            const int idx = flow_now_bound_peer(s_now_sel_sel - 1);
            if (idx >= 0) {
                const bool ok = nc4_espnow_unbind(idx);
                ESP_LOGI(TAG, "flow now.remove → 0x1016 FFFF 解除：%s", ok ? "sent" : "FAIL");
            }
        } else if (strcmp(action, "now.apply") == 0) {
            int n = 0;
            const int total = nc4_espnow_peer_count();
            for (int i = 0; i < total; i++) {
                nc4_espnow_peer_t p;
                if (nc4_espnow_peer_get(i, &p) && p.bound && nc4_espnow_bind(i)) n++;
            }
            ESP_LOGI(TAG, "flow now.apply → 重送 0x1016 至 %d 個已選節點", n);
        } else if (strcmp(action, "now.clear") == 0) {
            const int total = nc4_espnow_peer_count();
            for (int i = 0; i < total; i++) {
                nc4_espnow_peer_t p;
                if (nc4_espnow_peer_get(i, &p) && p.bound) (void)nc4_espnow_unbind(i);
            }
            nc4_espnow_clear_peers();
            s_now_opt_sel = -1;
            s_now_sel_sel = 0;
        } else {
            return false;
        }
        ESP_LOGI(TAG, "flow %s → enabled=%d ch=%d enc=%d opt=%d sel=%d peers=%d bound=%d",
                 action, nc4_espnow_enabled() ? 1 : 0, nc4_espnow_channel(),
                 nc4_espnow_encrypt_on() ? 1 : 0, s_now_opt_sel, s_now_sel_sel,
                 nc4_espnow_peer_count(), nc4_espnow_bound_count());
        flow_now_sync();
        return true;
    }
    if (strncmp(action, "remote.", 7) == 0) {
        if (strcmp(action, "remote.pick") == 0) {
            int i = (arg != NULL) ? atoi(arg) : -1;
            if (i < 0 || i >= nc4_espnow_peer_count()) return true;
            s_remote_sel = i;
            nc4_espnow_peer_t p;
            if (nc4_espnow_peer_get(i, &p)) (void)nc4_espnow_set_target(p.cid);
        } else if (strcmp(action, "remote.scan") == 0) {
            const bool ok = nc4_espnow_scan();
            ESP_LOGI(TAG, "flow remote.scan → ESP-NOW 0x100D：%s", ok ? "sent" : "FAIL");
            return true;
        } else if (strcmp(action, "remote.bind") == 0) {
            const bool ok = nc4_espnow_bind(s_remote_sel);
            ESP_LOGI(TAG, "flow remote.bind idx=%d → %s", s_remote_sel, ok ? "sent" : "FAIL");
        } else if (strcmp(action, "remote.unbind") == 0) {
            const bool ok = nc4_espnow_unbind(s_remote_sel);
            ESP_LOGI(TAG, "flow remote.unbind idx=%d → %s", s_remote_sel, ok ? "sent" : "FAIL");
        } else if (strcmp(action, "remote.fetch_list") == 0) {
            nc4_espnow_peer_t p;
            if (!nc4_espnow_peer_get(s_remote_sel, &p)) {
                ESP_LOGW(TAG, "flow remote.fetch_list：未揀節點");
                return true;
            }
            const uint8_t type = 1;       // LED mode_type（0 = 全部）
            const esp_err_t e = nc4_bus_outbound_send(p.cid, 0x3101, &type, 1);
            ESP_LOGI(TAG, "flow remote.fetch_list → 0x3101 指定 0x%04X：%s",
                     (unsigned)p.cid, esp_err_to_name(e));
            return true;
        } else if (strcmp(action, "remote.fetch_details") == 0) {
            nc4_espnow_peer_t p;
            if (!nc4_espnow_peer_get(s_remote_sel, &p)) {
                ESP_LOGW(TAG, "flow remote.fetch_details：未揀節點");
                return true;
            }
            const uint32_t n = nc_mode_catalog_count();
            int sent = 0;
            for (uint32_t i = 0; i < n; i++) {
                const nc_mode_ent_t *e = nc_mode_catalog_at(i);
                if (e == NULL) continue;
                const uint8_t type = (uint8_t)((e->id >> 8) ? (e->id >> 8) : 1);
                const uint8_t pl[2] = { type, (uint8_t)(e->id & 0xFF) };
                // outbound 4 格 ＋ ESPNOW link TX queue 4 格：一瞬間連發 5 個
                // 0x3107 會在第 5 個撞 ESP_ERR_NO_MEM（實測：0119 冇送到）。
                // 細睡 5 ms 讓較低 prio 的 link TX task 清一格再試 —— 唔可以靜靜漏。
                esp_err_t se = ESP_ERR_NO_MEM;
                for (int attempt = 0; attempt < 40; attempt++) {
                    se = nc4_bus_outbound_send(p.cid, 0x3107, pl, 2);
                    if (se == ESP_OK || se != ESP_ERR_NO_MEM) break;
                    vTaskDelay(pdMS_TO_TICKS(5));
                }
                if (se == ESP_OK) {
                    sent++;
                    // 唔止「有 error 才 retry」：nc4_bus_outbound_send 回 OK 只係
                    // push 到 outbound bus；之後 decode0 先 nc4_link_send → link TX
                    // queue（4 格）。一瞬間連發第 5 個會喺 decode0 嘅 forward 被
                    // 丟（ESP_ERR_NO_MEM），caller 見唔到。所以每個之間讓一讓，
                    // 等 prio 低過 LVGL 的 link TX task 有機會清一格。
                    vTaskDelay(pdMS_TO_TICKS(10));
                } else {
                    ESP_LOGW(TAG, "fetch_details：0x%04X 0x3107 送唔出（%s）",
                             (unsigned)e->id, esp_err_to_name(se));
                }
            }
            ESP_LOGI(TAG, "flow remote.fetch_details → 0x3107 × %d（目錄 %u 筆）→ 0x%04X",
                     sent, (unsigned)n, (unsigned)p.cid);
            return true;
        } else {
            return false;
        }
        ESP_LOGI(TAG, "flow %s → selected idx=%d", action, s_remote_sel);
        flow_remote_sync();
        return true;
    }
    return false;
}

void nc_ui_confirm(void)
{
    if (s_cp_active) {
        cp_confirm();
        return;
    }
    if (flow_confirm()) {
        return;
    }
    if (s_edit_obj != NULL) {
        s_edit_obj = NULL;          // slider edit：再按一下退出
        focus_apply();
        return;
    }
    if (s_nnav <= 0) {
        return;
    }
    lv_obj_t *o = s_nav[s_nav_focus];
    if (lv_obj_check_type(o, &lv_slider_class)) {
        s_edit_obj = o;             // 進入 edit：轉旋鈕改值，再按退出
        focus_apply();
        ESP_LOGI(TAG, "slider edit：%s", find_widget_id(o));
        return;
    }
    if (lv_obj_check_type(o, &lv_switch_class)) {
        s_apply_guard = true;
        lv_obj_set_checked(o, !lv_obj_is_checked(o));
        s_apply_guard = false;
        lv_obj_send_event(o, LV_EVENT_VALUE_CHANGED, NULL);
    } else {
        lv_obj_send_event(o, LV_EVENT_CLICKED, NULL);
    }
}


// ── pixel_controller 專用：兩層操作＋動畫（同 wasm 模擬器一致）────────────────
static lv_obj_t *s_cp_mode_card, *s_cp_bright_card;
static lv_obj_t *s_cp_label[3], *s_cp_dot[3];
static lv_obj_t *s_cp_count, *s_cp_bval, *s_cp_slider;
static lv_obj_t *s_cp_segs[31];
// 模式卡由「全板唯一一本模式目錄」讀（NCMODES）。以前係 CP_MODES[] 寫死四個名，
// 同板上真正嘅 /pixel/modes 完全無關（用家 2026-12-07 指出）。目錄可以由
// 本地 pixel 掃描（source=local）或遠端 0x3101／0x3107 查詢（source=remote）填。
static int cp_mode_count(void)
{
    const uint32_t n = nc_mode_catalog_count();
    return (n > 0x7FFF) ? 0x7FFF : (int)n;
}

static const char *cp_mode_name(int idx)
{
    const nc_mode_ent_t *e = nc_mode_catalog_at((uint32_t)idx);
    return (e != NULL) ? e->name : "";
}
static lv_obj_t *s_cp_frame;
static bool s_cp_frame_shown;
static int s_cp_from_x, s_cp_from_y, s_cp_from_w, s_cp_from_h;
static int s_cp_to_x, s_cp_to_y, s_cp_to_w, s_cp_to_h;

// 焦點框＝單一圓角框（radius 12），由舊卡「飛」去新卡時**全程保持圓角**；
// 同時 border opacity 140↔255、700 ms 一來一回（設計稿 renderdock-glass 的「呼吸」）。
//
// 為什麼改：2026-12-09 用家指出舊 hybrid 會「先變長方形、停低才彈返弧型」——
// 舊做法係動畫時收埋圓角框，改畫四條 2px 直線，想避免每幀 invalidate 大矩形。
// 但 flush_cb 交出嘅係**一個 union 矩形**：飛行時 296×170（100,640 B）、
// stage 11 ms、SPI 10.8 ms、14.4 頁/s —— 即 260 ms 動畫大約 4 幀。
// 直線版嘅 union 一樣係呢個大矩形（只係填色少啲），所以慳唔到運送量，
// 索性保留圓角框：視覺同設計稿一致，成本差唔多。
// 呼吸 = border_opa 每 16 ms 變一次 → 每次 invalidate 整個框 bbox（~61 KB）；
// 閒置頁率由 4.3 升到 ~23 頁/s（2026-12-09 上板實測，drops/fail 0）。
// 呼吸動畫開關（2026-12-14 用家定調：以流暢度優先 → 預設關）。
// 為什麼關：border_opa 140↔255、700 ms、LV_ANIM_REPEAT_INFINITE，每 16 ms
// invalidate 整個焦點框 bbox（~61 KB）；連閒置都食 **62% 單核**
// （CP-F 實測 static 10 s：swdraw 6.20 s），動畫一嚟就冇 CPU 剩 → 肉眼見「卡」。
// studio 線 2026-12-12 亦已喺 4927ee29 關過同一個動畫。要開返就 -DNC_UI_FOCUS_PULSE=1。
#ifndef NC_UI_FOCUS_PULSE
#define NC_UI_FOCUS_PULSE 0
#endif

static void __attribute__((unused)) cp_frame_pulse_cb(void *v, int32_t o)
{
    lv_obj_set_style_border_opa((lv_obj_t *)v, (lv_opa_t)o, 0);
}

static void cp_frame_pulse_start(void)
{
#if !NC_UI_FOCUS_PULSE
    return;
#else
    if (s_cp_frame == NULL) {
        return;
    }
    if (lv_anim_get(s_cp_frame, cp_frame_pulse_cb) != NULL) {
        return;                     // 已經呼吸緊：唔好中途重設相位
    }
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_cp_frame);
    lv_anim_set_values(&a, 140, 255);
    // 設計稿（wasm sim_main.c）：700 ms 去、700 ms 回、ease-in-out。
    lv_anim_set_duration(&a, 700);
    lv_anim_set_reverse_duration(&a, 700);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_set_exec_cb(&a, cp_frame_pulse_cb);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_start(&a);
#endif
}

static void cp_anim_progress(void *v, int32_t p)
{
    lv_obj_t *f = (lv_obj_t *)v;
    const int x = s_cp_from_x + (s_cp_to_x - s_cp_from_x) * p / 1000;
    const int y = s_cp_from_y + (s_cp_to_y - s_cp_from_y) * p / 1000;
    const int w = s_cp_from_w + (s_cp_to_w - s_cp_from_w) * p / 1000;
    const int h = s_cp_from_h + (s_cp_to_h - s_cp_from_h) * p / 1000;
    lv_obj_set_pos(f, x, y);
    lv_obj_set_size(f, w, h);
}

static void cp_anim_done(lv_anim_t *a)
{
    (void)a;
    if (s_cp_frame == NULL) return;
    lv_obj_set_pos(s_cp_frame, s_cp_to_x, s_cp_to_y);
    lv_obj_set_size(s_cp_frame, s_cp_to_w, s_cp_to_h);
    lv_obj_remove_flag(s_cp_frame, LV_OBJ_FLAG_HIDDEN);
    s_cp_need_snap = true;
    s_cp_need_final_refr = true;
}

static void cp_ensure_frame(void)
{
    if (s_cp_frame != NULL) return;
    s_cp_frame = lv_obj_create(lv_layer_top());
    lv_obj_remove_flag(s_cp_frame, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(s_cp_frame, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(s_cp_frame, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_cp_frame, 2, 0);
    lv_obj_set_style_border_color(s_cp_frame, lv_color_hex(0x3DDC97), 0);
    lv_obj_set_style_border_opa(s_cp_frame, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(s_cp_frame, 12, 0);
    lv_obj_set_style_pad_all(s_cp_frame, 0, 0);
    lv_obj_add_flag(s_cp_frame, LV_OBJ_FLAG_HIDDEN);
}

static void cp_set_color(lv_color_t col)
{
    lv_obj_set_style_border_color(s_cp_frame, col, 0);
}

static void cp_place_frame(lv_obj_t *card, bool animate, bool edit)
{
    if (card == NULL) return;
    s_cp_target_card = card;
    cp_ensure_frame();
    lv_area_t a;
    lv_obj_get_coords(card, &a);
    const int x = a.x1;
    const int y = a.y1;
    const int w = lv_area_get_width(&a), h = lv_area_get_height(&a);
    if (w <= 0 || h <= 0) return;
    cp_set_color(lv_color_hex(edit ? 0xF5A83C : 0x3DDC97));
    lv_obj_set_style_border_width(s_cp_frame, edit ? 3 : 2, 0);
    if (lv_obj_has_flag(s_cp_frame, LV_OBJ_FLAG_HIDDEN)) {
        animate = false;                    // 第一次出現：直接定位，唔由 0 扯出嚟
    }
    if (!animate) {
        lv_anim_delete(s_cp_frame, cp_anim_progress);
        lv_obj_set_pos(s_cp_frame, x, y);
        lv_obj_set_size(s_cp_frame, w, h);
        lv_obj_remove_flag(s_cp_frame, LV_OBJ_FLAG_HIDDEN);
        cp_frame_pulse_start();
        if (!s_cp_frame_shown) {
            s_cp_frame_shown = true;
            lv_obj_invalidate(lv_screen_active());
            lv_obj_invalidate(s_cp_frame);   // 第一次出框：top layer 要自己 invalidate，否則要等下次重畫
        }
        return;
    }
    s_cp_from_x = lv_obj_get_x(s_cp_frame);
    s_cp_from_y = lv_obj_get_y(s_cp_frame);
    s_cp_from_w = lv_obj_get_width(s_cp_frame);
    s_cp_from_h = lv_obj_get_height(s_cp_frame);
    s_cp_to_x = x; s_cp_to_y = y; s_cp_to_w = w; s_cp_to_h = h;
    lv_obj_remove_flag(s_cp_frame, LV_OBJ_FLAG_HIDDEN);   // 全程睇得見：一路都係圓角框
    cp_frame_pulse_start();
    s_cp_frame_shown = true;
    lv_anim_delete(s_cp_frame, cp_anim_progress);
    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, s_cp_frame);
    lv_anim_set_values(&anim, 0, 1000);
    // 設計稿（wasm sim_main.c）：260 ms、ease-out-back（中間加速、尾段微微過衝）。
    // 2026-12-14 實測：260 → 160 ms 之後用家話「上一個版本好啲」→ 定案 260 ms。
    // （量測上兩者幾乎一樣：50.5 fps、0 幀 ≥22 ms、swdraw 差 ~1 個百分點；
    //  差別係手感 —— 160 ms 反而覺得急。留參數方便日後再試。）
#ifndef NC_UI_FRAME_FLIGHT_MS
#define NC_UI_FRAME_FLIGHT_MS 260
#endif
    lv_anim_set_time(&anim, NC_UI_FRAME_FLIGHT_MS);
    lv_anim_set_exec_cb(&anim, cp_anim_progress);
    lv_anim_set_path_cb(&anim, lv_anim_path_custom_bezier3);
    LV_ANIM_SET_EASE_OUT_BACK(&anim);
    lv_anim_set_completed_cb(&anim, cp_anim_done);
    lv_anim_start(&anim);
}

static void cp_setup_cells(void)
{
    // 固定 cell 闊度：中心 zh 16 用 120、上下 zh_s 12 用 92；
    // zh_s／zh 子集已補齊 mode 名同 runtime 中文字（甦／覺／戰、維修／儲能／脈動…）。
    // 全部 label 同闊＋text 置中，綠點 align_to 左邊就會固定唔跳。
    if (s_cp_label[0]) { lv_obj_set_width(s_cp_label[0], 92); lv_obj_set_style_text_align(s_cp_label[0], LV_TEXT_ALIGN_CENTER, 0); }
    if (s_cp_label[2]) { lv_obj_set_width(s_cp_label[2], 92); lv_obj_set_style_text_align(s_cp_label[2], LV_TEXT_ALIGN_CENTER, 0); }
    if (s_cp_label[1]) { lv_obj_set_width(s_cp_label[1], 120); lv_obj_set_style_text_align(s_cp_label[1], LV_TEXT_ALIGN_CENTER, 0); }
}

static void cp_draw_wheel(void)
{
    const int n = cp_mode_count();
    // 目錄空（例如控制面板未連節點）→ 顯示「未有模式」，游標歸零。
    if (n <= 0) {
        s_cp_cursor = 0;
        s_cp_active_idx = 0;
        if (s_cp_label[0]) lv_label_set_text(s_cp_label[0], "");
        if (s_cp_label[1]) {
            // 唔用全形括號：mode_cur 固定闊 120 px、zh 16px，「（未有任何模式）」
            // 8 字 = 128 px 會爆一行，只有「）」跌第二行；拿掉括號 6 字 = 96 px 一行過。
            lv_label_set_text(s_cp_label[1], "未有任何模式");
            ui_warn_missing_glyphs("cp.empty", s_font_zh, "未有任何模式");
            lv_obj_align(s_cp_label[1], LV_ALIGN_CENTER, 0, 6);
        }
        if (s_cp_label[2]) lv_label_set_text(s_cp_label[2], "");
        if (s_cp_dot[0]) lv_obj_add_flag(s_cp_dot[0], LV_OBJ_FLAG_HIDDEN);
        if (s_cp_dot[1]) lv_obj_add_flag(s_cp_dot[1], LV_OBJ_FLAG_HIDDEN);
        if (s_cp_dot[2]) lv_obj_add_flag(s_cp_dot[2], LV_OBJ_FLAG_HIDDEN);
        if (s_cp_count) lv_label_set_text(s_cp_count, "0");
        return;
    }
    if (s_cp_cursor >= n) s_cp_cursor = n - 1;
    if (s_cp_active_idx >= n) s_cp_active_idx = n - 1;
    // 真正播放中的 mode（mode schedule mirror）優先決定綠點。
    {
        const uint16_t cur = ui_mode_current_mode();
        if (cur != 0) {
            for (int i = 0; i < n; i++) {
                const nc_mode_ent_t *e = nc_mode_catalog_at((uint32_t)i);
                if (e != NULL && e->id == cur) {
                    s_cp_active_idx = i;
                    break;
                }
            }
        }
    }
    // 非編輯時，轉盤中央跟隨真正播放中的 mode：外部設定（0x3105／0xF06D／
    // 開機 restore／auto_play 換場）之後唔會再停留喺舊選擇，否則畫面上「模式卡」
    // 同「計時／實際播放」就好似斷開連接（用家 2026-12-08 指出）。
    if (!s_cp_edit && s_cp_cursor != s_cp_active_idx && n > 0) {
        ESP_LOGI(TAG, "CP 轉盤跟隨播放中 mode：%s（idx %d→%d）",
                 cp_mode_name(s_cp_active_idx), s_cp_cursor, s_cp_active_idx);
        s_cp_cursor = s_cp_active_idx;
    }
    if (s_cp_dot[0]) lv_obj_clear_flag(s_cp_dot[0], LV_OBJ_FLAG_HIDDEN);
    if (s_cp_dot[1]) lv_obj_clear_flag(s_cp_dot[1], LV_OBJ_FLAG_HIDDEN);
    if (s_cp_dot[2]) lv_obj_clear_flag(s_cp_dot[2], LV_OBJ_FLAG_HIDDEN);
    const int prev = (s_cp_cursor + n - 1) % n;
    const int next = (s_cp_cursor + 1) % n;
    if (s_cp_label[0]) {
        const char *nm = cp_mode_name(prev);
        ui_warn_missing_glyphs("cp.mode_prev", s_font_zh_s, nm);
        lv_label_set_text(s_cp_label[0], nm);
        lv_obj_align(s_cp_label[0], LV_ALIGN_CENTER, 0, -28);
    }
    if (s_cp_label[1]) {
        const char *nm = cp_mode_name(s_cp_cursor);
        ui_warn_missing_glyphs("cp.mode_cur", s_font_zh, nm);
        lv_label_set_text(s_cp_label[1], nm);
        lv_obj_align(s_cp_label[1], LV_ALIGN_CENTER, 0, 6);
    }
    if (s_cp_label[2]) {
        const char *nm = cp_mode_name(next);
        ui_warn_missing_glyphs("cp.mode_next", s_font_zh_s, nm);
        lv_label_set_text(s_cp_label[2], nm);
        lv_obj_align(s_cp_label[2], LV_ALIGN_CENTER, 0, 36);
    }
    if (s_cp_dot[0] && s_cp_label[0]) lv_obj_align_to(s_cp_dot[0], s_cp_label[0], LV_ALIGN_OUT_LEFT_MID, -8, 0);
    if (s_cp_dot[1] && s_cp_label[1]) lv_obj_align_to(s_cp_dot[1], s_cp_label[1], LV_ALIGN_OUT_LEFT_MID, -8, 0);
    if (s_cp_dot[2] && s_cp_label[2]) lv_obj_align_to(s_cp_dot[2], s_cp_label[2], LV_ALIGN_OUT_LEFT_MID, -8, 0);
    if (s_cp_dot[0]) lv_obj_set_style_bg_color(s_cp_dot[0], lv_color_hex(prev == s_cp_active_idx ? 0x3DDC97 : 0x3A4450), 0);
    if (s_cp_dot[1]) lv_obj_set_style_bg_color(s_cp_dot[1], lv_color_hex(s_cp_cursor == s_cp_active_idx ? 0x3DDC97 : 0x3A4450), 0);
    if (s_cp_dot[2]) lv_obj_set_style_bg_color(s_cp_dot[2], lv_color_hex(next == s_cp_active_idx ? 0x3DDC97 : 0x3A4450), 0);
    // 有待播放的 mode（UI confirm 或 0x3105 指令都經同一條隊）→ 顯示倒數。
    const uint16_t pend = (nc_px_paint_pending_mode != NULL)
                              ? nc_px_paint_pending_mode() : 0xFFFF;
    const int32_t left = (nc_px_paint_pending_ms != NULL)
                             ? nc_px_paint_pending_ms() : -1;
    if (pend != 0xFFFF && left > 0) {
        const int secs = (int)((left + 999) / 1000);
        const char *nm = cp_mode_name_by_id(pend);
        if (s_cp_count) {
            // LVGL 自己格式化（唔經 snprintf，避免 -Wformat-truncation 對 name 長度報錯）。
            lv_label_set_text_fmt(s_cp_count, "%.*s %d s", 20,
                                  (nm != NULL) ? nm : "mode", secs);
        }
        // 中間 label 顯示「即將播放」的模式（用戶一眼知等緊邊個）。
        if (s_cp_label[1] && nm != NULL) {
            lv_label_set_text(s_cp_label[1], nm);
        }
        return;
    }
    if (s_cp_count) {
        char buf[24];
        snprintf(buf, sizeof buf, "%d / %d", s_cp_cursor + 1, n);
        lv_label_set_text(s_cp_count, buf);
    }
}

static void cp_draw_bright(bool apply)
{
    if (s_cp_bval) {
        char buf[16];
        snprintf(buf, sizeof buf, "%d / 31", s_cp_bright);
        lv_label_set_text(s_cp_bval, buf);
    }
    for (int i = 0; i < 31; i++) {
        if (s_cp_segs[i] == NULL) continue;
        lv_color_t c = lv_color_hex(0x1F242C);
        if (i < s_cp_bright) {
            int t = (i * 255) / 31;
            c = lv_color_mix(lv_color_hex(0x42C2FF), lv_color_hex(0x3DDC97), (uint8_t)(255 - t));
        }
        lv_obj_set_style_bg_color(s_cp_segs[i], c, 0);
    }
    if (apply) {
        char arg[16];
        snprintf(arg, sizeof arg, "%d", s_cp_bright);
        const int idx = nc_ui_action_find("pixel.brightness.set");
        if (idx >= 0) {
            nc_ui_action_call(idx, arg);   // 燈效亮度（控制外部燈），唔再經螢幕背光
        } else {
            ESP_LOGW(TAG, "CP 亮度：action pixel.brightness.set 唔存在");
        }
        ESP_LOGI(TAG, "CP 燈效亮度=%d/31（唔係螢幕背光）", s_cp_bright);
    }
}

static void cp_roll_cb(void *v, int32_t y) { lv_obj_set_style_translate_y((lv_obj_t *)v, y, 0); }
static void cp_pulse_cb(void *v, int32_t s) {
    lv_obj_set_style_transform_scale_x((lv_obj_t *)v, s, 0);
    lv_obj_set_style_transform_scale_y((lv_obj_t *)v, s, 0);
}

static void cp_roll(int dir)
{
    lv_obj_t *items[6] = { s_cp_label[0], s_cp_label[1], s_cp_label[2],
                           s_cp_dot[0], s_cp_dot[1], s_cp_dot[2] };
    for (int i = 0; i < 6; i++) {
        lv_obj_t *o = items[i];
        if (o == NULL) continue;
        lv_anim_t a;
        lv_anim_init(&a);
        lv_anim_set_var(&a, o);
        lv_anim_set_values(&a, dir > 0 ? 7 : -7, 0);
        lv_anim_set_time(&a, 190);
        lv_anim_set_exec_cb(&a, cp_roll_cb);
        lv_anim_set_path_cb(&a, lv_anim_path_custom_bezier3);
        LV_ANIM_SET_EASE_OUT_BACK(&a);
        lv_anim_start(&a);
    }
    if (s_cp_dot[1]) {
        lv_anim_t p;
        lv_anim_init(&p);
        lv_anim_set_var(&p, s_cp_dot[1]);
        lv_anim_set_values(&p, 256, 300);
        lv_anim_set_time(&p, 90);
        lv_anim_set_reverse_duration(&p, 140);
        lv_anim_set_exec_cb(&p, cp_pulse_cb);
        lv_anim_set_path_cb(&p, lv_anim_path_custom_bezier3);
        LV_ANIM_SET_EASE_OUT_BACK(&p);
        lv_anim_start(&p);
    }
}

static void nc_cp_reset(void)
{
    s_cp_active = false;
    s_cp_frame_shown = false;
    s_cp_pending_init = false;
    s_cp_need_final_refr = false;
    s_cp_need_snap = false;
    s_cp_target_card = NULL;
    s_cp_frame_shown = false;
    if (s_cp_frame != NULL) {
        lv_obj_delete(s_cp_frame);
        s_cp_frame = NULL;
    }
    s_cp_mode_card = s_cp_bright_card = NULL;
    memset(s_cp_label, 0, sizeof s_cp_label);
    memset(s_cp_dot, 0, sizeof s_cp_dot);
    memset(s_cp_segs, 0, sizeof s_cp_segs);
    s_cp_count = s_cp_bval = s_cp_slider = NULL;
    s_cp_timer_val = s_cp_timer_chip = s_cp_timer_bar = NULL;
    s_cp_timer_track = NULL;
    s_cp_timer_seen = 0xFFFFFFFFu;
    s_cp_timer_state = -1;
    s_cp_timer_ps = -1;
    s_cp_timer_cur = 0;
    s_cp_timer_bar_w = 0xFFFFFFFFu;
    s_cp_timer_log_s = 0xFFFFFFFFu;
    s_cp_timer_log_bar = 0xFFFFFFFFu;
    s_cp_timer_full_logged = false;
    s_cp_preview_id = 0;
    s_cp_preview_start_ms = 0;
}

static void nc_cp_on_page_loaded(const char *id)
{
    nc_cp_reset();
    if (id == NULL || strcmp(id, "pixel_controller") != 0) return;
    {
        const int8_t oe = nc_ui_registry_mode_on_end();
        ESP_LOGI(TAG, "CP 倒數圈尾：on_end=%s（ui.json）",
                 (oe == 1) ? "next" : (oe == 2) ? "stop" : (oe == 0) ? "loop" : "default(loop)");
    }
    s_cp_mode_card = find_widget("mode_card");
    s_cp_bright_card = find_widget("bright_card");
    s_cp_label[0] = find_widget("mode_prev");
    s_cp_label[1] = find_widget("mode_cur");
    s_cp_label[2] = find_widget("mode_next");
    s_cp_dot[0] = find_widget("dot_prev");
    s_cp_dot[1] = find_widget("dot_cur");
    s_cp_dot[2] = find_widget("dot_next");
    s_cp_count = find_widget("mode_count");
    s_cp_bval = find_widget("bright_val");
    s_cp_slider = find_widget("bright_sl");
    s_cp_timer_val = find_widget("timer_val");
    s_cp_timer_chip = find_widget("timer_chip");
    s_cp_timer_bar = find_widget("timer_bar");
    s_cp_timer_track = find_widget("timer_track");
    s_cp_timer_seen = 0xFFFFFFFFu;
    s_cp_timer_state = -1;
    s_cp_timer_log_s = 0xFFFFFFFFu;
    s_cp_timer_log_bar = 0xFFFFFFFFu;
    s_cp_timer_full_logged = false;
    for (int i = 0; i < 31; i++) {
        char id2[12];
        snprintf(id2, sizeof id2, "seg_%d", i);
        s_cp_segs[i] = find_widget(id2);
    }
    if (s_cp_mode_card == NULL || s_cp_bright_card == NULL) {
        ESP_LOGE(TAG, "pixel_controller：搵唔到 mode_card／bright_card，退回 flat nav");
        return;
    }
    s_cp_active = true;
    s_cp_section = 0;
    s_cp_edit = 0;
    // 還原上次選擇（NCSTORE last_mode_id）——跨開機／斷電都記得。
    s_cp_cursor = 0;
    s_cp_active_idx = 0;
    const uint32_t last = nc_db_get_u32(NC_MODE_DB_KEY_LAST, NULL);
    if (last != 0) {
        for (uint32_t i = 0; i < nc_mode_catalog_count(); i++) {
            const nc_mode_ent_t *e = nc_mode_catalog_at(i);
            if (e != NULL && e->id == (uint16_t)last) {
                s_cp_cursor = s_cp_active_idx = (int)i;
                break;
            }
        }
    }
    s_cp_bright = 20;
    uint32_t pb = 20;
    if (nc_ui_key_u32("pixel.brightness", &pb) && pb <= 31) {
        s_cp_bright = (int)pb;     // 跟返 pixel.brightness（燈效亮度，唔係螢幕背光）
    }
    cp_setup_cells();
    cp_draw_wheel();
    cp_draw_bright(false);
    s_cp_pending_init = true;
    // 移除 flat nav 外框，改由 focus frame 顯示
    for (int i = 0; i < s_nnav; i++) lv_obj_set_style_outline_width(s_nav[i], 0, 0);
}

static void cp_rotary(int delta)
{
    if (!s_cp_active || delta == 0) return;
    if (!s_cp_edit) {
        s_cp_section = (s_cp_section + (delta > 0 ? 1 : -1) + 2) % 2;
        cp_place_frame(s_cp_section == 0 ? s_cp_mode_card : s_cp_bright_card, true, false);
        return;
    }
    if (s_cp_section == 0) {
        const int n = cp_mode_count();
        if (n > 0) {
            s_cp_cursor = (s_cp_cursor + (delta > 0 ? 1 : -1) + n) % n;
        }
        cp_draw_wheel();
        cp_roll(delta);
    } else {
        s_cp_bright += (delta > 0 ? 1 : -1);
        if (s_cp_bright < 0) s_cp_bright = 0;
        if (s_cp_bright > 31) s_cp_bright = 31;
        cp_draw_bright(true);
    }
}

// 控制面板（冇 pixel 管線）揀完 mode：經 outbound→ESPNOW 向 remote target 送
// 0x3105 MODE_SET（同 0x3105 命令語義：start_delay_ms=3000、brightness=255 不改）。
// target 未有（重掃後未揀）→ 退回第一個 bound peer。兩個都冇 → false。
static bool flow_remote_set_mode(uint16_t id)
{
    uint16_t tgt = nc4_espnow_target();
    if (tgt == 0xFFFF) {
        const int n = nc4_espnow_peer_count();
        for (int i = 0; i < n; i++) {
            nc4_espnow_peer_t p;
            if (nc4_espnow_peer_get(i, &p) && p.bound) { tgt = p.cid; break; }
        }
    }
    if (tgt == 0xFFFF) return false;
    uint8_t pl[5];
    pl[0] = (uint8_t)((id >> 8) ? (id >> 8) : 1);    // mode_type（LED=1）
    pl[1] = (uint8_t)(id & 0xFF);                    // mode_id
    pl[2] = (uint8_t)(3000 & 0xFF);                  // start_delay_ms LE
    pl[3] = (uint8_t)(3000 >> 8);
    pl[4] = 255;                                     // brightness 255 = 不改
    const esp_err_t e = nc4_bus_outbound_send(tgt, 0x3105, pl, sizeof pl);
    ESP_LOGI(TAG, "CP 套用 mode 0x%04X → 遠端 0x%04X（0x3105，3s）：%s",
             (unsigned)id, (unsigned)tgt, esp_err_to_name(e));
    return e == ESP_OK;
}

static void cp_confirm(void)
{
    if (!s_cp_active) return;
    ESP_LOGI(TAG, "CP confirm：section=%d edit=%d", s_cp_section, s_cp_edit);
    if (!s_cp_edit) {
        s_cp_edit = 1;
        if (s_cp_section == 0) s_cp_cursor = s_cp_active_idx;
        cp_draw_wheel();
        cp_place_frame(s_cp_section == 0 ? s_cp_mode_card : s_cp_bright_card, true, true);
        return;
    }
    if (s_cp_section == 0) {
        s_cp_active_idx = s_cp_cursor;
        // 確認咗先開始倒數：清 preview id，下一個 tick 會用新 mode 由頭倒；
        // 就算揀返同一隻都重新嚟（用家要「確定才會跳進去」）。
        s_cp_preview_id = 0;
        s_cp_preview_start_ms = 0;
        s_cp_preview_stopped = false;
        const nc_mode_ent_t *e = nc_mode_catalog_at((uint32_t)s_cp_active_idx);
        if (e != NULL) {
            const esp_err_t se = nc_db_put_u32(NC_MODE_DB_KEY_LAST, e->id);
            if (se != ESP_OK) {
                ESP_LOGW(TAG, "記住 mode %u：NCSTORE 寫入失敗（%s）",
                         (unsigned)e->id, esp_err_to_name(se));
            } else if (nc_db_flush() != ESP_OK) {
                // **一定要 flush**：NCSTORE 改 RAM 唔會自動落盤 —— 重開機就冇咗，
                // 開機亦唔可能恢復上次選擇（之前就係漏了這步）。
                ESP_LOGW(TAG, "記住 mode %u：NCSTORE 落盤失敗", (unsigned)e->id);
            }
            if (nc_px_paint_request_mode != NULL) {
                const esp_err_t re = nc_px_paint_request_mode(e->id, 3000);
                ESP_LOGI(TAG, "CP 套用 mode %u（3s 倒數，%s）",
                         (unsigned)e->id, esp_err_to_name(re));
            } else if (flow_remote_set_mode(e->id)) {
                // 已送 0x3105（outbound → ESPNOW → 遠端）。
            } else {
                ESP_LOGI(TAG, "CP 選 mode %u：本機冇 pixel 管線、亦未綁遠端 → 只顯示",
                         (unsigned)e->id);
            }
        }
    }
    s_cp_edit = 0;
    cp_draw_wheel();
    cp_place_frame(s_cp_section == 0 ? s_cp_mode_card : s_cp_bright_card, true, false);
}

static bool cp_back(void)
{
    ESP_LOGI(TAG, "CP back：section=%d edit=%d", s_cp_section, s_cp_edit);
    if (!s_cp_active || !s_cp_edit) return false;
    s_cp_edit = 0;
    if (s_cp_section == 0) s_cp_cursor = s_cp_active_idx;
    cp_draw_wheel();
    cp_place_frame(s_cp_section == 0 ? s_cp_mode_card : s_cp_bright_card, true, false);
    return true;
}

// ── display-only：外部 0x3105 MODE_SET 直接套用 UI mode ─────────────────────
// 同 UI confirm 一樣會更新 active mode／記 NCSTORE last mode／重設倒數；
// 但唔入 edit 模式、唔郁游標，所以螢幕直接跳到指定模式（保持綠框）。
static int cp_mode_index_by_id(uint16_t mode_id)
{
    for (uint32_t i = 0; i < nc_mode_catalog_count(); i++) {
        const nc_mode_ent_t *e = nc_mode_catalog_at(i);
        if (e != NULL && e->id == mode_id) {
            return (int)i;
        }
    }
    return -1;
}

static bool cp_apply_external_mode(uint16_t mode_id, uint8_t brightness)
{
    int idx = cp_mode_index_by_id(mode_id);
    if (idx < 0) {
        // 容忍 raw 8-bit mode id（0x01xx 低 byte）。
        const uint16_t alt = (uint16_t)(0x0100u | (mode_id & 0xFFu));
        idx = cp_mode_index_by_id(alt);
    }
    if (idx < 0) {
        ESP_LOGW(TAG, "外部 MODE_SET：mode 0x%04X 唔喺目錄（%u 個）",
                 (unsigned)mode_id, (unsigned)nc_mode_catalog_count());
        return false;
    }
    const nc_mode_ent_t *e = nc_mode_catalog_at((uint32_t)idx);
    const uint32_t id = (e != NULL) ? e->id : mode_id;
    if (brightness != 255) {
        ESP_LOGW(TAG, "外部 MODE_SET：brightness=%u 未支援（唔係螢幕背光；維持原亮度）",
                 (unsigned)brightness);
    }
    if (!s_cp_active) {
        // 唔喺 pixel_controller：記低 last mode，入返頁面時 nc_cp_on_page_loaded 會還原。
        (void)nc_db_put_u32(NC_MODE_DB_KEY_LAST, id);
        if (nc_db_flush() != ESP_OK) {
            ESP_LOGW(TAG, "外部 MODE_SET：記住 mode %u 落盤失敗", (unsigned)id);
        }
        ESP_LOGI(TAG, "外部 MODE_SET：mode 0x%04X 已記錄（pixel_controller 未開）",
                 (unsigned)id);
        return true;
    }
    s_cp_section = 0;
    s_cp_edit = 0;
    s_cp_cursor = idx;
    s_cp_active_idx = idx;
    s_cp_preview_id = 0;
    s_cp_preview_start_ms = 0;
    s_cp_preview_stopped = false;
    if (nc_db_put_u32(NC_MODE_DB_KEY_LAST, id) == ESP_OK && nc_db_flush() != ESP_OK) {
        ESP_LOGW(TAG, "外部 MODE_SET：記住 mode %u 落盤失敗", (unsigned)id);
    }
    cp_draw_wheel();
    if (s_cp_mode_card != NULL && !s_cp_pending_init) {
        cp_place_frame(s_cp_mode_card, false, false);
    }
    ESP_LOGI(TAG, "外部 MODE_SET：mode 0x%04X（%s）→ UI 直接套用（idx %d）",
             (unsigned)id, (e != NULL) ? e->name : "-", idx);
    return true;
}

// 由 nc_ui_tick() 每個 LVGL loop 呼叫：收 NC4 任務交嚟嘅請求；delay 到就套用。
static void ui_ext_mode_poll(uint32_t now_ms)
{
    const uint32_t s1 = atomic_load_explicit(&s_ext_mode_seq, memory_order_acquire);
    if ((s1 & 1u) == 0u && s1 != s_ext_mode_seen_seq) {
        const uint16_t id = s_ext_mode_req_id;
        const uint16_t delay = s_ext_mode_req_delay;
        const uint8_t bright = s_ext_mode_req_bright;
        atomic_thread_fence(memory_order_acquire);
        const uint32_t s2 = atomic_load_explicit(&s_ext_mode_seq, memory_order_acquire);
        if (s1 == s2) {
            s_ext_mode_seen_seq = s1;
            ESP_LOGI(TAG, "外部 MODE_SET 請求：mode=0x%04X、delay=%u ms、brightness=%u",
                     (unsigned)id, (unsigned)delay, (unsigned)bright);
            s_ext_mode_pending = true;
            s_ext_mode_pending_id = id;
            s_ext_mode_pending_bright = bright;
            s_ext_mode_apply_at = now_ms + (uint32_t)delay;
            if (delay == 0u) {
                s_ext_mode_pending = false;
                (void)cp_apply_external_mode(id, bright);
            }
        }
    }
    if (s_ext_mode_pending && (int32_t)(now_ms - s_ext_mode_apply_at) >= 0) {
        s_ext_mode_pending = false;
        (void)cp_apply_external_mode(s_ext_mode_pending_id, s_ext_mode_pending_bright);
    }
}

void nc_ui_mode_request(uint16_t mode_id, uint16_t delay_ms, uint8_t brightness)
{
    const uint32_t seq = atomic_load_explicit(&s_ext_mode_seq, memory_order_relaxed);
    atomic_store_explicit(&s_ext_mode_seq, seq + 1u, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    s_ext_mode_req_id = mode_id;
    s_ext_mode_req_delay = delay_ms;
    s_ext_mode_req_bright = brightness;
    atomic_store_explicit(&s_ext_mode_seq, seq + 2u, memory_order_release);
}

void nc_ui_adjust(int delta)
{
    if (s_cp_active) {
        cp_rotary(delta);
        return;
    }
    if (delta == 0) {
        return;
    }
    if (flow_adjust(delta)) {
        return;
    }
    if (s_edit_obj != NULL) {
        int v = (int)lv_slider_get_value(s_edit_obj) + delta;
        if (v < 0) {
            v = 0;
        } else if (v > 100) {
            v = 100;
        }
        lv_slider_set_value(s_edit_obj, v, LV_ANIM_OFF);
        lv_obj_send_event(s_edit_obj, LV_EVENT_VALUE_CHANGED, NULL);
        return;
    }
    nc_ui_focus_next(delta);
}

int nc_ui_scroll_y(void)
{
    if (s_cp_active || s_nnav <= 0 || s_nav_focus < 0 || s_nav_focus >= s_nnav) {
        return -1;
    }
    lv_obj_t *o = (s_edit_obj != NULL) ? s_edit_obj : s_nav[s_nav_focus];
    lv_obj_t *p = (o != NULL) ? lv_obj_get_parent(o) : NULL;
    return (p != NULL) ? (int)lv_obj_get_scroll_y(p) : -1;
}

bool nc_ui_editing(void)
{
    return s_edit_obj != NULL || s_flow_edit_code != 0;
}

bool nc_ui_exit(void)
{
    if (s_cp_active && cp_back()) {
        return true;
    }
    if (flow_exit()) {
        return true;
    }
    if (s_edit_obj != NULL) {
        s_edit_obj = NULL;          // 返回鍵：先退出 edit，唔跳頁
        focus_apply();
        return true;
    }
    return nc_ui_page_back();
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
    out->theme = s_theme_id;
    out->theme_mode = s_theme_dark ? "dark" : "light";
    if (s_font_zh != NULL) {
        out->font_zh = s_font_zh_fat ? "fat" : "embed";
        out->font_icon = s_font_icon_fat ? "fat" : "embed";
        out->font_zh_s = s_font_zh_s_fat ? "fat" : "embed";
    } else {
        out->font_zh = "?";
        out->font_icon = "?";
        out->font_zh_s = "?";
    }
    out->selftest_pages = s_selftest_pages;
    out->selftest_fails = s_selftest_fails;
    out->selftest_left = (uint32_t)((s_selftest_left > 0) ? s_selftest_left : 0);
    out->selftest_themes = s_selftest_themes;
    out->selftest_fonts = s_selftest_fonts;
    out->selftest_theme_left = (uint32_t)((s_theme_soak_left > 0) ? s_theme_soak_left : 0);
    out->selftest_font_left = (uint32_t)((s_font_soak_left > 0) ? s_font_soak_left : 0);
    out->selftest_inputs = s_selftest_inputs;
    out->selftest_input_fails = s_selftest_input_fails;
    out->selftest_input_left = (uint32_t)((s_input_soak_left > 0) ? s_input_soak_left : 0);
    out->selftest_sliders = s_selftest_sliders;
    out->selftest_slider_fails = s_selftest_slider_fails;
    out->selftest_slider_left = (uint32_t)((s_slider_soak_left > 0) ? s_slider_soak_left : 0);
    out->pages = nc_ui_page_count();
    out->history = s_history_n;
    if (s_cp_active) {
        out->focus = s_cp_section;
        out->editing = (s_cp_edit != 0);
        out->focus_id = (s_cp_section == 0) ? "mode_card" : "bright_card";
    } else {
        out->focus = s_nav_focus;
        out->editing = (s_edit_obj != NULL || s_flow_edit_code != 0);
        out->focus_id = (s_nav_focus >= 0 && s_nav_focus < s_nnav)
                        ? find_widget_id(s_nav[s_nav_focus]) : "";
    }
    out->reloads = s_reloads;
    out->errors = s_errors;
    out->loads = s_loads;
}
