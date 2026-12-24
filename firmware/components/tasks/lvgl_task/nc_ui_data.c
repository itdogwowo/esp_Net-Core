// nc_ui_data.c — UI binding keys ＋ 具名 actions（設計↔C 的資料/行為契約）。
//
// 原則：
//   · JSON spec 只可以引用名，冇程式碼 → 熱載入安全；
//   · 缺 key／缺 action 一律大聲報錯（載入 spec 時就拒絕），唔准靜默；
//   · 所有值開機讀一次（network.json）或即時衍生（heap/uptime/MAC）；
//     `wifi.toggle` 只係示範 action（本 project 冇編 Wi-Fi）：改 runtime override，
//     status／UI 睇得到，log 講清楚。
#include "nc_ui_data.h"
#include "nc_mode_catalog.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nc_cfg.h"
#include "nc4_espnow.h"
#include "nc_ui_pages_gen.h"
#include "nc_ui_registry.h"
#include "nc_clock.h"
#include "nc_display_settings.h"
#include "nc_tft.h"
#include "nc_ui_spec.h"
#include "nc_media.h"

// Control panel 的「亮度」係燈效亮度（控制外部燈），唔係螢幕背光：
// 兩者係唔同嘅嘢，螢幕背光走 brightness.set／disp.brightness（0..100）。
// 產品冇 pixel 引擎時 weak → NULL，只 log 警告，唔會令 UI 動作爆。
__attribute__((weak)) void nc_px_engine_set_gain(uint8_t gain);
static uint8_t s_pixel_bright = 20;    // 0..31（CP 面板刻度；20/31 ≈ 65%）

static const char *TAG = "ui_data";

#define NC_UI_NET_STR_MAX 40

static bool     s_init;
static int      s_wifi_enable;          // network.json wifi.enable
static bool     s_wifi_override;        // action 改過
static char     s_wifi_ssid[NC_UI_NET_STR_MAX];
static char     s_hostname[NC_UI_NET_STR_MAX];
static uint32_t s_events;

// ui.pages 的排序表（定義喺下面 items provider 區）。key_str 要答
// "ui.pages.count"，所以喺前面先做 tentative definition＋forward declaration。
static void page_order_build(void);
static int  s_page_order_n;             // 真正定義（-1）喺下面

// ───────────────────────── network.json（唔經 typed cfg：network 未型別化）──
static void load_network_json(void)
{
    s_wifi_enable = 0;
    snprintf(s_wifi_ssid, sizeof(s_wifi_ssid), "—");
    snprintf(s_hostname, sizeof(s_hostname), "—");

    FILE *f = fopen("/data/config/network.json", "rb");
    if (f == NULL) {
        ESP_LOGW(TAG, "冇 /data/config/network.json → Wi-Fi／hostname 用預設");
        return;
    }
    char buf[4096];
    const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    cJSON *root = cJSON_Parse(buf);
    if (root == NULL) {
        ESP_LOGW(TAG, "network.json 不是合法 JSON → 用預設");
        return;
    }
    const cJSON *wifi = cJSON_GetObjectItemCaseSensitive(root, "wifi");
    if (cJSON_IsObject(wifi)) {
        const cJSON *en = cJSON_GetObjectItemCaseSensitive(wifi, "enable");
        if (cJSON_IsNumber(en)) {
            s_wifi_enable = en->valueint ? 1 : 0;
        }
        const cJSON *ssid = cJSON_GetObjectItemCaseSensitive(wifi, "ssid");
        if (cJSON_IsString(ssid) && ssid->valuestring[0] != '\0') {
            snprintf(s_wifi_ssid, sizeof(s_wifi_ssid), "%s", ssid->valuestring);
        }
    }
    const cJSON *hn = cJSON_GetObjectItemCaseSensitive(root, "hostname");
    if (cJSON_IsString(hn) && hn->valuestring[0] != '\0') {
        snprintf(s_hostname, sizeof(s_hostname), "%s", hn->valuestring);
    }
    cJSON_Delete(root);
}

