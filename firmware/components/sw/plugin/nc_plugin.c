// nc_plugin.c — 插件工具的外殼：backend 註冊、暫停閘、四個動詞的轉發。
//
// 這裡刻意冇政策：冇 scan、冇 arena、冇 live 指標、冇預算、冇 task attach。
// 那些屬於客戶端（見 gap-review §6.4.1）；工具只答「開得成唔成、跑得成唔成」。
#include "nc_plugin.h"

#include <string.h>

#include "esp_log.h"

static const char *TAG = "plugin";

// 前置宣告（close 會 untrack v2 handle）
static void v2_untrack(nc_plugin_t p);
static bool v2_is_tracked(nc_plugin_t p);

static const nc_plugin_backend_t *s_be;
static bool s_init_ok;
static bool (*s_pause_fn)(void);
static void *s_arena;
static size_t s_arena_bytes;

void nc_plugin_set_arena(void *arena, size_t bytes)
{
    s_arena = arena;
    s_arena_bytes = bytes;
}

esp_err_t nc_plugin_set_backend(const nc_plugin_backend_t *be)
{
    s_be = NULL;
    s_init_ok = false;

    if (be == NULL) {
        return ESP_OK;                  // 明確清除（host 測試／換引擎）
    }
    if (be->open == NULL || be->step == NULL) {
        ESP_LOGE(TAG, "backend %s 唔完整（open／step 必填）", be->name ? be->name : "?");
        return ESP_ERR_INVALID_ARG;
    }
    s_be = be;
    if (be->init != NULL) {
        const esp_err_t err = be->init(s_arena, s_arena_bytes);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "backend %s init 失敗：%s", be->name ? be->name : "?",
                     esp_err_to_name(err));
            s_be = NULL;
            return err;
        }
    }
    s_init_ok = true;
    ESP_LOGI(TAG, "backend=%s%s", be->name ? be->name : "?",
             (s_arena != NULL) ? "（已 init）" : "（冇 arena）");
    return ESP_OK;
}

bool nc_plugin_ready(void)
{
    return s_init_ok && s_be != NULL;
}

const char *nc_plugin_backend_name(void)
{
    return (s_be != NULL && s_be->name != NULL) ? s_be->name : "none";
}

