// nc_px_layer.c — map／modes／registry 三個 JSON → struct（DATA 平面第二～四層）。
//
// 規則（同 nc_px_asset.c 一致）：
//   缺欄位         → 預設（0／false／空字串）
//   唔認識的鍵     → 跳過（向前兼容）
//   mode 的無效項  → **跳過該項**（同 mp pixel_task 的 warn + skip 一致），其餘照載
//   未知 write     → 跳過該項（唔可以靜默用錯通道）
//   名太長         → 截斷（同 asset 層）
#include "nc_px_layer.h"

#include <stdio.h>
#include <string.h>

#include "nc_px_asset.h"
#include "nc_px_json.h"
#include "nc_px_utf8.h"

// ═══════════════════════ 名字表 ═══════════════════════
static const char *const HW_NAMES[NC_PX_HW_COUNT] = {
    "none", "ws2812", "apa102", "pca9685", "pwm", "uartMotor1",
};

const char *nc_px_hw_name(uint8_t hw)
{
    return (hw < NC_PX_HW_COUNT) ? HW_NAMES[hw] : "?";
}

bool nc_px_hw_parse(const char *name, uint8_t *out)
{
    if (name == NULL || out == NULL) {
        return false;
    }
    for (uint8_t i = 0; i < NC_PX_HW_COUNT; i++) {
        if (strcmp(name, HW_NAMES[i]) == 0) {
            *out = i;
            return true;
        }
    }
    return false;
}

static const char *const WRITE_NAMES[NC_PX_WRITE_COUNT] = {
    "r", "g", "b", "w", "ww", "rgb", "rgbw", "wwww",
};

const char *nc_px_write_name(uint8_t w)
{
    return (w < NC_PX_WRITE_COUNT) ? WRITE_NAMES[w] : "?";
}

bool nc_px_write_parse(const char *name, uint8_t *out)
{
    if (name == NULL || out == NULL) {
        return false;
    }
    for (uint8_t i = 0; i < NC_PX_WRITE_COUNT; i++) {
        if (strcmp(name, WRITE_NAMES[i]) == 0) {
            *out = i;
            return true;
        }
    }
    return false;
}

// ═══════════════════════ slice ═══════════════════════
// "0:16" → 0,16,1；"16:" → 16,0(到尾),1；":" → 0,0,1；"::-1" → 0,0,-1
bool nc_px_slice_parse(const char *s, int16_t *start, int16_t *stop, int16_t *step)
{
    if (s == NULL || start == NULL || stop == NULL || step == NULL) {
        return false;
    }
    int parts = 0;
    int v[3] = { 0, 0, 0 };
    bool seen[3] = { false, false, false };
    const char *p = s;
    parts = 1;
    for (;;) {
        bool neg = false;
        if (*p == '-') {
            neg = true;
            p++;
        }
        if (*p >= '0' && *p <= '9') {
            int acc = 0;
            while (*p >= '0' && *p <= '9') {
                acc = acc * 10 + (*p - '0');
                if (acc > 32767) {
                    acc = 32767;
                }
                p++;
            }
            v[parts - 1] = neg ? -acc : acc;
            seen[parts - 1] = true;
        } else if (neg) {
            return false;
        }
        if (*p == ':') {
            p++;
            if (parts >= 3) {
                return false;
            }
            parts++;
            continue;
        }
        break;
    }
    if (*p != '\0') {
        return false;
    }
    *start = seen[0] ? (int16_t)v[0] : 0;
    *stop = seen[1] ? (int16_t)v[1] : 0;
    *step = (parts >= 3 && seen[2]) ? (int16_t)v[2] : 0;
    return true;
}

// ═══════════════════════ 小工具 ═══════════════════════
static void copy_str(char *dst, size_t cap, const char *src)
{
    if (dst == NULL || cap == 0) {
        return;
    }
    size_t n = 0;
    if (src != NULL) {
        while (src[n] != '\0' && n + 1 < cap) {
            dst[n] = src[n];
            n++;
        }
    }
    n = nc_px_utf8_trim(dst, n);
    dst[n] = '\0';
}

static bool intern_name(nc_px_js_t *j, uint32_t *out_id, const char **out_str)
{
    // ★ 唔用 str_dup（malloc）：開機掃描時內部 heap 緊張，malloc 一失敗就
    //   BAD_ID → entry 靜靜被丟（真機曾經同一份 mode 一次 16 項、一次 15 項）。
    //   名字短，用 stack buffer 就夠，解析結果同記憶體狀態無關。
    char buf[64];
    if (!nc_px_js_str(j, buf, sizeof(buf))) {
        return false;
    }
    *out_id = nc_px_name_dict_global_intern(buf, strlen(buf));
    if (out_str != NULL) {
        *out_str = nc_px_name_dict_global_str(*out_id);
    }
    return *out_id != NC_PX_NAME_DICT_BAD_ID;
}

static const char *skip_bom(const char *json, const char *end)
{
    if ((size_t)(end - json) >= 3 && (uint8_t)json[0] == 0xEF
        && (uint8_t)json[1] == 0xBB && (uint8_t)json[2] == 0xBF) {
        return json + 3;
    }
    return json;
}

// ═══════════════════════ mapping ═══════════════════════
static bool parse_sel(nc_px_js_t *j, nc_px_group_sel_t *sel)
{
    if (!nc_px_js_eat(j, '{')) {
        return false;
    }
    if (!nc_px_js_eat(j, '}')) {
        for (;;) {
            char key[24];
            if (!nc_px_js_key(j, key, sizeof(key))) {
                return false;
            }
            if (strcmp(key, "type") == 0) {
                char t[24];
                if (!nc_px_js_str(j, t, sizeof(t))) {
                    return false;
                }
                uint8_t hw = NC_PX_HW_NONE;
                (void)nc_px_hw_parse(t, &hw);
                sel->hw = hw;
            } else if (strcmp(key, "sel") == 0) {
                char sl[NC_PX_SLICE_MAX];
                if (!nc_px_js_str(j, sl, sizeof(sl))) {
                    return false;
                }
                copy_str(sel->slice, sizeof(sel->slice), sl);
            } else if (!nc_px_js_skip(j)) {
                return false;
            }
            if (nc_px_js_eat(j, ',')) {
                continue;
            }
            if (nc_px_js_eat(j, '}')) {
                break;
            }
            return false;
        }
    }
    return true;
}