// ───────────────────────── 具名 data key ─────────────────────────
static bool key_str(const char *key, char *out, size_t cap)
{
    if (key == NULL || out == NULL || cap == 0) {
        return false;
    }
    const esp_app_desc_t *app = esp_app_get_description();

    if (strcmp(key, "sys.fw") == 0) {
        snprintf(out, cap, "%s", app ? app->version : "?");
        return true;
    }
    if (strcmp(key, "sys.idf") == 0) {
        snprintf(out, cap, "%s", esp_get_idf_version());
        return true;
    }
    if (strcmp(key, "sys.heap") == 0) {
        snprintf(out, cap, "%u", (unsigned)esp_get_free_heap_size());
        return true;
    }
    if (strcmp(key, "sys.uptime") == 0) {
        snprintf(out, cap, "%u", (unsigned)(esp_timer_get_time() / 1000000));
        return true;
    }
    if (strcmp(key, "sys.frame_ms") == 0) {
        const nc_system_cfg_t *sys = nc_cfg_system();
        snprintf(out, cap, "%u", sys ? (unsigned)sys->frame_interval_ms : 0u);
        return true;
    }
    if (strcmp(key, "dev.id") == 0) {
        const nc_system_cfg_t *sys = nc_cfg_system();
        const char *cid = (sys != NULL && sys->cid[0] != '\0') ? sys->cid : "?";
        snprintf(out, cap, "0x%s", cid);
        return true;
    }
    if (strcmp(key, "dev.mac") == 0) {
        uint8_t mac[6] = {0};
        if (esp_read_mac(mac, ESP_MAC_BASE) != ESP_OK) {
            snprintf(out, cap, "—");
            return true;
        }
        snprintf(out, cap, "%02X:%02X:%02X:%02X:%02X:%02X",
                 mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        return true;
    }
    if (strcmp(key, "net.wifi.enable") == 0) {
        const int v = s_wifi_override ? s_wifi_enable : s_wifi_enable;
        snprintf(out, cap, "%d", v);
        return true;
    }
    if (strcmp(key, "net.wifi.ssid") == 0) {
        snprintf(out, cap, "%s", s_wifi_ssid);
        return true;
    }
    if (strcmp(key, "net.hostname") == 0) {
        snprintf(out, cap, "%s", s_hostname);
        return true;
    }
    if (strcmp(key, "ui.page") == 0) {
        snprintf(out, cap, "%s", nc_ui_page_current());
        return true;
    }
    if (strcmp(key, "ui.pages.count") == 0) {
        page_order_build();
        snprintf(out, cap, "%d", s_page_order_n);
        return true;
    }
    if (strcmp(key, "ui.categories.count") == 0) {
        nc_ui_reg_cat_t cats[NC_UI_CAT_MAX];
        snprintf(out, cap, "%d", nc_ui_registry_categories(cats, NC_UI_CAT_MAX));
        return true;
    }
    if (strcmp(key, "ui.category.title") == 0) {
        snprintf(out, cap, "%s", nc_ui_registry_category_title(nc_ui_registry_get_category()));
        return true;
    }
    if (strcmp(key, "disp.brightness") == 0) {
        snprintf(out, cap, "%u", (unsigned)nc_display_brightness_get());
        return true;
    }
    if (strcmp(key, "pixel.brightness") == 0) {
        snprintf(out, cap, "%u", (unsigned)s_pixel_bright);
        return true;
    }
    if (strcmp(key, "node.master") == 0) {
        uint16_t master = 0xFFFF;
        nvs_handle_t h;
        if (nvs_open("node", NVS_READONLY, &h) == ESP_OK) {
            (void)nvs_get_u16(h, "master_cid", &master);
            nvs_close(h);
        }
        if (master == 0xFFFF || master == 0) {
            snprintf(out, cap, "—");
        } else {
            snprintf(out, cap, "0x%04X", (unsigned)master);
        }
        return true;
    }
    const nc_system_cfg_t *sys = nc_cfg_system();
    if (strcmp(key, "net.links") == 0) {
        snprintf(out, cap, "%u", sys ? (unsigned)sys->n_links : 0u);
        return true;
    }
    // 本 project（Control-Panel-F 正式項目）未編 pixel／ESP-NOW／PCA9685 子系統；
    // 頁面可以老實顯示「未啟用」，唔會造假數據。
    if (strcmp(key, "remote.available") == 0) {
        snprintf(out, cap, "%d", nc4_espnow_ready() ? 1 : 0);
        return true;
    }
    if (strcmp(key, "now.available") == 0) {
        // ESP-NOW 設定頁：module 起咗就有真狀態（enabled/channel/peers）可讀。
        snprintf(out, cap, "%d", nc4_espnow_ready() ? 1 : 0);
        return true;
    }
    if (strcmp(key, "pixel.available") == 0 || strcmp(key, "pca.available") == 0) {
        snprintf(out, cap, "0");
        return true;
    }
    return false;
}

bool nc_ui_key_str(const char *key, char *out, size_t cap)
{
    return key_str(key, out, cap);
}

bool nc_ui_key_u32(const char *key, uint32_t *out)
{
    char buf[24];
    if (!key_str(key, buf, sizeof(buf))) {
        return false;
    }
    *out = (uint32_t)strtoul(buf, NULL, 10);
    return true;
}

bool nc_ui_key_bool(const char *key, bool *out)
{
    if (strcmp(key, "net.wifi.enable") == 0) {
        *out = (s_wifi_override ? s_wifi_enable : s_wifi_enable) != 0;
        return true;
    }
    char buf[24];
    if (!key_str(key, buf, sizeof(buf))) {
        return false;
    }
    *out = (strcmp(buf, "0") != 0 && strcmp(buf, "false") != 0);
    return true;
}

static const char *const k_keys[] = {
    "sys.fw", "sys.idf", "sys.heap", "sys.uptime", "sys.frame_ms",
    "dev.id", "dev.mac",
    "net.wifi.enable", "net.wifi.ssid", "net.hostname", "net.links", "node.master",
    "ui.page", "ui.pages.count", "ui.categories.count", "ui.category.title", "disp.brightness",
    "pixel.brightness",
    "pixel.available", "now.available", "pca.available", "remote.available",
};

bool nc_ui_key_known(const char *key)
{
    for (size_t i = 0; i < sizeof(k_keys) / sizeof(k_keys[0]); i++) {
        if (strcmp(key, k_keys[i]) == 0) {
            return true;
        }
    }
    return false;
}

// ───────────────────────── items providers ─────────────────────────
// ui.pages／ui.categories：由 runtime registry（embedded＋FAT）生成。
// filter = category 頁目前 category；empty = 全部。
#define NC_UI_MAX_ITEMS NC_UI_REG_MAX
static int s_page_order[NC_UI_MAX_ITEMS];
static int s_page_order_n = -1;
static uint32_t s_page_gen_seen = UINT32_MAX;
static char s_page_filter_seen[NC_UI_REG_ID_MAX];

static void page_order_build(void)
{
    nc_ui_registry_init();
    const char *filter = nc_ui_registry_get_category();
    const uint32_t gen = nc_ui_registry_gen();
    if (s_page_order_n >= 0 && gen == s_page_gen_seen &&
        strcmp(filter, s_page_filter_seen) == 0) {
        return;
    }
    snprintf(s_page_filter_seen, sizeof(s_page_filter_seen), "%s", filter);
    s_page_gen_seen = gen;
    int cnt = 0;
    const int rn = nc_ui_registry_count();
    for (int i = 0; i < rn; i++) {
        const nc_ui_reg_entry_t *e = nc_ui_registry_at(i);
        if (!nc_ui_registry_visible(e)) {
            continue;
        }
        if (filter[0] != '\0' && strcmp(e->category, filter) != 0) {
            continue;
        }
        s_page_order[cnt++] = i;
    }
    for (int i = 1; i < cnt; i++) {
        const int key = s_page_order[i];
        const nc_ui_reg_entry_t *ke = nc_ui_registry_at(key);
        int j = i - 1;
        while (j >= 0) {
            const nc_ui_reg_entry_t *je = nc_ui_registry_at(s_page_order[j]);
            if (je == NULL || ke == NULL || je->order <= ke->order) {
                break;
            }
            s_page_order[j + 1] = s_page_order[j];
            j--;
        }
        s_page_order[j + 1] = key;
    }
    s_page_order_n = cnt;
}

// pixel.modes 由模式目錄（NCMODES）讀：local 掃描／remote 查詢都寫同一本。
// 舊版係寫死 solid/breath/wave/rainbow/zone，同板上的 /pixel/modes 無關。

// player.media provider（2026-12-24）：media library 的 scan 結果（SD＋Flash）。
// 同 nc_media 一樣嘅兩個 root；cache 一次，`player.media_rescan` action 可清 cache。
static nc_media_list_t *s_media_list;
static bool s_media_scanned;

static void media_scan_ensure(void)
{
    if (s_media_scanned) {
        return;
    }
    s_media_scanned = true;
    s_media_list = heap_caps_malloc(sizeof(*s_media_list),
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s_media_list == NULL) {
        s_media_list = malloc(sizeof(*s_media_list));
    }
    if (s_media_list == NULL) {
        ESP_LOGE(TAG, "player.media：no memory for media list");
        return;
    }
    static const char *const roots[] = { "/sd/media", "/data/media" };
    static const uint8_t srcs[] = { 0, 1 };
    if (nc_media_scan_roots(roots, srcs, 2, s_media_list) != 0) {
        ESP_LOGW(TAG, "player.media：scan failed");
        heap_caps_free(s_media_list);
        s_media_list = NULL;
    }
}

static void act_player_media_rescan(const char *arg)
{
    (void)arg;
    if (s_media_list != NULL) {
        heap_caps_free(s_media_list);
        s_media_list = NULL;
    }
    s_media_scanned = false;
    media_scan_ensure();
    nc_ui_request_reload();
    s_events++;
    ESP_LOGI(TAG, "action player.media_rescan → %d items",
             s_media_list ? s_media_list->count : 0);
}

// player_task exists only in display builds with level>=-1（CP-F）。
// Weak ref so lvgl_task can still link without player_task.
__attribute__((weak)) int nc_player_play_uri(const char *uri, int mode);

static void act_player_play(const char *arg)
{
    media_scan_ensure();
    const int i = (arg != NULL) ? atoi(arg) : -1;
    if (s_media_list == NULL || i < 0 || i >= s_media_list->count) {
        ESP_LOGE(TAG, "action player.play：bad index %s", arg ? arg : "(null)");
        return;
    }
    if (nc_player_play_uri == NULL) {
        ESP_LOGE(TAG, "action player.play：player_task 未 build 入呢個 image");
        return;
    }
    const char *uri = s_media_list->items[i].uri;
    const int e = nc_player_play_uri(uri, 1);   // NC_PLAYER_MODE_FULLSCREEN=1
    s_events++;
    ESP_LOGI(TAG, "action player.play[%d] %s → %d", i, uri, e);
}

static bool items_known(const char *key)
{
    return key != NULL && (strcmp(key, "ui.pages") == 0 ||
                           strcmp(key, "ui.categories") == 0 || strcmp(key, "pixel.modes") == 0 ||
                           strcmp(key, "nc4.links") == 0 || strcmp(key, "nc4.routes") == 0 ||
                           strcmp(key, "player.media") == 0);
}

bool nc_ui_items_known(const char *key)
{
    return items_known(key);
}

int nc_ui_items_count(const char *key)
{
    if (!items_known(key)) {
        return -1;
    }
    if (strcmp(key, "ui.pages") == 0) {
        page_order_build();
        return s_page_order_n;
    }
    if (strcmp(key, "ui.categories") == 0) {
        nc_ui_reg_cat_t cats[NC_UI_CAT_MAX];
        return nc_ui_registry_categories(cats, NC_UI_CAT_MAX);
    }
    if (strcmp(key, "nc4.links") == 0) {
        const nc_system_cfg_t *sys = nc_cfg_system();
        return sys ? (int)sys->n_links : 0;
    }
    if (strcmp(key, "nc4.routes") == 0) {
        const nc_system_cfg_t *sys = nc_cfg_system();
        return sys ? (int)sys->n_routes : 0;
    }
    if (strcmp(key, "player.media") == 0) {
        media_scan_ensure();
        return s_media_list ? s_media_list->count : 0;
    }
    return (int)nc_mode_catalog_count();
}

bool nc_ui_items_get(const char *key, int idx, nc_ui_item_t *out)
{
    if (out == NULL || idx < 0) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    if (strcmp(key, "ui.pages") == 0) {
        page_order_build();
        if (idx >= s_page_order_n) {
            return false;
        }
        const nc_ui_reg_entry_t *e = nc_ui_registry_at(s_page_order[idx]);
        if (e == NULL) {
            return false;
        }
        snprintf(out->id, sizeof(out->id), "%.*s", (int)sizeof(out->id) - 1, e->id);
        snprintf(out->title, sizeof(out->title), "%.*s", (int)sizeof(out->title) - 1, e->title);
        snprintf(out->desc, sizeof(out->desc), "%.*s", (int)sizeof(out->desc) - 1, e->desc);
        snprintf(out->icon, sizeof(out->icon), "%.*s", (int)sizeof(out->icon) - 1, e->icon);
        snprintf(out->accent, sizeof(out->accent), "%.*s", (int)sizeof(out->accent) - 1, e->accent);
        return true;
    }
    if (strcmp(key, "ui.categories") == 0) {
        nc_ui_reg_cat_t cats[NC_UI_CAT_MAX];
        const int n = nc_ui_registry_categories(cats, NC_UI_CAT_MAX);
        if (idx >= n) {
            return false;
        }
        snprintf(out->id, sizeof(out->id), "%.*s", (int)sizeof(out->id) - 1, cats[idx].id);
        snprintf(out->title, sizeof(out->title), "%.*s", (int)sizeof(out->title) - 1, cats[idx].title);
        snprintf(out->desc, sizeof(out->desc), "%d 頁", cats[idx].count);
        snprintf(out->icon, sizeof(out->icon), "%.*s", (int)sizeof(out->icon) - 1, cats[idx].icon);
        return true;
    }
    if (strcmp(key, "nc4.links") == 0) {
        const nc_system_cfg_t *sys = nc_cfg_system();
        if (sys == NULL || idx >= (int)sys->n_links) {
            return false;
        }
        const nc_link_cfg_t *l = &sys->links[idx];
        snprintf(out->id, sizeof(out->id), "%s", l->name[0] ? l->name : "link");
        snprintf(out->title, sizeof(out->title), "%s", l->name[0] ? l->name : "(unnamed)");
        snprintf(out->desc, sizeof(out->desc), "%s · %s%u%s",
                 nc_cfg_kind_name(l->kind), l->enable ? "on" : "off",
                 (unsigned)l->index, l->managed ? " · managed" : "");
        snprintf(out->icon, sizeof(out->icon), "activity");
        return true;
    }
    if (strcmp(key, "nc4.routes") == 0) {
        const nc_system_cfg_t *sys = nc_cfg_system();
        if (sys == NULL || idx >= (int)sys->n_routes) {
            return false;
        }
        const nc_route_cfg_t *r = &sys->routes[idx];
        snprintf(out->id, sizeof(out->id), "route_%d", idx);
        snprintf(out->title, sizeof(out->title), "%s", r->in);
        char dst[NC_UI_ITEM_STR_MAX] = "";
        for (int i = 0; i < (int)r->n_out && i < 3; i++) {
            const size_t used = strlen(dst);
            if (used + 2 >= sizeof(dst)) {
                break;
            }
            snprintf(dst + used, sizeof(dst) - used, "%s%s", i ? "," : "", r->out[i]);
        }
        snprintf(out->desc, sizeof(out->desc), "→ %s", dst[0] ? dst : "(sink)");
        snprintf(out->icon, sizeof(out->icon), "activity");
        return true;
    }
    if (strcmp(key, "player.media") == 0) {
        media_scan_ensure();
        if (s_media_list == NULL || idx >= s_media_list->count) {
            return false;
        }
        const nc_media_entry_t *e = &s_media_list->items[idx];
        snprintf(out->id, sizeof(out->id), "%d", idx);   // arg 用 index（唔用長 URI）
        snprintf(out->title, sizeof(out->title), "%.*s",
                 (int)sizeof(out->title) - 1, e->name);
        const char *kk = (e->kind == NC_MEDIA_KIND_AVI_MJPEG) ? "AVI"
                       : (e->kind == NC_MEDIA_KIND_JPEG_SEQ) ? "JPG" : "RAW";
        snprintf(out->desc, sizeof(out->desc), "%s %ux%u", kk,
                 (unsigned)e->w, (unsigned)e->h);
        snprintf(out->icon, sizeof(out->icon), "play");
        snprintf(out->accent, sizeof(out->accent), "0x42C2FF");
        return true;
    }
    if (strcmp(key, "pixel.modes") == 0) {
        const nc_mode_ent_t *e = nc_mode_catalog_at((uint32_t)idx);
        if (e == NULL) {
            return false;
        }
        snprintf(out->id, sizeof(out->id), "%04X", (unsigned)e->id);
        snprintf(out->title, sizeof(out->title), "%.*s",
                 (int)(sizeof(out->title) - 1), e->name);
        snprintf(out->icon, sizeof(out->icon), "lightbulb");
        return true;
    }
    return false;
}

// ───────────────────────── 具名 action ─────────────────────────
typedef struct {
    const char *name;
    void (*fn)(const char *arg);
} ui_action_t;

static void act_wifi_toggle(const char *arg)
{
    (void)arg;
    s_wifi_override = true;
    s_wifi_enable = s_wifi_enable ? 0 : 1;
    s_events++;
    nc_ui_flow_wifi_sync();
    ESP_LOGI(TAG, "action wifi.toggle → %d（示範；本 project 冇編 Wi-Fi，只改 UI 值）",
             s_wifi_enable);
}

static void act_ui_reload(const char *arg)
{
    (void)arg;
    nc_ui_request_reload();
    s_events++;
    ESP_LOGI(TAG, "action ui.reload：下一個 tick 重載當前 page");
}

static void act_category_enter(const char *arg)
{
    if (arg == NULL || arg[0] == '\0') {
        ESP_LOGW(TAG, "category.enter：冇 category id");
        return;
    }
    nc_ui_registry_set_category(arg);
    if (!nc_ui_page_enter("category")) {
        ESP_LOGE(TAG, "category.enter：載入 category 頁失敗（%s）", arg);
        nc_ui_registry_set_category("");
        return;
    }
    s_events++;
    ESP_LOGI(TAG, "action category.enter → %s", arg);
}

static void act_timer_test(const char *arg)
{
    const long ms = (arg != NULL && arg[0] != '\0') ? strtol(arg, NULL, 10) : 1000;
    const uint64_t due = nc_clock_now_us() + (uint64_t)(ms > 0 ? ms : 1000) * 1000u;
    const int id = nc_timer_add(due, 0, false, 0xA5);
    s_events++;
    ESP_LOGI(TAG, "action timer.test：id=%d、due=+%ld ms、now=%llu us",
             id, ms, (unsigned long long)nc_clock_now_us());
}

static void act_page_enter(const char *arg)
{
    s_events++;
    if (arg == NULL || arg[0] == '\0') {
        ESP_LOGE(TAG, "action page.enter：spec 要寫 arg（page id）");
        return;
    }
    if (!nc_ui_page_enter(arg)) {
        ESP_LOGE(TAG, "action page.enter %s 失敗", arg);
    }
}

static void act_brightness_set(const char *arg)
{
    s_events++;
    if (arg == NULL || arg[0] == '\0') {
        ESP_LOGE(TAG, "action brightness.set：冇值");
        return;
    }
    char *end = NULL;
    const long v = strtol(arg, &end, 10);
    if (end == arg || v < 0 || v > 100) {
        ESP_LOGE(TAG, "action brightness.set：arg=%s 唔係 0..100", arg);
        return;
    }
    // soak 期間用 volatile（唔寫 NVS），避免測試磨 flash
    const esp_err_t e = nc_display_brightness_apply((uint8_t)v, !nc_ui_soak_active());
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "brightness.set %ld 失敗：%s", v, esp_err_to_name(e));
        return;
    }
    ESP_LOGI(TAG, "action brightness.set → %ld%%（PWM=%d）", v,
             nc_tft_pwm_backlight() ? 1 : 0);
}