esp_err_t nc_plugin_open(nc_plugin_t *out, const nc_plugin_src_t *src)
{
    if (out == NULL || src == NULL || src->payload == NULL || src->size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (!nc_plugin_ready()) {
        return ESP_ERR_INVALID_STATE;   // 冇引擎：載入得但跑唔到（客戶端自己決定）
    }
    return s_be->open(out, src);
}

esp_err_t nc_plugin_step(nc_plugin_t p, uint32_t frame_id)
{
    if (!nc_plugin_ready() || p == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return s_be->step(p, frame_id);
}

// v2：由 guest region 表拿第 n 個 OUT region（region 表喺 +32，host 喺 bind 時填好）。
esp_err_t nc_plugin_region_ptr(nc_plugin_t p, int n, const uint8_t **ptr, uint32_t *bytes)
{
    if (ptr == NULL || bytes == NULL || n < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!nc_plugin_ready() || p == NULL || s_be->linear == NULL || !v2_is_tracked(p)) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    uint32_t lin = 0;
    uint8_t *base = s_be->linear(p, &lin);
    if (base == NULL || lin < NC_MOD_V2_DATA_OFF) {
        return ESP_ERR_INVALID_STATE;
    }
    nc_mod_desc_v2_t d;
    memcpy(&d, base + NC_MOD_V2_DESC_OFF, sizeof(d));
    if (d.abi != NC_MOD_ABI_V2 || d.n_regions > NC_PLUGIN_REGION_MAX ||
        NC_MOD_V2_TABLE_OFF + d.n_regions * NC_MOD_V2_REGION_BYTES > lin) {
        return ESP_ERR_INVALID_STATE;
    }
    int seen = 0;
    for (uint32_t i = 0; i < d.n_regions; i++) {
        nc_mod_region_t r;
        memcpy(&r, base + NC_MOD_V2_TABLE_OFF + i * NC_MOD_V2_REGION_BYTES, sizeof(r));
        if (r.dir != NC_MOD_REGION_OUT) {
            continue;
        }
        if (seen++ != n) {
            continue;
        }
        if (r.offset > lin || r.bytes > lin - r.offset) {
            return ESP_ERR_INVALID_SIZE;
        }
        *ptr = base + r.offset;
        *bytes = r.bytes;
        return ESP_OK;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

// ABI v2：搵一個指定 dir／name_id 的 region，交 guest 記憶體起點＋大小。
// 唔檢查內容語意（params block／schema 各自驗）；只保證指標在線性記憶體內。
static esp_err_t region_by_id(nc_plugin_t p, uint8_t dir, uint16_t name_id,
                              const uint8_t **ptr, uint32_t *bytes,
                              uint32_t min_bytes)
{
    if (!nc_plugin_ready() || p == NULL || s_be->linear == NULL || !v2_is_tracked(p)) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    uint32_t lin = 0;
    uint8_t *base = s_be->linear(p, &lin);
    if (base == NULL || lin < NC_MOD_V2_DATA_OFF) {
        return ESP_ERR_INVALID_STATE;
    }
    nc_mod_desc_v2_t d;
    memcpy(&d, base + NC_MOD_V2_DESC_OFF, sizeof(d));
    if (d.abi != NC_MOD_ABI_V2 || d.n_regions > NC_PLUGIN_REGION_MAX ||
        NC_MOD_V2_TABLE_OFF + d.n_regions * NC_MOD_V2_REGION_BYTES > lin) {
        return ESP_ERR_INVALID_STATE;
    }
    for (uint32_t i = 0; i < d.n_regions; i++) {
        nc_mod_region_t r;
        memcpy(&r, base + NC_MOD_V2_TABLE_OFF + i * NC_MOD_V2_REGION_BYTES, sizeof(r));
        if (r.dir != dir || r.name_id != name_id) {
            continue;
        }
        if (r.offset > lin || r.bytes > lin - r.offset) {
            return ESP_ERR_INVALID_SIZE;
        }
        if (r.bytes < min_bytes) {
            return ESP_ERR_INVALID_SIZE;
        }
        *ptr = base + r.offset;
        *bytes = r.bytes;
        return ESP_OK;
    }
    return ESP_ERR_NOT_FOUND;
}

// ABI v2：效果參數 block（IN region、name_id = NC_MOD_PARAMS_REGION_ID）。
// 新版可變長度：region 起點 +0 count u8、+1 version u8、+2 slots u16。
esp_err_t nc_plugin_params_block(nc_plugin_t p, uint8_t **blk, uint32_t *bytes)
{
    if (blk == NULL || bytes == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    const uint8_t *ptr = NULL;
    const esp_err_t err = region_by_id(p, NC_MOD_REGION_IN, NC_MOD_PARAMS_REGION_ID,
                                       &ptr, bytes,
                                       NC_MOD_PARAMS_HDR + 2u * NC_MOD_PARAMS_STD);
    if (err != ESP_OK) {
        return err;
    }
    *blk = (uint8_t *)ptr;
    return ESP_OK;
}

// ABI v2：extras schema（OUT region、name_id = NC_MOD_PARAMS_SCHEMA_ID）。
esp_err_t nc_plugin_params_schema(nc_plugin_t p, const uint8_t **ptr, uint32_t *bytes)
{
    if (ptr == NULL || bytes == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return region_by_id(p, NC_MOD_REGION_OUT, NC_MOD_PARAMS_SCHEMA_ID,
                        ptr, bytes, 4 /* count + version */);
}

esp_err_t nc_plugin_frame(nc_plugin_t p, const uint8_t **fb, uint32_t *bytes)
{
    if (fb == NULL || bytes == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!nc_plugin_ready() || p == NULL) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    // v2：第一個 OUT region 就係效果輸出（同 v1 的固定 fb 同一個用途）。
    if (v2_is_tracked(p)) {
        return nc_plugin_region_ptr(p, 0, fb, bytes);
    }
    if (s_be->frame == NULL) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    return s_be->frame(p, fb, bytes);
}

void nc_plugin_close(nc_plugin_t p)
{
    if (p != NULL && s_be != NULL && s_be->close != NULL) {
        v2_untrack(p);
        s_be->close(p);
    }
}

void nc_plugin_deinit(void)
{
    if (s_be != NULL && s_be->deinit != NULL) {
        s_be->deinit();
    }
    s_init_ok = false;
    s_be = NULL;
}

void nc_plugin_set_pause_check(bool (*fn)(void))
{
    s_pause_fn = fn;
}

bool nc_plugin_paused(void)
{
    return (s_pause_fn != NULL) && s_pause_fn();
}

// ABI v0 descriptor：guest 開機讀它才知道 px／fb 在哪。
// 純函式（唔碰 WAMR），所以 host 測試可以直接驗佈局。
bool nc_plugin_desc_build(uint16_t px, uint32_t mem_bytes, nc_mod_desc_t *out)
{
    if (out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    // `.nce` 交的是「一串 0–255」，每值 1 B；格式（r/g/b/w/rgb/rgbw）由配對層決定。
    const uint32_t fb_bytes = (uint32_t)px;
    const uint32_t need = NC_PLUGIN_FB_OFF + fb_bytes;
    if (mem_bytes != 0 && need > mem_bytes) {
        return false;                  // fb 放唔落：唔好開一個一定會 trap 的插件
    }
    out->px_count = px;
    out->width = 0;
    out->height = 0;
    out->fb_off = NC_PLUGIN_FB_OFF;
    out->fb_bytes = fb_bytes;
    out->sc_off = NC_PLUGIN_SCRATCH_OFF;
    out->sc_bytes = NC_PLUGIN_SCRATCH_BYTES;
    return true;
}

// 通用 region 綁定：純算術，唔碰 backend。方向／名字只係描述，唔影響排放。
bool nc_plugin_regions_bind(const nc_plugin_region_t *r, int n,
                            uint32_t first_off, uint32_t limit, uint32_t *offsets)
{
    if (r == NULL || offsets == NULL || n < 0 || n > NC_PLUGIN_REGION_MAX) {
        return false;
    }
    uint32_t off = first_off;
    for (int i = 0; i < n; i++) {
        if (r[i].dir != NC_PLUGIN_REGION_IN && r[i].dir != NC_PLUGIN_REGION_OUT) {
            return false;
        }
        uint32_t a = r[i].align ? r[i].align : 16u;
        if (a & (a - 1u)) {                       // 只收 2 的次方
            return false;
        }
        off = (off + a - 1u) & ~(a - 1u);
        if (r[i].bytes > limit || off > limit - r[i].bytes) {
            return false;                         // 放唔落：唔縮、唔覆蓋
        }
        offsets[i] = off;
        off += r[i].bytes;
    }
    return true;
}

// ── ABI v2：三階段 open（declare → bind → init）──
// 記住邊啲 handle 係 v2（step 要叫 nc_tick(seq,time) 而唔係舊 step）。
static nc_plugin_t s_v2[NC_PLUGIN_MAX];

static bool v2_track(nc_plugin_t p)
{
    for (int i = 0; i < NC_PLUGIN_MAX; i++) {
        if (s_v2[i] == NULL) {
            s_v2[i] = p;
            return true;
        }
    }
    return false;
}

static void v2_untrack(nc_plugin_t p)
{
    for (int i = 0; i < NC_PLUGIN_MAX; i++) {
        if (s_v2[i] == p) {
            s_v2[i] = NULL;
        }
    }
}

static bool v2_is_tracked(nc_plugin_t p)
{
    for (int i = 0; i < NC_PLUGIN_MAX; i++) {
        if (s_v2[i] == p) {
            return true;
        }
    }
    return false;
}

esp_err_t nc_plugin_open_v2(nc_plugin_t *out, const nc_plugin_src_t *src)
{
    if (out == NULL || src == NULL || src->payload == NULL || src->size == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    *out = NULL;
    if (!nc_plugin_ready()) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_be->linear == NULL || s_be->call == NULL) {
        return ESP_ERR_NOT_SUPPORTED;       // backend 未支援 v2（例如舊引擎）
    }

    nc_plugin_t p = NULL;
    esp_err_t err = s_be->open(&p, src);
    if (err != ESP_OK) {
        return err;
    }
    if (p == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    uint32_t lin_bytes = 0;
    uint8_t *base = s_be->linear(p, &lin_bytes);
    uint32_t ret = 0;

    // ① declare：先清 descriptor＋表，guest 寫表，回 region 數
    if (base != NULL && lin_bytes >= NC_MOD_V2_DATA_OFF) {
        memset(base, 0, NC_MOD_V2_DATA_OFF);
        err = s_be->call(p, NC_MOD_V2_EXPORT_DECLARE, 0, NULL, &ret);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "%s：%s 失敗", src->name, NC_MOD_V2_EXPORT_DECLARE);
        } else if (ret > NC_PLUGIN_REGION_MAX) {
            ESP_LOGE(TAG, "%s：declare 回 %u 個 region（上限 %u）",
                     src->name, (unsigned)ret, (unsigned)NC_PLUGIN_REGION_MAX);
            err = ESP_ERR_INVALID_SIZE;
        }
    } else {
        ESP_LOGE(TAG, "%s：線性記憶體太細（%u B）", src->name, (unsigned)lin_bytes);
        err = ESP_ERR_INVALID_SIZE;
    }

    // 讀 guest 寫的 region 表（dir/align/name_id/bytes）
    nc_plugin_region_t regions[NC_PLUGIN_REGION_MAX];
    if (err == ESP_OK) {
        memset(regions, 0, sizeof(regions));
        for (uint32_t i = 0; i < ret; i++) {
            nc_mod_region_t g;
            memcpy(&g, base + NC_MOD_V2_TABLE_OFF + i * NC_MOD_V2_REGION_BYTES, sizeof(g));
            regions[i].dir = g.dir;
            regions[i].align = g.align;
            regions[i].name_id = g.name_id;
            regions[i].bytes = g.bytes;
        }
        uint32_t limit = (src->mem_bytes != 0) ? src->mem_bytes : lin_bytes;
        if (limit > lin_bytes) {
            limit = lin_bytes;
        }
        nc_mod_desc_v2_t d;
        nc_mod_region_t table[NC_PLUGIN_REGION_MAX];
        if (!nc_plugin_v2_layout(regions, (int)ret, src->kind, limit, &d, table)) {
            ESP_LOGE(TAG, "%s：region 放唔落（mem=%u、linear=%u）",
                     src->name, (unsigned)src->mem_bytes, (unsigned)lin_bytes);
            err = ESP_ERR_INVALID_SIZE;
        } else {
            memcpy(base + NC_MOD_V2_DESC_OFF, &d, sizeof(d));
            memcpy(base + NC_MOD_V2_TABLE_OFF, table, sizeof(table[0]) * ret);
        }
    }

    // ② bind：guest 讀 host 填好的 offset
    if (err == ESP_OK) {
        err = s_be->call(p, NC_MOD_V2_EXPORT_BIND, 0, NULL, &ret);
        if (err != ESP_OK || ret != 0) {
            ESP_LOGE(TAG, "%s：%s 失敗（回 %u）", src->name,
                     NC_MOD_V2_EXPORT_BIND, (unsigned)ret);
            err = (err != ESP_OK) ? err : ESP_FAIL;
        }
    }

    // ③ init
    if (err == ESP_OK) {
        err = s_be->call(p, NC_MOD_V2_EXPORT_INIT, 0, NULL, &ret);
        if (err != ESP_OK || ret != 0) {
            ESP_LOGE(TAG, "%s：%s 失敗（回 %u）", src->name,
                     NC_MOD_V2_EXPORT_INIT, (unsigned)ret);
            err = (err != ESP_OK) ? err : ESP_FAIL;
        }
    }

    if (err != ESP_OK) {
        if (s_be->close != NULL) {
            s_be->close(p);
        }
        return err;
    }
    if (!v2_track(p)) {
        ESP_LOGE(TAG, "%s：v2 handle 表滿", src->name);
        if (s_be->close != NULL) {
            s_be->close(p);
        }
        return ESP_ERR_NO_MEM;
    }
    *out = p;
    return ESP_OK;
}

esp_err_t nc_plugin_tick_v2(nc_plugin_t p, uint32_t seq, uint32_t time_us)
{
    if (!nc_plugin_ready() || p == NULL || s_be->call == NULL || !v2_is_tracked(p)) {
        return ESP_ERR_INVALID_STATE;
    }
    uint32_t argv[2] = {seq, time_us};
    uint32_t ret = 0;
    const esp_err_t err = s_be->call(p, NC_MOD_V2_EXPORT_TICK, 2, argv, &ret);
    if (err != ESP_OK) {
        return err;
    }
    return (ret == 0) ? ESP_OK : ESP_FAIL;
}

// ABI v2：descriptor ＋ region 表（純算術，host 可測；唔碰 backend）。
bool nc_plugin_v2_layout(const nc_plugin_region_t *r, int n, uint8_t kind,
                         uint32_t mem_bytes,
                         nc_mod_desc_v2_t *desc, nc_mod_region_t *table)
{
    if (desc == NULL || table == NULL || n < 0 || n > NC_PLUGIN_REGION_MAX) {
        return false;
    }
    if (kind != NC_PLUGIN_KIND_TASK && kind != NC_PLUGIN_KIND_EFFECT) {
        return false;
    }
    memset(desc, 0, sizeof(*desc));
    memset(table, 0, sizeof(*table) * (size_t)n);
    uint32_t limit = (mem_bytes == 0) ? (uint32_t)NC_MOD_MAX_LINEAR : mem_bytes;
    if (limit > (uint32_t)NC_MOD_MAX_LINEAR) {
        limit = (uint32_t)NC_MOD_MAX_LINEAR;
    }
    if (limit <= NC_MOD_V2_DATA_OFF) {
        return false;
    }
    uint32_t offsets[NC_PLUGIN_REGION_MAX];
    memset(offsets, 0, sizeof(offsets));
    if (n > 0 && !nc_plugin_regions_bind(r, n, NC_MOD_V2_DATA_OFF, limit, offsets)) {
        return false;                     // n=0：唔叫 bind（佢唔收 NULL）
    }
    uint32_t end = NC_MOD_V2_DATA_OFF;
    for (int i = 0; i < n; i++) {
        table[i].dir = r[i].dir;
        table[i].align = r[i].align ? r[i].align : 16u;
        table[i].name_id = r[i].name_id;
        table[i].bytes = r[i].bytes;
        table[i].offset = offsets[i];
        table[i].flags = 0;
        if (offsets[i] + r[i].bytes > end) {
            end = offsets[i] + r[i].bytes;
        }
    }
    desc->abi = NC_MOD_ABI_V2;
    desc->kind = kind;
    desc->n_regions = (uint32_t)n;
    desc->table_off = NC_MOD_V2_TABLE_OFF;
    desc->data_off = NC_MOD_V2_DATA_OFF;
    desc->data_end = end;
    return true;
}