// ── 容量掃描（count pass）的遞歸小幫手：只行 JSON，唔建立 struct ──
static bool count_sel_arr(nc_px_js_t *j, uint32_t *nsels)
{
    if (!nc_px_js_eat(j, '[')) {
        return false;
    }
    if (nc_px_js_eat(j, ']')) {
        return true;
    }
    for (;;) {
        if (!nc_px_js_skip(j)) {
            return false;
        }
        (*nsels)++;
        if (nc_px_js_eat(j, ',')) {
            continue;
        }
        if (nc_px_js_eat(j, ']')) {
            return true;
        }
        return false;
    }
}

static bool count_group_obj(nc_px_js_t *j, uint32_t *ngroups, uint32_t *nsels)
{
    if (!nc_px_js_eat(j, '{')) {
        return false;
    }
    if (!nc_px_js_eat(j, '}')) {
        for (;;) {
            char key[24];
            if (!nc_px_js_key(j, key, sizeof(key))) {
                return false;
            }
            if (strcmp(key, "sel") == 0) {
                if (!count_sel_arr(j, nsels)) {
                    return false;
                }
            } else if (!nc_px_js_skip(j)) {
                return false;
            }
            if (nc_px_js_eat(j, ',')) {
                continue;
            }
            if (nc_px_js_eat(j, '}')) {
                break;
            }
            return false;
        }
    }
    (*ngroups)++;
    return true;
}

// 內容 hash（FNV-1a）：快取 key 用；同一份 JSON 永遠同一個值。
static uint32_t json_hash(const char *s, size_t n)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; i++) {
        h ^= (uint8_t)s[i];
        h *= 16777619u;
    }
    return h;
}