// 燈效亮度（0..31，CP 面板刻度）→ pixel gain 0..255。
// 同 brightness.set 分開：呢個只影響輸出燈（外部），唔會動到螢幕背光。
static void act_pixel_brightness_set(const char *arg)
{
    s_events++;
    if (arg == NULL || arg[0] == '\0') {
        ESP_LOGE(TAG, "action pixel.brightness.set：冇值");
        return;
    }
    char *end = NULL;
    const long v = strtol(arg, &end, 10);
    if (end == arg || v < 0 || v > 31) {
        ESP_LOGE(TAG, "action pixel.brightness.set：arg=%s 唔係 0..31", arg);
        return;
    }
    s_pixel_bright = (uint8_t)v;
    const long pct = (v * 100 + 15) / 31;
    if (nc_px_engine_set_gain != NULL) {
        const uint8_t gain = (uint8_t)((pct * 255 + 50) / 100);
        nc_px_engine_set_gain(gain);
        ESP_LOGI(TAG, "action pixel.brightness.set → %ld/31（%ld%%，pixel gain %u）",
                 v, pct, (unsigned)gain);
    } else {
        ESP_LOGW(TAG, "action pixel.brightness.set → %ld/31（本 build 冇 pixel engine）",
                 v);
    }
}

static void act_test_themes(const char *arg)
{
    s_events++;
    int n = (arg != NULL) ? atoi(arg) : 10;
    if (n <= 0) {
        n = 10;
    }
    nc_ui_theme_soak_start(n);
    ESP_LOGI(TAG, "action test.themes %d → 已排程（非阻塞）", n);
}

static void act_test_fonts(const char *arg)
{
    s_events++;
    int n = (arg != NULL) ? atoi(arg) : 5;
    if (n <= 0) {
        n = 5;
    }
    nc_ui_font_soak_start(n);
    ESP_LOGI(TAG, "action test.fonts %d → 已排程（非阻塞）", n);
}

static void act_test_slider(const char *arg)
{
    s_events++;
    int n = (arg != NULL) ? atoi(arg) : 10;
    if (n <= 0) {
        n = 10;
    }
    nc_ui_slider_soak_start(n);
    ESP_LOGI(TAG, "action test.slider %d → 已排程（非阻塞、volatile）", n);
}

static void act_test_osd(const char *arg)
{
    s_events++;
    int n = (arg != NULL) ? atoi(arg) : 10;
    if (n <= 0) {
        n = 10;
    }
    nc_display_osd_soak_start(n);
    ESP_LOGI(TAG, "action test.osd %d → 已排程（非阻塞、volatile）", n);
}

static void act_test_input(const char *arg)
{
    s_events++;
    int n = (arg != NULL) ? atoi(arg) : 10;
    if (n <= 0) {
        n = 10;
    }
    nc_ui_input_soak_start(n);
    ESP_LOGI(TAG, "action test.input %d → 已排程（非阻塞）", n);
}