// ── 兩步解析：先數容量，再由呼叫端配 pool ──
// 為什麼要兩步：group／sel 數目係檔案決定（可能 500 組 × 幾段），唔可以用固定陣列；
// 而嵌入式唔想 realloc，所以先數一次、一次過配足，再解析。
esp_err_t nc_px_map_count(const char *json, size_t len, uint32_t *ngroups, uint32_t *nsels)
{
    if (json == NULL || ngroups == NULL || nsels == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *ngroups = 0;
    *nsels = 0;
    const char *const end = json + len;
    const char *const start = skip_bom(json, end);
    nc_px_js_t j;
    nc_px_js_open(&j, start, (size_t)(end - start));
    if (!nc_px_js_eat(&j, '{')) {
        return ESP_ERR_INVALID_ARG;
    }
    if (nc_px_js_eat(&j, '}')) {
        return ESP_OK;                       // 空物件：0 組
    }
    for (;;) {
        char key[24];
        if (!nc_px_js_key(&j, key, sizeof(key))) {
            return ESP_ERR_INVALID_ARG;
        }
        if (strcmp(key, "groups") == 0) {
            if (!nc_px_js_eat(&j, '[')) {
                return ESP_ERR_INVALID_ARG;
            }
            if (!nc_px_js_eat(&j, ']')) {
                for (;;) {
                    if (!count_group_obj(&j, ngroups, nsels)) {
                        return ESP_ERR_INVALID_ARG;
                    }
                    // 健全性檢查：擋壞檔／離譜大細（唔係正常截斷）
                    if (*ngroups > NC_PX_GROUP_MAX || *nsels > NC_PX_GROUP_SEL_MAX) {
                        return ESP_ERR_INVALID_ARG;
                    }
                    if (nc_px_js_eat(&j, ',')) {
                        continue;
                    }
                    if (nc_px_js_eat(&j, ']')) {
                        break;
                    }
                    return ESP_ERR_INVALID_ARG;
                }
            }
        } else if (!nc_px_js_skip(&j)) {
            return ESP_ERR_INVALID_ARG;
        }
        if (nc_px_js_eat(&j, ',')) {
            continue;
        }
        if (nc_px_js_eat(&j, '}')) {
            break;
        }
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

void nc_px_map_pool_reset(nc_px_map_pool_t *pool)
{
    if (pool != NULL) {
        pool->used_group = 0;
        pool->used_sel = 0;
    }
}

// 一個 group：id／name／sel[]；sel 段直接寫入 pool（cap 不足 → NO_MEM，唔截斷）
static esp_err_t parse_group(nc_px_js_t *j, nc_px_map_pool_t *pool, nc_px_group_t *g)
{
    if (!nc_px_js_eat(j, '{')) {
        return ESP_ERR_INVALID_ARG;
    }
    if (nc_px_js_eat(j, '}')) {
        return ESP_OK;
    }
    for (;;) {
        char key[24];
        if (!nc_px_js_key(j, key, sizeof(key))) {
            return ESP_ERR_INVALID_ARG;
        }
        if (strcmp(key, "id") == 0) {
            uint32_t v = 0;
            if (nc_px_js_num(j, 65535, &v) == NC_PX_JSN_OK) {
                g->id = (uint16_t)v;
            } else if (!nc_px_js_skip(j)) {
                return ESP_ERR_INVALID_ARG;
            }
        } else if (strcmp(key, "name") == 0) {
            if (!intern_name(j, &g->name_id, &g->name)) {
                return ESP_ERR_INVALID_ARG;
            }
        } else if (strcmp(key, "sel") == 0) {
            if (!nc_px_js_eat(j, '[')) {
                return ESP_ERR_INVALID_ARG;
            }
            const uint32_t first = pool->used_sel;
            if (!nc_px_js_eat(j, ']')) {
                for (;;) {
                    if (pool->used_sel >= pool->cap_sel) {
                        return ESP_ERR_NO_MEM;
                    }
                    nc_px_group_sel_t *sel = &pool->sel[pool->used_sel];
                    if (!parse_sel(j, sel)) {
                        return ESP_ERR_INVALID_ARG;
                    }
                    pool->used_sel++;
                    if (nc_px_js_eat(j, ',')) {
                        continue;
                    }
                    if (nc_px_js_eat(j, ']')) {
                        break;
                    }
                    return ESP_ERR_INVALID_ARG;
                }
            }
            g->sel = &pool->sel[first];
            g->nsel = pool->used_sel - first;
        } else if (!nc_px_js_skip(j)) {
            return ESP_ERR_INVALID_ARG;
        }
        if (nc_px_js_eat(j, ',')) {
            continue;
        }
        if (nc_px_js_eat(j, '}')) {
            break;
        }
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

esp_err_t nc_px_map_parse(const char *json, size_t len, nc_px_map_pool_t *pool,
                          nc_px_map_t *out)
{
    if (json == NULL || pool == NULL || out == NULL ||
        pool->group == NULL || pool->sel == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    const uint32_t g0 = pool->used_group;
    const char *const end = json + len;
    const char *const start = skip_bom(json, end);
    nc_px_js_t j;
    nc_px_js_open(&j, start, (size_t)(end - start));
    if (!nc_px_js_eat(&j, '{')) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!nc_px_js_eat(&j, '}')) {
        for (;;) {
            char key[24];
            if (!nc_px_js_key(&j, key, sizeof(key))) {
                return ESP_ERR_INVALID_ARG;
            }
            if (strcmp(key, "id") == 0) {
                uint32_t v = 0;
                if (nc_px_js_num(&j, 65535, &v) == NC_PX_JSN_OK) {
                    out->id = (uint16_t)v;
                } else if (!nc_px_js_skip(&j)) {
                    return ESP_ERR_INVALID_ARG;
                }
            } else if (strcmp(key, "name") == 0) {
                if (!intern_name(&j, &out->name_id, &out->name)) {
                    return ESP_ERR_INVALID_ARG;
                }
            } else if (strcmp(key, "groups") == 0) {
                if (!nc_px_js_eat(&j, '[')) {
                    return ESP_ERR_INVALID_ARG;
                }
                if (!nc_px_js_eat(&j, ']')) {
                    for (;;) {
                        if (pool->used_group >= pool->cap_group) {
                            return ESP_ERR_NO_MEM;
                        }
                        nc_px_group_t *g = &pool->group[pool->used_group];
                        memset(g, 0, sizeof(*g));
                        const esp_err_t r = parse_group(&j, pool, g);
                        if (r != ESP_OK) {
                            return r;
                        }
                        pool->used_group++;
                        if (nc_px_js_eat(&j, ',')) {
                            continue;
                        }
                        if (nc_px_js_eat(&j, ']')) {
                            break;
                        }
                        return ESP_ERR_INVALID_ARG;
                    }
                }
            } else if (!nc_px_js_skip(&j)) {
                return ESP_ERR_INVALID_ARG;
            }
            if (nc_px_js_eat(&j, ',')) {
                continue;
            }
            if (nc_px_js_eat(&j, '}')) {
                break;
            }
            return ESP_ERR_INVALID_ARG;
        }
    }
    out->group = (pool->used_group > g0) ? &pool->group[g0] : NULL;
    out->ngroups = pool->used_group - g0;
    out->hash = json_hash(json, len);
    return ESP_OK;
}

// ═══════════════════════ mode ═══════════════════════
static uint32_t s_mode_dropped;
static char s_mode_drop_name[32];

static void (*s_drop_hook)(const char *mode, const char *effect);
void nc_px_layer_set_drop_hook(void (*fn)(const char *mode, const char *effect))
{
    s_drop_hook = fn;
}

uint32_t nc_px_mode_last_dropped(void) { return s_mode_dropped; }
const char *nc_px_mode_last_dropped_name(void) { return s_mode_drop_name; }

static bool parse_entry(nc_px_js_t *j, nc_px_mode_entry_t *e, bool *valid)
{
    *valid = false;
    if (!nc_px_js_eat(j, '{')) {
        return false;
    }
    if (!nc_px_js_eat(j, '}')) {
        for (;;) {
            char key[24];
            if (!nc_px_js_key(j, key, sizeof(key))) {
                return false;
            }
            if (strcmp(key, "group") == 0) {
                char *v = nc_px_js_str_dup(j);
                if (v == NULL) {
                    return false;
                }
                char *dot = strchr(v, '.');
                if (dot != NULL) {
                    *dot = '\0';
                    e->map_id = nc_px_name_dict_global_intern(v, strlen(v));
                    e->group_id = nc_px_name_dict_global_intern(dot + 1, strlen(dot + 1));
                    e->group = nc_px_name_dict_global_str(e->group_id);
                } else {
                    e->group_id = nc_px_name_dict_global_intern(v, strlen(v));
                    e->group = nc_px_name_dict_global_str(e->group_id);
                }
                free(v);
            } else if (strcmp(key, "effect") == 0) {
                if (!intern_name(j, &e->effect_id, &e->effect)) {
                    return false;
                }
            } else if (strcmp(key, "write") == 0) {
                char v[12];
                if (!nc_px_js_str(j, v, sizeof(v))) {
                    return false;
                }
                uint8_t w = NC_PX_WRITE_COUNT;
                e->write = nc_px_write_parse(v, &w) ? w : NC_PX_WRITE_COUNT;
            } else if (strcmp(key, "range") == 0) {
                char v[NC_PX_SLICE_MAX];
                if (!nc_px_js_str(j, v, sizeof(v))) {
                    return false;
                }
                e->has_range = nc_px_slice_parse(v, &e->start, &e->stop, &e->step);
            } else if (!nc_px_js_skip(j)) {
                return false;
            }
            if (nc_px_js_eat(j, ',')) {
                continue;
            }
            if (nc_px_js_eat(j, '}')) {
                break;
            }
            return false;
        }
    }
    *valid = (e->group_id != NC_PX_NAME_DICT_BAD_ID) &&
             (e->effect_id != NC_PX_NAME_DICT_BAD_ID) &&
             (e->write < NC_PX_WRITE_COUNT);
    return true;
}

static bool parse_play_loop(nc_px_js_t *j, int16_t *out)
{
    nc_px_js_ws(j);
    bool neg = false;
    if (j->p < j->end && *j->p == '-') {
        neg = true;
        j->p++;
    }
    uint32_t v = 0;
    const nc_px_jnum_t r = nc_px_js_num(j, 32767, &v);
    if (r != NC_PX_JSN_OK) {
        return false;
    }
    *out = (int16_t)(neg ? -(int32_t)v : (int32_t)v);
    return true;
}

// white／white_mix：0..100。缺欄位 = 0（舊 JSON 相容）；超範圍（>100 或負數）唔令
// 整份 mode 壞，只係保持 0 —— 白混合係顯示效果，唔應該因為一個數字就打沉個 mode。
// 注意 nc_px_js_num() 對 RANGE 已經行過 cursor，所以 RANGE 之後唔可以再 skip。
static bool parse_white(nc_px_js_t *j, uint8_t *out)
{
    uint32_t v = 0;
    const nc_px_jnum_t r = nc_px_js_num(j, 100, &v);
    if (r == NC_PX_JSN_OK) {
        *out = (uint8_t)v;
        return true;
    }
    if (r == NC_PX_JSN_RANGE) {
        return true;                      // 數字但超範圍（>100／負）→ 保持 0
    }
    return nc_px_js_skip(j);              // 唔係數字（字串／null…）→ 跳過
}

esp_err_t nc_px_mode_count(const char *json, size_t len, uint32_t *nentry)
{
    if (json == NULL || nentry == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *nentry = 0;
    const char *const end = json + len;
    const char *const body = skip_bom(json, end);
    nc_px_js_t j;
    nc_px_js_open(&j, body, (size_t)(end - body));
    if (!nc_px_js_eat(&j, '{')) {
        return ESP_ERR_INVALID_ARG;
    }
    if (nc_px_js_eat(&j, '}')) {
        return ESP_OK;
    }
    for (;;) {
        char key[24];
        if (!nc_px_js_key(&j, key, sizeof(key))) {
            return ESP_ERR_INVALID_ARG;
        }
        if (strcmp(key, "map") == 0) {
            if (!nc_px_js_eat(&j, '[')) {
                return ESP_ERR_INVALID_ARG;
            }
            if (!nc_px_js_eat(&j, ']')) {
                for (;;) {
                    if (!nc_px_js_skip(&j)) {
                        return ESP_ERR_INVALID_ARG;
                    }
                    (*nentry)++;
                    if (nc_px_js_eat(&j, ',')) {
                        continue;
                    }
                    if (nc_px_js_eat(&j, ']')) {
                        break;
                    }
                    return ESP_ERR_INVALID_ARG;
                }
            }
        } else if (!nc_px_js_skip(&j)) {
            return ESP_ERR_INVALID_ARG;
        }
        if (nc_px_js_eat(&j, ',')) {
            continue;
        }
        if (nc_px_js_eat(&j, '}')) {
            break;
        }
        return ESP_ERR_INVALID_ARG;
    }
    return ESP_OK;
}

// ── 靜態媒體 track 解析（2026-12-31）──────────────────────────────
// 三路（pixel／video／audio）共用同一 track 形狀；數值唔合法時整份 mode 回
// INVALID_ARG，唔用預設值遮住錯資料。
static bool parse_track_file(nc_px_js_t *j, char *out, size_t cap)
{
    char *s = nc_px_js_str_dup(j);
    if (s == NULL) {
        return false;
    }
    const size_t n = strlen(s);
    const bool ok = (n > 0 && n < cap);
    if (ok) {
        memcpy(out, s, n + 1);
    }
    free(s);
    return ok;
}

static bool parse_track_u32(nc_px_js_t *j, uint32_t *out)
{
    uint32_t v = 0;
    if (nc_px_js_num(j, 0xFFFFFFFFu, &v) != NC_PX_JSN_OK) {
        return false;
    }
    *out = v;
    return true;
}

static bool parse_track_obj(nc_px_js_t *j, nc_px_media_track_t *t,
                            bool is_audio, uint8_t *volume)
{
    memset(t, 0, sizeof(*t));
    if (is_audio) {
        *volume = 100;                 // 未寫 volume = 100（全音量）
    }
    if (!nc_px_js_eat(j, '{')) {
        return false;
    }
    if (!nc_px_js_eat(j, '}')) {
        for (;;) {
            char key[24];
            if (!nc_px_js_key(j, key, sizeof(key))) {
                return false;
            }
            if (strcmp(key, "file") == 0) {
                if (!parse_track_file(j, t->file, sizeof(t->file))) {
                    return false;
                }
            } else if (strcmp(key, "start_frame") == 0) {
                if (!parse_track_u32(j, &t->start_frame)) {
                    return false;
                }
            } else if (strcmp(key, "delay_frames") == 0) {
                if (!parse_track_u32(j, &t->delay_frames)) {
                    return false;
                }
            } else if (strcmp(key, "frames") == 0) {
                if (!parse_track_u32(j, &t->frames)) {
                    return false;
                }
            } else if (is_audio && strcmp(key, "volume") == 0) {
                uint32_t v = 0;
                if (nc_px_js_num(j, 100, &v) != NC_PX_JSN_OK) {
                    return false;
                }
                *volume = (uint8_t)v;
            } else if (!nc_px_js_skip(j)) {
                return false;
            }
            if (nc_px_js_eat(j, ',')) {
                continue;
            }
            if (nc_px_js_eat(j, '}')) {
                break;
            }
            return false;
        }
    }
    return t->file[0] != '\0';
}

// pixel／video 區段：{ "tracks": [ { file, start_frame, delay_frames, frames } ] }
static bool parse_pv_section(nc_px_js_t *j, nc_px_media_track_t *tracks,
                             uint32_t max, uint8_t *count)
{
    if (!nc_px_js_eat(j, '{')) {
        return false;
    }
    if (!nc_px_js_eat(j, '}')) {
        for (;;) {
            char key[24];
            if (!nc_px_js_key(j, key, sizeof(key))) {
                return false;
            }
            if (strcmp(key, "tracks") == 0) {
                if (!nc_px_js_eat(j, '[')) {
                    return false;
                }
                if (!nc_px_js_eat(j, ']')) {
                    for (;;) {
                        if ((uint32_t)*count >= max) {
                            return false;              // 超上限：拒絕，唔截斷
                        }
                        if (!parse_track_obj(j, &tracks[*count], false, NULL)) {
                            return false;
                        }
                        (*count)++;
                        if (nc_px_js_eat(j, ',')) {
                            continue;
                        }
                        if (nc_px_js_eat(j, ']')) {
                            break;
                        }
                        return false;
                    }
                }
            } else if (!nc_px_js_skip(j)) {
                return false;
            }
            if (nc_px_js_eat(j, ',')) {
                continue;
            }
            if (nc_px_js_eat(j, '}')) {
                break;
            }
            return false;
        }
    }
    return true;
}

// audio 區段：tracks + limit；track 多一個 volume。
static bool parse_audio_section(nc_px_js_t *j, nc_px_mode_t *out)
{
    if (!nc_px_js_eat(j, '{')) {
        return false;
    }
    if (!nc_px_js_eat(j, '}')) {
        for (;;) {
            char key[24];
            if (!nc_px_js_key(j, key, sizeof(key))) {
                return false;
            }
            if (strcmp(key, "tracks") == 0) {
                if (!nc_px_js_eat(j, '[')) {
                    return false;
                }
                if (!nc_px_js_eat(j, ']')) {
                    for (;;) {
                        if (out->naudio_tracks >= NC_PX_AUDIO_TRACK_MAX) {
                            return false;
                        }
                        nc_px_audio_track_t *a = &out->audio_tracks[out->naudio_tracks];
                        if (!parse_track_obj(j, &a->base, true, &a->volume)) {
                            return false;
                        }
                        out->naudio_tracks++;
                        if (nc_px_js_eat(j, ',')) {
                            continue;
                        }
                        if (nc_px_js_eat(j, ']')) {
                            break;
                        }
                        return false;
                    }
                }
            } else if (strcmp(key, "limit") == 0) {
                uint32_t v = 0;
                if (nc_px_js_num(j, 100, &v) != NC_PX_JSN_OK) {
                    return false;
                }
                out->audio_limit = (uint8_t)v;
            } else if (!nc_px_js_skip(j)) {
                return false;
            }
            if (nc_px_js_eat(j, ',')) {
                continue;
            }
            if (nc_px_js_eat(j, '}')) {
                break;
            }
            return false;
        }
    }
    return true;
}

esp_err_t nc_px_mode_parse(const char *json, size_t len, nc_px_mode_entry_t *pool,
                           uint32_t cap, nc_px_mode_t *out)
{
    s_mode_dropped = 0;
    s_mode_drop_name[0] = '\0';
    if (json == NULL || out == NULL || (pool == NULL && cap > 0)) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    out->name_id = NC_PX_NAME_DICT_BAD_ID;
    out->mapping_id = NC_PX_NAME_DICT_BAD_ID;
    out->map_id = NC_PX_NAME_DICT_BAD_ID;
    // 播放語意（mp 預設）：play_loop=-1（每循環）、play_count=1、play_interval=0。
    out->play_loop = -1;
    out->play_count = 1;
    out->play_interval = 0;
    out->audio_limit = 80;             // 舊 audio gmode 的軟限幅預設
    bool has_map_entries = false;
    const char *const end = json + len;
    const char *const body = skip_bom(json, end);
    nc_px_js_t j;
    nc_px_js_open(&j, body, (size_t)(end - body));
    if (!nc_px_js_eat(&j, '{')) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!nc_px_js_eat(&j, '}')) {
        for (;;) {
            char key[24];
            if (!nc_px_js_key(&j, key, sizeof(key))) {
                return ESP_ERR_INVALID_ARG;
            }
            if (strcmp(key, "id") == 0) {
                uint32_t v = 0;
                if (nc_px_js_num(&j, 65535, &v) == NC_PX_JSN_OK) {
                    out->id = (uint16_t)v;
                } else if (!nc_px_js_skip(&j)) {
                    return ESP_ERR_INVALID_ARG;
                }
            } else if (strcmp(key, "name") == 0) {
                if (!intern_name(&j, &out->name_id, &out->name)) {
                    return ESP_ERR_INVALID_ARG;
                }
            } else if (strcmp(key, "mapping") == 0) {
                if (!intern_name(&j, &out->mapping_id, &out->mapping)) {
                    return ESP_ERR_INVALID_ARG;
                }
                out->map_id = out->mapping_id;
            } else if (strcmp(key, "play_loop") == 0) {
                int16_t raw = -1;
                if (!parse_play_loop(&j, &raw) && !nc_px_js_skip(&j)) {
                    return ESP_ERR_INVALID_ARG;
                }
                out->play_loop = (raw < 0) ? -1 : raw;   // 負數一律當「常駐每輪」
            } else if (strcmp(key, "play_count") == 0) {
                int16_t raw = 1;
                if (!parse_play_loop(&j, &raw) && !nc_px_js_skip(&j)) {
                    return ESP_ERR_INVALID_ARG;
                }
                // mp：0／缺省 → 1；負數 → -1（無限連播）
                out->play_count = (raw < 0) ? -1 : ((raw < 1) ? 1 : raw);
            } else if (strcmp(key, "play_interval") == 0) {
                int16_t raw = 0;
                if (!parse_play_loop(&j, &raw) && !nc_px_js_skip(&j)) {
                    return ESP_ERR_INVALID_ARG;
                }
                out->play_interval = (raw < 0) ? 0u : (uint16_t)raw;
            } else if (strcmp(key, "params") == 0) {
                // 效果參數：{ "<效果名>": { "<key>": number, … }, … }
                // 標準 key：pixel_n／speed／reverse／step／spacing／offset。
                if (!nc_px_js_eat(&j, '{')) {
                    return ESP_ERR_INVALID_ARG;
                }
                if (!nc_px_js_eat(&j, '}')) {
                    for (;;) {
                        char *eff = nc_px_js_str_dup(&j);
                        if (eff == NULL) {
                            return ESP_ERR_INVALID_ARG;
                        }
                        const uint32_t eff_id =
                            nc_px_name_dict_global_intern(eff, strlen(eff));
                        free(eff);
                        if (!nc_px_js_eat(&j, ':')) {
                            return ESP_ERR_INVALID_ARG;
                        }
                        if (!nc_px_js_eat(&j, '{')) {
                            return ESP_ERR_INVALID_ARG;
                        }
                        if (!nc_px_js_eat(&j, '}')) {
                            for (;;) {
                                char k[24];
                                if (!nc_px_js_key(&j, k, sizeof(k))) {
                                    return ESP_ERR_INVALID_ARG;
                                }
                                uint32_t v = 0;
                                if (nc_px_js_num(&j, 0xFFFFu, &v) != NC_PX_JSN_OK) {
                                    return ESP_ERR_INVALID_ARG;
                                }
                                if (out->nparam < sizeof(out->param) / sizeof(out->param[0])) {
                                    out->param[out->nparam].effect_id = eff_id;
                                    out->param[out->nparam].key_id =
                                        nc_px_name_dict_global_intern(k, strlen(k));
                                    out->param[out->nparam].value = v;
                                    out->nparam++;
                                }
                                if (nc_px_js_eat(&j, ',')) {
                                    continue;
                                }
                                if (nc_px_js_eat(&j, '}')) {
                                    break;
                                }
                                return ESP_ERR_INVALID_ARG;
                            }
                        }
                        if (nc_px_js_eat(&j, ',')) {
                            continue;
                        }
                        if (nc_px_js_eat(&j, '}')) {
                            break;
                        }
                        return ESP_ERR_INVALID_ARG;
                    }
                }
            } else if (strcmp(key, "maxF") == 0) {
                uint32_t v = 0;
                if (nc_px_js_num(&j, 65535, &v) == NC_PX_JSN_OK) {
                    out->maxF = (uint16_t)v;
                } else if (!nc_px_js_skip(&j)) {
                    return ESP_ERR_INVALID_ARG;
                }
            } else if (strcmp(key, "white") == 0 || strcmp(key, "white_mix") == 0) {
                if (!parse_white(&j, &out->white)) {
                    return ESP_ERR_INVALID_ARG;
                }
            } else if (strcmp(key, "map") == 0) {
                if (!nc_px_js_eat(&j, '[')) {
                    return ESP_ERR_INVALID_ARG;
                }
                if (!nc_px_js_eat(&j, ']')) {
                    has_map_entries = true;
                    for (;;) {
                        if (out->nentry >= cap) {
                            return ESP_ERR_NO_MEM;
                        }
                        nc_px_mode_entry_t *e = &pool[out->nentry];
                        bool valid = false;
                        memset(e, 0, sizeof(*e));
                        e->group_id = NC_PX_NAME_DICT_BAD_ID;
                        e->effect_id = NC_PX_NAME_DICT_BAD_ID;
                        e->map_id = NC_PX_NAME_DICT_BAD_ID;
                        if (!parse_entry(&j, e, &valid)) {
                            return ESP_ERR_INVALID_ARG;
                        }
                        if (!valid) {
                            // 保留相容（唔令整份 mode 壞），但要**記住**掉了什麼，
                            // 由 paint 大聲報（以前靜靜 drop → jobs 少咗都唔知）。
                            s_mode_dropped++;
                            if (s_mode_drop_name[0] == '\0') {
                                snprintf(s_mode_drop_name, sizeof(s_mode_drop_name), "%s",
                                         e->effect ? e->effect : "?");
                            }
                        } else {
                            out->nentry++;
                        }
                        if (nc_px_js_eat(&j, ',')) {
                            continue;
                        }
                        if (nc_px_js_eat(&j, ']')) {
                            break;
                        }
                        return ESP_ERR_INVALID_ARG;
                    }
                }
            } else if (strcmp(key, "pixel") == 0) {
                if (!parse_pv_section(&j, out->pixel_tracks,
                                      NC_PX_PIXEL_TRACK_MAX, &out->npixel_tracks)) {
                    return ESP_ERR_INVALID_ARG;
                }
            } else if (strcmp(key, "video") == 0) {
                if (!parse_pv_section(&j, out->video_tracks,
                                      NC_PX_VIDEO_TRACK_MAX, &out->nvideo_tracks)) {
                    return ESP_ERR_INVALID_ARG;
                }
            } else if (strcmp(key, "audio") == 0) {
                if (!parse_audio_section(&j, out)) {
                    return ESP_ERR_INVALID_ARG;
                }
            } else if (!nc_px_js_skip(&j)) {
                return ESP_ERR_INVALID_ARG;
            }
            if (nc_px_js_eat(&j, ',')) {
                continue;
            }
            if (nc_px_js_eat(&j, '}')) {
                break;
            }
            return ESP_ERR_INVALID_ARG;
        }
    }
    // map 同 pixel.tracks 都爭同一組 LED 輸出；發現兩個來源就拒絕，唔靜默揀一個。
    if (has_map_entries && out->npixel_tracks > 0) {
        return ESP_ERR_INVALID_ARG;
    }
    out->entry = pool;                 // 指入呼叫端 pool（nentry = 有效條目數）
    if (out->map_id == NC_PX_NAME_DICT_BAD_ID && out->nentry > 0) {
        out->map_id = out->entry[0].map_id;   // entry 的 "map.group" prefix
    }
    out->hash = json_hash(json, len);
    return ESP_OK;
    if (s_mode_dropped > 0 && s_drop_hook != NULL) {
        s_drop_hook(nc_px_name_dict_global_str(out->name_id), s_mode_drop_name);
    }
}

// ═══════════════════════ registry（show）═══════════════════════
void nc_px_show_free(nc_px_show_t *show)
{
    if (show == NULL) {
        return;
    }
    free((void *)show->list);
    free(show->list_ids);
    memset(show, 0, sizeof(*show));
}

esp_err_t nc_px_show_parse(const char *json, size_t len, nc_px_show_t *out)
{
    if (json == NULL || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    out->on_end = -1;                      // 未設 → paint 當 LOOP
    const char *const end = json + len;
    const char *const body = skip_bom(json, end);
    nc_px_js_t j;
    nc_px_js_open(&j, body, (size_t)(end - body));
    if (!nc_px_js_eat(&j, '{')) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!nc_px_js_eat(&j, '}')) {
        for (;;) {
            char key[24];
            if (!nc_px_js_key(&j, key, sizeof(key))) {
                return ESP_ERR_INVALID_ARG;
            }
            if (strcmp(key, "auto_play") == 0) {
                if (!nc_px_js_bool(&j, &out->auto_play) && !nc_px_js_skip(&j)) {
                    return ESP_ERR_INVALID_ARG;
                }
            } else if (strcmp(key, "on_end") == 0) {
                // 手動選 mode 播完之後：loop（預設）／next（按 list 次序下一個）／stop。
                char *v = nc_px_js_str_dup(&j);
                if (v != NULL) {
                    if (strcmp(v, "next") == 0) {
                        out->on_end = NC_PX_ON_END_NEXT;
                    } else if (strcmp(v, "stop") == 0) {
                        out->on_end = NC_PX_ON_END_STOP;
                    } else {
                        out->on_end = NC_PX_ON_END_LOOP;
                    }
                    free(v);
                } else if (!nc_px_js_skip(&j)) {
                    return ESP_ERR_INVALID_ARG;
                }
            } else if (strcmp(key, "hold_ms") == 0) {
                // 圈尾凍結最後一格幾耐（ms）：**registry 統一設定**，唔係逐個 mode。
                // 0／缺欄位 = 一到 0 即轉場（2026-12-09 用家定案）。
                uint32_t v = 0;
                if (nc_px_js_num(&j, 65535, &v) == NC_PX_JSN_OK) {
                    out->hold_ms = (uint16_t)v;
                } else if (!nc_px_js_skip(&j)) {
                    return ESP_ERR_INVALID_ARG;
                }
            } else if (strcmp(key, "list") == 0) {
                if (!nc_px_js_eat(&j, '[')) {
                    return ESP_ERR_INVALID_ARG;
                }
                if (!nc_px_js_eat(&j, ']')) {
                    for (;;) {
                        char *v = nc_px_js_str_dup(&j);
                        if (v != NULL) {
                            if (out->nlist == out->cap) {
                                const uint32_t cap = (out->cap != 0) ? out->cap * 2u : 8u;
                                const char **nl = (const char **)realloc(
                                    out->list, (size_t)cap * sizeof(*nl));
                                uint32_t *id = (uint32_t *)realloc(
                                    out->list_ids, (size_t)cap * sizeof(*id));
                                if (nl == NULL || id == NULL) {
                                    free((void *)nl);
                                    free(id);
                                    free(v);
                                    return ESP_ERR_NO_MEM;
                                }
                                out->list = nl;
                                out->list_ids = id;
                                out->cap = cap;
                            }
                            const uint32_t id =
                                nc_px_name_dict_global_intern(v, strlen(v));
                            out->list_ids[out->nlist] =
                                id;
                            out->list[out->nlist] =
                                nc_px_name_dict_global_str(id);
                            out->nlist++;
                            free(v);
                        } else if (!nc_px_js_skip(&j)) {
                            return ESP_ERR_INVALID_ARG;
                        }
                        if (nc_px_js_eat(&j, ',')) {
                            continue;
                        }
                        if (nc_px_js_eat(&j, ']')) {
                            break;
                        }
                        return ESP_ERR_INVALID_ARG;
                    }
                }
            } else if (!nc_px_js_skip(&j)) {
                return ESP_ERR_INVALID_ARG;
            }
            if (nc_px_js_eat(&j, ',')) {
                continue;
            }
            if (nc_px_js_eat(&j, '}')) {
                break;
            }
            return ESP_ERR_INVALID_ARG;
        }
    }
    return ESP_OK;
}

// ═══════════════════════ mode 步數（2026-12-08；media tracks 2026-12-31）═══════════════════════
// 效果一直係用「步」（視覺幀）定義：program 最後一段的 end_Time＝波長（幀），
// 再加 effects.json 的 step／speed 決定相位推進。一個 mode 要播幾多步取最長那條。
// 2026-12-31：靜態 media tracks 亦佔 mode 時間軸（delay_frames + frames）；
// 同效果自然長度取最大，最後照舊由 maxF 封頂（mp 語義）。
static uint32_t mode_steps_gcd(uint32_t a, uint32_t b)
{
    while (b != 0) {
        const uint32_t t = a % b;
        a = b;
        b = t;
    }
    return (a != 0) ? a : 1u;
}

static uint32_t mode_steps_cap(uint64_t v)
{
    return (v > 0xFFFFFFFFu) ? 0xFFFFFFFFu : (uint32_t)v;
}

// 一條 media track 佔 mode 時間軸幾多格：
//   frames>0 → delay + frames（mode 格）
//   frames==0 → 得 caller 知道自然長度（pixel 檔）才計 delay + natural；
//               video／audio 自然長度未知 → 0（唔可以淨係計 delay：video 未開始
//               就會當 mode 播完）。
static uint32_t mode_track_steps(const nc_px_media_track_t *t, uint32_t natural, bool known)
{
    if (t == NULL) {
        return 0;
    }
    if (t->frames > 0) {
        return mode_steps_cap((uint64_t)t->delay_frames + t->frames);
    }
    if (!known) {
        return 0;
    }
    return mode_steps_cap((uint64_t)t->delay_frames + natural);
}

// 效果自然長度（program 波長 × speed／step）；media tracks 唔計。
static uint32_t mode_effect_steps(const nc_px_mode_t *mode)
{
    uint32_t best = 0;
    for (uint32_t i = 0; i < mode->nentry; i++) {
        const nc_px_asset_t *a = nc_px_asset_find_id(mode->entry[i].effect_id);
        if (a == NULL || a->kind != NC_PX_ASSET_PROGRAM || a->nseg == 0) {
            continue;                       // .nce／未知效果：冇 program 波長
        }
        const nc_px_seg_t *seg = nc_px_asset_seg(a, (uint32_t)a->nseg - 1u);
        const uint32_t total = (seg != NULL) ? (uint32_t)seg->end_f : 0u;
        if (total == 0) {
            continue;
        }
        const uint32_t st = (a->step != 0) ? a->step : 1u;
        const uint32_t sp = (a->speed != 0) ? a->speed : 1u;
        const uint32_t g = mode_steps_gcd(st, total);
        uint64_t period = (uint64_t)sp * (total / g);
        if (period > 0xFFFFFFFFu) {
            period = 0xFFFFFFFFu;
        }
        if ((uint32_t)period > best) {
            best = (uint32_t)period;
        }
    }
    return best;
}

// 所有 media tracks 的自然長度最大值（mode 格）。pixel_avail 只用於 pixel track
// frames==0（pixel_known=true 代表 caller 已在 apply 時由檔案算出）。
static uint32_t mode_media_steps(const nc_px_mode_t *mode, uint32_t pixel_avail,
                                 bool pixel_known)
{
    uint32_t best = 0;
    for (uint32_t i = 0; i < mode->npixel_tracks && i < NC_PX_PIXEL_TRACK_MAX; i++) {
        const uint32_t v = mode_track_steps(&mode->pixel_tracks[i], pixel_avail, pixel_known);
        if (v > best) {
            best = v;
        }
    }
    for (uint32_t i = 0; i < mode->nvideo_tracks && i < NC_PX_VIDEO_TRACK_MAX; i++) {
        const uint32_t v = mode_track_steps(&mode->video_tracks[i], 0, false);
        if (v > best) {
            best = v;
        }
    }
    for (uint32_t i = 0; i < mode->naudio_tracks && i < NC_PX_AUDIO_TRACK_MAX; i++) {
        const uint32_t v = mode_track_steps(&mode->audio_tracks[i].base, 0, false);
        if (v > best) {
            best = v;
        }
    }
    return best;
}

// mp 語義：maxF＝每次播放最大幀數；效果／media 自然結束更早就跟自然。
// 最後 clamp 到 ring step 的 16-bit 上限（0xFFFF；0 = STEP_NONE），否則 header step
// wrap 之後 content 永遠 observe 唔到圈尾、mode 唔會完。
static uint32_t mode_steps_finish(uint32_t natural, uint16_t maxF)
{
    uint32_t steps = natural;
    if (maxF > 0) {
        steps = (natural > 0 && natural < maxF) ? natural : maxF;
    }
    if (steps > NC_PX_MODE_STEPS_MAX) {
        steps = NC_PX_MODE_STEPS_MAX;
    }
    return steps;
}

uint32_t nc_px_mode_steps(const nc_px_mode_t *mode)
{
    if (mode == NULL) {
        return 0;
    }
    uint32_t natural = mode_effect_steps(mode);
    const uint32_t media = mode_media_steps(mode, 0, false);
    if (media > natural) {
        natural = media;
    }
    return mode_steps_finish(natural, mode->maxF);
}

uint32_t nc_px_mode_steps_avail(const nc_px_mode_t *mode, uint32_t pixel_avail_frames)
{
    if (mode == NULL) {
        return 0;
    }
    uint32_t natural = mode_effect_steps(mode);
    const uint32_t media = mode_media_steps(mode, pixel_avail_frames, true);
    if (media > natural) {
        natural = media;
    }
    // mode_steps_finish 已 clamp 到 NC_PX_MODE_STEPS_MAX（paint apply_done 回報這個值）。
    return mode_steps_finish(natural, mode->maxF);
}

// ═══════════════════════ pixel.tracks raw .bin（2026-12-31）═══════════════════════
// raw RGBW、每 pixel 4 B、無 header；每幀 = px × 4 B。格式同舊 0x30xx stream。
esp_err_t nc_px_pixel_track_geometry(uint64_t file_bytes, uint32_t px, uint32_t start_frame,
                                     uint32_t *file_frames, uint32_t *avail_frames)
{
    if (px == 0 || file_bytes == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    const uint64_t frame_bytes = (uint64_t)px * NC_PX_PIXEL_TRACK_BPP;
    if (frame_bytes == 0 || (file_bytes % frame_bytes) != 0) {
        return ESP_ERR_INVALID_ARG;
    }
    const uint64_t frames = file_bytes / frame_bytes;
    const uint32_t ff = (frames > 0xFFFFFFFFu) ? 0xFFFFFFFFu : (uint32_t)frames;
    if (file_frames != NULL) {
        *file_frames = ff;
    }
    if (avail_frames != NULL) {
        *avail_frames = (start_frame < ff) ? (ff - start_frame) : 0u;
    }
    return ESP_OK;
}

bool nc_px_pixel_track_frame_at(const nc_px_media_track_t *track, uint32_t avail_frames,
                                uint32_t mode_frame, uint32_t *file_frame)
{
    if (track == NULL || file_frame == NULL) {
        return false;
    }
    if (mode_frame < track->delay_frames) {
        return false;                       // 延遲中：黑格
    }
    const uint64_t k = (uint64_t)mode_frame - track->delay_frames;
    if (track->frames > 0 && k >= track->frames) {
        return false;                       // 已播完 frames
    }
    if (k >= avail_frames) {
        return false;                       // EOF（包括 start_frame 越界 → avail=0）
    }
    const uint64_t idx = (uint64_t)track->start_frame + k;
    if (idx > 0xFFFFFFFFu) {
        return false;
    }
    *file_frame = (uint32_t)idx;
    return true;
}