static void act_test_pages(const char *arg)
{
    s_events++;
    int cycles = (arg != NULL) ? atoi(arg) : 10;
    if (cycles <= 0) {
        cycles = 10;
    }
    nc_ui_selftest_start(cycles);
    ESP_LOGI(TAG, "action test.pages %d → 已排程（非阻塞）", cycles);
}

static void act_theme_toggle(const char *arg)
{
    (void)arg;
    s_events++;
    (void)nc_ui_theme_toggle();
}

static void act_theme_set(const char *arg)
{
    s_events++;
    if (arg == NULL || !nc_ui_theme_set(arg)) {
        ESP_LOGE(TAG, "action theme.set：arg 要 light／dark");
    }
}

static void act_osd_toggle(const char *arg)
{
    (void)arg;
    s_events++;
    const bool on = nc_display_osd_toggle();
    ESP_LOGI(TAG, "action osd.toggle → %s", on ? "ON" : "OFF");
}

static void act_ui_rotate(const char *arg)
{
    s_events++;
    const int delta = (arg != NULL) ? atoi(arg) : 1;
    nc_ui_adjust(delta);
}

static void act_ui_confirm(const char *arg)
{
    (void)arg;
    s_events++;
    nc_ui_confirm();
}

static void act_ui_back(const char *arg)
{
    (void)arg;
    s_events++;
    (void)nc_ui_exit();
}

static void act_page_home(const char *arg)
{
    (void)arg;
    s_events++;
    if (!nc_ui_home()) {
        ESP_LOGE(TAG, "action page.home 失敗");
    }
}

static void act_page_back(const char *arg)
{
    (void)arg;
    s_events++;
    if (!nc_ui_page_back()) {
        ESP_LOGI(TAG, "action page.back：已經係 root page");
    }
}

static void act_flow_now_toggle_enable(const char *arg)
{
    if (!nc_ui_flow_action("now.toggle_enable", arg)) {
        ESP_LOGW(TAG, "action now.toggle_enable：UI flow 未接（介面保留）");
    }
}

static void act_flow_now_channel_step(const char *arg)
{
    if (!nc_ui_flow_action("now.channel_step", arg)) {
        ESP_LOGW(TAG, "action now.channel_step：UI flow 未接（介面保留）");
    }
}

static void act_flow_now_toggle_encrypt(const char *arg)
{
    if (!nc_ui_flow_action("now.toggle_encrypt", arg)) {
        ESP_LOGW(TAG, "action now.toggle_encrypt：UI flow 未接（介面保留）");
    }
}

static void act_flow_now_pick_opt(const char *arg)
{
    if (!nc_ui_flow_action("now.pick_opt", arg)) {
        ESP_LOGW(TAG, "action now.pick_opt：UI flow 未接（介面保留）");
    }
}

static void act_flow_now_select_ff(const char *arg)
{
    if (!nc_ui_flow_action("now.select_ff", arg)) {
        ESP_LOGW(TAG, "action now.select_ff：UI flow 未接（介面保留）");
    }
}

static void act_flow_now_scan(const char *arg)
{
    if (!nc_ui_flow_action("now.scan", arg)) {
        ESP_LOGW(TAG, "action now.scan：UI flow 未接（介面保留）");
    }
}

static void act_flow_now_add(const char *arg)
{
    if (!nc_ui_flow_action("now.add", arg)) {
        ESP_LOGW(TAG, "action now.add：UI flow 未接（介面保留）");
    }
}

static void act_flow_now_remove(const char *arg)
{
    if (!nc_ui_flow_action("now.remove", arg)) {
        ESP_LOGW(TAG, "action now.remove：UI flow 未接（介面保留）");
    }
}

static void act_flow_now_apply(const char *arg)
{
    if (!nc_ui_flow_action("now.apply", arg)) {
        ESP_LOGW(TAG, "action now.apply：UI flow 未接（介面保留）");
    }
}

static void act_flow_now_clear(const char *arg)
{
    if (!nc_ui_flow_action("now.clear", arg)) {
        ESP_LOGW(TAG, "action now.clear：UI flow 未接（介面保留）");
    }
}

static void act_flow_remote_pick(const char *arg)
{
    if (!nc_ui_flow_action("remote.pick", arg)) {
        ESP_LOGW(TAG, "action remote.pick：UI flow 未接（介面保留）");
    }
}

static void act_flow_remote_scan(const char *arg)
{
    if (!nc_ui_flow_action("remote.scan", arg)) {
        ESP_LOGW(TAG, "action remote.scan：UI flow 未接（介面保留）");
    }
}

static void act_flow_remote_bind(const char *arg)
{
    if (!nc_ui_flow_action("remote.bind", arg)) {
        ESP_LOGW(TAG, "action remote.bind：UI flow 未接（介面保留）");
    }
}

static void act_flow_remote_unbind(const char *arg)
{
    if (!nc_ui_flow_action("remote.unbind", arg)) {
        ESP_LOGW(TAG, "action remote.unbind：UI flow 未接（介面保留）");
    }
}

static void act_flow_remote_fetch_list(const char *arg)
{
    if (!nc_ui_flow_action("remote.fetch_list", arg)) {
        ESP_LOGW(TAG, "action remote.fetch_list：UI flow 未接（介面保留）");
    }
}

static void act_flow_remote_fetch_details(const char *arg)
{
    if (!nc_ui_flow_action("remote.fetch_details", arg)) {
        ESP_LOGW(TAG, "action remote.fetch_details：UI flow 未接（介面保留）");
    }
}

static void act_flow_pca_pick(const char *arg)
{
    if (!nc_ui_flow_action("pca.pick", arg)) {
        ESP_LOGW(TAG, "action pca.pick：UI flow 未接（介面保留）");
    }
}

static void act_flow_pca_scan(const char *arg)
{
    if (!nc_ui_flow_action("pca.scan", arg)) {
        ESP_LOGW(TAG, "action pca.scan：UI flow 未接（介面保留）");
    }
}

static void act_flow_lab_commit(const char *arg)
{
    if (!nc_ui_flow_action("lab.commit", arg)) {
        ESP_LOGW(TAG, "action lab.commit：UI flow 未接（介面保留）");
    }
}

static const ui_action_t k_actions[] = {
    { "wifi.toggle", act_wifi_toggle },
    { "ui.reload",   act_ui_reload },
    { "category.enter", act_category_enter },
    { "timer.test", act_timer_test },
    { "page.enter",  act_page_enter },
    { "page.back",   act_page_back },
    { "page.home",   act_page_home },
    { "test.pages",   act_test_pages },
    { "test.themes",  act_test_themes },
    { "test.fonts",   act_test_fonts },
    { "test.input",   act_test_input },
    { "test.osd",     act_test_osd },
    { "test.slider",  act_test_slider },
    { "theme.toggle", act_theme_toggle },
    { "theme.set",    act_theme_set },
    { "osd.toggle",  act_osd_toggle },
    { "ui.rotate",   act_ui_rotate },
    { "ui.confirm",  act_ui_confirm },
    { "ui.back",     act_ui_back },
    { "brightness.set", act_brightness_set },
    { "pixel.brightness.set", act_pixel_brightness_set },
    { "now.toggle_enable", act_flow_now_toggle_enable },
    { "now.channel_step", act_flow_now_channel_step },
    { "now.toggle_encrypt", act_flow_now_toggle_encrypt },
    { "now.pick_opt", act_flow_now_pick_opt },
    { "now.select_ff", act_flow_now_select_ff },
    { "now.scan", act_flow_now_scan },
    { "now.add", act_flow_now_add },
    { "now.remove", act_flow_now_remove },
    { "now.apply", act_flow_now_apply },
    { "now.clear", act_flow_now_clear },
    { "remote.pick", act_flow_remote_pick },
    { "remote.scan", act_flow_remote_scan },
    { "remote.bind", act_flow_remote_bind },
    { "remote.unbind", act_flow_remote_unbind },
    { "remote.fetch_list", act_flow_remote_fetch_list },
    { "remote.fetch_details", act_flow_remote_fetch_details },
    { "pca.pick", act_flow_pca_pick },
    { "pca.scan", act_flow_pca_scan },
    { "lab.commit", act_flow_lab_commit },
    { "player.play", act_player_play },
    { "player.media_rescan", act_player_media_rescan },
};

int nc_ui_action_find(const char *name)
{
    if (name == NULL) {
        return -1;
    }
    for (int i = 0; i < (int)(sizeof(k_actions) / sizeof(k_actions[0])); i++) {
        if (strcmp(k_actions[i].name, name) == 0) {
            return i;
        }
    }
    return -1;
}

void nc_ui_action_call(int idx, const char *arg)
{
    if (idx < 0 || idx >= (int)(sizeof(k_actions) / sizeof(k_actions[0]))) {
        return;
    }
    k_actions[idx].fn(arg);
}

const char *nc_ui_action_name(int idx)
{
    if (idx < 0 || idx >= (int)(sizeof(k_actions) / sizeof(k_actions[0]))) {
        return NULL;
    }
    return k_actions[idx].name;
}

int nc_ui_action_count(void)
{
    return (int)(sizeof(k_actions) / sizeof(k_actions[0]));
}

uint32_t nc_ui_data_events(void)
{
    return s_events;
}

void nc_ui_data_init(void)
{
    if (s_init) {
        return;
    }
    load_network_json();
    s_init = true;
    ESP_LOGI(TAG, "ui data：wifi.en=%d ssid=%s hostname=%s；%d 個 action／%d 個 key",
             s_wifi_enable, s_wifi_ssid, s_hostname,
             (int)(sizeof(k_actions) / sizeof(k_actions[0])),
             (int)(sizeof(k_keys) / sizeof(k_keys[0])));
}
