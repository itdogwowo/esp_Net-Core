// 定時排程（schedule）：/data/schedule.json → 虛擬線 `sched` → 解碼鏈。
//
// 三個決定（抄 mp_Net-Core 的 ScheduleTask，見 docs/03_notes/schedule.md）：
//   ① 檔案就是註冊表：冇 config 開關；`/data/schedule.json` 有內容就 arm。
//   ② 只注入自己的解碼鏈：出口由 routes[] 決定（`{in:"sched", out:[...]}`）。
//   ③ 要留 trace：USB log 串流唔可靠，但呢個版本先集中喺 `status sched.status`
//      （RTT 穩定、唔會寫爆 FAT）；`/data/schedule_trace.log` 留待下一版。
//
// 快取：`/data/cache/schedule.ncc`（NCSCHED）。開機只 stat JSON（size＋mtime），
// 同 cache header 對得上就直接用 cache（PSRAM）；唔中才 parse JSON 重建。
// 同 `state.ncst`／`<key>.ncc` 同一套規矩：cache 係 derived，壞／舊都要自動重建，
// 而且**唔可以靜默生效**。
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "nc4.h"
#include "nc4_bus.h"
#include "nc_prio.h"
#include "nc_sched_fmt.h"
#include "nc_schedule.h"
#include "nc_task.h"

static const char *TAG = "schedule";

#define NC_SCHED_JSON_PATH  "/data/schedule.json"
#define NC_SCHED_CACHE_PATH "/data/cache/schedule.ncc"
#define NC_SCHED_TMP_PATH   "/data/cache/schedule.tmp"
#define NC_SCHED_BAK_PATH   "/data/cache/schedule.ncc.bak"

// /schedule.json 係人手寫：2 KB 已經好誇張（64 筆 × 約 60 B）。
#define NC_SCHED_JSON_MAX   2048
#define NC_SCHED_BLOB_MAX   4096
#define NC_SCHED_FRAMES_MAX 2048

static const char TEMPLATE[] =
    "{\n"
    "  \"repeat\": 0,\n"
    "  \"_note\": \"定時排程：每筆 = {ms, addr, cmds}。ms 由排程任務啟動起算；"
    "cmds 可以係 {cmd,payload}、清單、或 raw hex 整幀。填好後重開機生效。\",\n"
    "  \"schedule\": []\n"
    "}\n";

typedef struct {
    nc4_bus_handle_t bus;
    uint8_t *blob;              // NCSCHED bytes（PSRAM 優先）
    uint8_t *frames;            // 建 cache 時的暫存（frames blob）
    nc_sched_blob_t view;
    bool     armed;
    bool     done;
    int16_t  repeat;            // 0=一次、-1=無限、N>0
    uint32_t cycle;
    uint32_t idx;
    uint32_t sent;
    uint32_t drops;
    int64_t  t0_us;             // arm 時起算
    uint32_t json_size;
    uint32_t json_mtime;
    const char *cache_state;    // "hit"／"rebuilt"／"none"／"error"
} sched_t;

static sched_t s;

// ── 小工具 ────────────────────────────────────────────────────────────
static bool stat_of(const char *path, uint32_t *size, uint32_t *mtime)
{
    struct stat st;
    if (stat(path, &st) != 0) {
        return false;
    }
    if (size != NULL) {
        *size = (uint32_t)st.st_size;
    }
    if (mtime != NULL) {
        *mtime = (uint32_t)st.st_mtime;
    }
    return true;
}

// 讀入 buf（最多 cap）；成功回 byte 數，失敗回 0。
static size_t read_file(const char *path, uint8_t *buf, size_t cap)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        return 0;
    }
    const size_t got = fread(buf, 1, cap, f);
    fclose(f);
    return got;
}

// `/data/cache/` 喺 FAT 映像可能唔存在（空目錄唔會入 image）→ 自己建一層。
static void ensure_parent_dir(const char *path)
{
    const char *slash = strrchr(path, '/');
    if (slash == NULL || slash == path) {
        return;
    }
    char dir[64];
    const size_t n = (size_t)(slash - path);
    if (n >= sizeof(dir)) {
        return;
    }
    memcpy(dir, path, n);
    dir[n] = 0;
    if (mkdir(dir, 0777) != 0 && errno != EEXIST) {
        ESP_LOGW(TAG, "cache 目錄建立失敗 %s（errno=%d）", dir, errno);
    }
}

static void write_cache(const uint8_t *blob, size_t len)
{
    ensure_parent_dir(NC_SCHED_CACHE_PATH);
    FILE *f = fopen(NC_SCHED_TMP_PATH, "wb");
    if (f == NULL) {
        ESP_LOGW(TAG, "cache 寫入開檔失敗（%s）", NC_SCHED_TMP_PATH);
        return;
    }
    const size_t put = fwrite(blob, 1, len, f);
    fclose(f);
    if (put != len) {
        ESP_LOGW(TAG, "cache 寫入唔完整（%u/%u B）", (unsigned)put, (unsigned)len);
        remove(NC_SCHED_TMP_PATH);
        return;
    }
    // 舊 cache 留一份 .bak（last-known-good），然後 tmp → 正式名。
    remove(NC_SCHED_BAK_PATH);
    (void)rename(NC_SCHED_CACHE_PATH, NC_SCHED_BAK_PATH);
    if (rename(NC_SCHED_TMP_PATH, NC_SCHED_CACHE_PATH) != 0) {
        ESP_LOGW(TAG, "cache rename 失敗（errno=%d）→ 下次開機重建", errno);
        remove(NC_SCHED_TMP_PATH);
        return;
    }
    ESP_LOGI(TAG, "cache 已更新：%s（%u B）", NC_SCHED_CACHE_PATH, (unsigned)len);
}

// ── JSON → frames → NCSCHED ───────────────────────────────────────────
static bool hex_nibble(char c, uint8_t *out)
{
    if (c >= '0' && c <= '9') { *out = (uint8_t)(c - '0'); return true; }
    if (c >= 'a' && c <= 'f') { *out = (uint8_t)(c - 'a' + 10); return true; }
    if (c >= 'A' && c <= 'F') { *out = (uint8_t)(c - 'A' + 10); return true; }
    return false;
}

// "01 14 00 00 FF"／"0x01140000FF" → bytes。bad input 回 false。
static bool parse_hex(const char *text, uint8_t *out, size_t cap, size_t *out_len)
{
    size_t n = 0;
    uint8_t hi = 0;
    bool have_hi = false;
    for (const char *p = text; *p != 0; p++) {
        const char c = *p;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == ':') {
            continue;
        }
        if (c == '0' && (p[1] == 'x' || p[1] == 'X') && !have_hi) {
            p++;
            continue;
        }
        uint8_t v = 0;
        if (!hex_nibble(c, &v)) {
            return false;
        }
        if (!have_hi) {
            hi = v;
            have_hi = true;
            continue;
        }
        if (n >= cap) {
            return false;
        }
        out[n++] = (uint8_t)((hi << 4) | v);
        have_hi = false;
    }
    if (have_hi) {                      // 單數個 hex 字元：當錯誤，唔好靜靜補 0
        return false;
    }
    *out_len = n;
    return true;
}

// 接受 123、"123"、"0x7B"（同 mp 版 _to_int 的語義：全數字 = 十進位，其餘 = 16 進位）
static bool to_u32(const cJSON *v, uint32_t *out)
{
    if (v == NULL || out == NULL) {
        return false;
    }
    if (cJSON_IsNumber(v)) {
        const double d = v->valuedouble;
        if (d < 0 || d > 4294967295.0) {
            return false;
        }
        *out = (uint32_t)d;
        return true;
    }
    if (!cJSON_IsString(v) || v->valuestring == NULL) {
        return false;
    }
    const char *str = v->valuestring;
    while (*str == ' ') {
        str++;
    }
    if (str[0] == '0' && (str[1] == 'x' || str[1] == 'X')) {
        char *end = NULL;
        const unsigned long n = strtoul(str + 2, &end, 16);
        if (end == NULL || *end != 0) {
            return false;
        }
        *out = (uint32_t)n;
        return true;
    }
    bool all_digits = (*str != 0);
    for (const char *p = str; *p != 0; p++) {
        if (*p < '0' || *p > '9') {
            all_digits = false;
            break;
        }
    }
    char *end = NULL;
    const unsigned long n = strtoul(str, &end, all_digits ? 10 : 16);
    if (end == NULL || *end != 0) {
        return false;
    }
    *out = (uint32_t)n;
    return true;
}

// 一筆 cmds → 一串整幀。回傳加了幾幀（0 = 失敗）。
static size_t add_cmds(const cJSON *cmds, uint16_t addr, uint32_t ms,
                       nc_sched_item_t *items, size_t n_items, size_t max_items,
                       uint8_t *frames, size_t *frames_used, size_t frames_cap)
{
    if (cmds == NULL) {
        return 0;
    }
    if (cJSON_IsString(cmds)) {                     // raw hex 整幀
        size_t len = 0;
        uint8_t tmp[NC_SCHED_FRAMES_MAX];
        if (!parse_hex(cmds->valuestring, tmp, sizeof(tmp), &len) ||
            len < NC_SCHED_MIN_FRAME) {
            ESP_LOGW(TAG, "raw 幀唔合法（len=%u）→ 跳過", (unsigned)len);
            return 0;
        }
        if (n_items >= max_items || *frames_used + len > frames_cap) {
            return 0;
        }
        memcpy(frames + *frames_used, tmp, len);
        items[n_items] = (nc_sched_item_t){ .ms = ms, .frame = frames + *frames_used,
                                            .len = (uint16_t)len };
        *frames_used += len;
        return 1;
    }
    // {cmd,payload} 或 [{cmd,payload}, …]
    const cJSON *list[8];
    size_t n = 0;
    const cJSON *one = NULL;
    if (cJSON_IsArray(cmds)) {
        cJSON_ArrayForEach(one, cmds) {
            if (n < sizeof(list) / sizeof(list[0])) {
                list[n++] = one;
            }
        }
    } else if (cJSON_IsObject(cmds)) {
        list[n++] = cmds;
    }
    size_t added = 0;
    for (size_t i = 0; i < n; i++) {
        const cJSON *it = list[i];
        uint32_t cmd = 0;
        if (!to_u32(cJSON_GetObjectItemCaseSensitive(it, "cmd"), &cmd)) {
            ESP_LOGW(TAG, "cmds[%u]：cmd 缺失／唔合法 → 跳過", (unsigned)i);
            continue;
        }
        uint32_t a = addr;
        const cJSON *ja = cJSON_GetObjectItemCaseSensitive(it, "addr");
        if (ja != NULL && !to_u32(ja, &a)) {
            ESP_LOGW(TAG, "cmds[%u]：addr 唔合法 → 用排程項的 addr", (unsigned)i);
            a = addr;
        }
        uint8_t payload[NC4_MAX_PAYLOAD];
        size_t plen = 0;
        const cJSON *jp = cJSON_GetObjectItemCaseSensitive(it, "payload");
        if (jp != NULL) {
            if (cJSON_IsString(jp) && jp->valuestring != NULL) {
                if (!parse_hex(jp->valuestring, payload, sizeof(payload), &plen)) {
                    ESP_LOGW(TAG, "cmds[%u]：payload hex 唔合法 → 跳過", (unsigned)i);
                    continue;
                }
            } else if (cJSON_IsArray(jp)) {
                const cJSON *b = NULL;
                cJSON_ArrayForEach(b, jp) {
                    uint32_t v = 0;
                    if (!to_u32(b, &v) || v > 255 || plen >= sizeof(payload)) {
                        plen = 0;
                        ESP_LOGW(TAG, "cmds[%u]：payload 陣列唔合法 → 跳過", (unsigned)i);
                        break;
                    }
                    payload[plen++] = (uint8_t)v;
                }
                if (plen == 0 && cJSON_GetArraySize(jp) > 0) {
                    continue;
                }
            }
        }
        uint8_t frame[NC_SCHED_FRAMES_MAX];
        const int total = nc4_pack_into(frame, sizeof(frame), (uint16_t)cmd, (uint16_t)a,
                                        payload, plen);
        if (total <= 0) {
            ESP_LOGW(TAG, "cmds[%u]：pack 失敗（cmd=0x%04X）", (unsigned)i, (unsigned)cmd);
            continue;
        }
        if (n_items + added >= max_items ||
            *frames_used + (size_t)total > frames_cap) {
            ESP_LOGW(TAG, "排程太多幀 → 只收前面 %u 幀", (unsigned)(n_items + added));
            break;
        }
        memcpy(frames + *frames_used, frame, (size_t)total);
        items[n_items + added] = (nc_sched_item_t){
            .ms = ms, .frame = frames + *frames_used, .len = (uint16_t)total };
        *frames_used += (size_t)total;
        added++;
    }
    return added;
}

// JSON 文字 → NCSCHED blob（寫入 out）。成功回 blob bytes，失敗回 0。
static size_t build_blob(const char *json, size_t json_len, uint8_t *out, size_t cap,
                         nc_sched_meta_t *meta, uint32_t *n_items_out)
{
    cJSON *root = cJSON_Parse(json);
    if (root == NULL) {
        ESP_LOGW(TAG, "schedule.json parse 失敗（%u B）", (unsigned)json_len);
        return 0;
    }
    static nc_sched_item_t items[NC_SCHED_MAX_ITEMS];
    size_t n = 0;
    size_t frames_used = 0;
    int repeat = 0;
    const cJSON *jr = cJSON_GetObjectItemCaseSensitive(root, "repeat");
    if (jr != NULL) {
        uint32_t v = 0;
        if (to_u32(jr, &v)) {
            repeat = (int)v;
        } else if (cJSON_IsNumber(jr)) {
            repeat = (int)jr->valueint;
        }
    }
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(root, "schedule");
    if (cJSON_IsArray(arr) && s.frames != NULL) {
        const cJSON *one = NULL;
        cJSON_ArrayForEach(one, arr) {
            uint32_t ms = 0;
            if (!to_u32(cJSON_GetObjectItemCaseSensitive(one, "ms"), &ms)) {
                ESP_LOGW(TAG, "排程項缺 ms → 跳過");
                continue;
            }
            uint32_t addr = NC4_ADDR_BROADCAST;
            const cJSON *ja = cJSON_GetObjectItemCaseSensitive(one, "addr");
            if (ja != NULL && !to_u32(ja, &addr)) {
                ESP_LOGW(TAG, "排程項 addr 唔合法 → 用 FF");
                addr = NC4_ADDR_BROADCAST;
            }
            const size_t before = n;
            n += add_cmds(cJSON_GetObjectItemCaseSensitive(one, "cmds"), (uint16_t)addr,
                          ms, items, n, NC_SCHED_MAX_ITEMS, s.frames, &frames_used,
                          NC_SCHED_FRAMES_MAX);
            if (n == before) {
                ESP_LOGW(TAG, "排程項 +%u ms：冇有效 cmds → 跳過", (unsigned)ms);
            }
        }
    }
    cJSON_Delete(root);
    // ms 升序（插入排序：n ≤ 64，夠快而且穩定）
    for (size_t i = 1; i < n; i++) {
        const nc_sched_item_t key = items[i];
        size_t j = i;
        while (j > 0 && items[j - 1].ms > key.ms) {
            items[j] = items[j - 1];
            j--;
        }
        items[j] = key;
    }
    meta->repeat = (int16_t)((repeat < -1) ? -1 : repeat);
    const size_t blob = nc_sched_encode(out, cap, meta, items, n);
    if (blob == 0) {
        ESP_LOGW(TAG, "NCSCHED encode 失敗（n=%u、frames=%u B）", (unsigned)n,
                 (unsigned)frames_used);
        return 0;
    }
    *n_items_out = (uint32_t)n;
    return blob;
}

// ── 開機掃描：cache 命中就用，否則 parse ＋ 重建 ───────────────────────
static void schedule_load(void)
{
    s.armed = false;
    s.done = false;
    s.idx = 0;
    s.cycle = 0;
    s.sent = 0;
    s.drops = 0;
    s.cache_state = "none";

    uint32_t jsize = 0, jmtime = 0;
    if (!stat_of(NC_SCHED_JSON_PATH, &jsize, &jmtime)) {
        // 第一次啟動：產生空範本（同 mp 版一樣），之後用戶填好再重開機。
        ensure_parent_dir(NC_SCHED_JSON_PATH);
        FILE *f = fopen(NC_SCHED_JSON_PATH, "wb");
        if (f != NULL) {
            (void)fwrite(TEMPLATE, 1, sizeof(TEMPLATE) - 1, f);
            fclose(f);
            ESP_LOGI(TAG, "首次啟動：已產生空範本 %s", NC_SCHED_JSON_PATH);
        } else {
            ESP_LOGW(TAG, "冇 %s，而且建立範本失敗", NC_SCHED_JSON_PATH);
        }
        return;
    }
    s.json_size = jsize;
    s.json_mtime = jmtime;

    // ① cache：只信 header 標記的來源版本；CRC／結構全部由 decode 驗。
    uint32_t csize = 0;
    bool hit = false;
    if (s.blob != NULL && stat_of(NC_SCHED_CACHE_PATH, &csize, NULL) && csize <= NC_SCHED_BLOB_MAX) {
        const size_t got = read_file(NC_SCHED_CACHE_PATH, s.blob, NC_SCHED_BLOB_MAX);
        if (got == csize &&
            nc_sched_decode(s.blob, got, &s.view) == ESP_OK &&
            s.view.meta.src_size == jsize && s.view.meta.src_mtime == jmtime) {
            hit = true;
        } else if (got > 0) {
            ESP_LOGW(TAG, "cache 唔可用（size %u、來源 %u/%u vs JSON %u/%u）→ 重建",
                     (unsigned)got, (unsigned)s.view.meta.src_size,
                     (unsigned)s.view.meta.src_mtime, (unsigned)jsize, (unsigned)jmtime);
        }
    }

    if (!hit) {
        static uint8_t json[NC_SCHED_JSON_MAX + 1];
        const size_t got = read_file(NC_SCHED_JSON_PATH, json, NC_SCHED_JSON_MAX);
        if (got == 0) {
            ESP_LOGW(TAG, "讀 %s 失敗 → idle", NC_SCHED_JSON_PATH);
            return;
        }
        json[got] = 0;
        nc_sched_meta_t meta = { .repeat = 0, .src_size = jsize, .src_mtime = jmtime };
        uint32_t n_items = 0;
        const size_t blob = build_blob((const char *)json, got, s.blob, NC_SCHED_BLOB_MAX,
                                       &meta, &n_items);
        if (blob == 0) {
            s.cache_state = "error";
            ESP_LOGW(TAG, "schedule 建立失敗 → idle（JSON 仍然係權威）");
            return;
        }
        if (nc_sched_decode(s.blob, blob, &s.view) != ESP_OK) {
            s.cache_state = "error";
            ESP_LOGW(TAG, "NCSCHED 自檢失敗（encode 完 decode 唔過）→ idle");
            return;
        }
        write_cache(s.blob, blob);
        s.cache_state = "rebuilt";
    } else {
        s.cache_state = "hit";
    }

    s.repeat = s.view.meta.repeat;
    s.armed = (s.view.n_items > 0);
    s.t0_us = esp_timer_get_time();
    ESP_LOGI(TAG, "排程 %s：%u 筆、repeat=%d、來源 %u B／mtime %u、cache=%s",
             s.armed ? "armed" : "empty（idle）", (unsigned)s.view.n_items,
             (int)s.repeat, (unsigned)s.json_size, (unsigned)s.json_mtime, s.cache_state);
    for (size_t i = 0; i < s.view.n_items && i < 8; i++) {
        const uint8_t *f = NULL;
        size_t len = 0;
        if (nc_sched_item_frame(&s.view, i, &f, &len) == ESP_OK && len >= 7) {
            const uint16_t addr = (uint16_t)(f[3] | (f[4] << 8));
            const uint16_t cmd = (uint16_t)(f[5] | (f[6] << 8));
            ESP_LOGI(TAG, "  [%u] +%u ms → 0x%04X cmd=0x%04X %u B", (unsigned)i,
                     (unsigned)nc_sched_item_ms(&s.view, i), addr, cmd, (unsigned)len);
        }
    }
}

// ── 任務本體 ──────────────────────────────────────────────────────────
static esp_err_t sched_start(const nc_task_res_view_t *res, int nres)
{
    (void)res;
    (void)nres;
    memset(&s, 0, sizeof(s));
    s.blob = (uint8_t *)heap_caps_malloc(NC_SCHED_BLOB_MAX,
                                         MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s.frames = (uint8_t *)heap_caps_malloc(NC_SCHED_FRAMES_MAX,
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (s.blob == NULL || s.frames == NULL) {
        // 冇 PSRAM 的板：退 internal（排程檔細，唔值得因為冇 PSRAM 就唔做）
        if (s.blob == NULL) {
            s.blob = (uint8_t *)malloc(NC_SCHED_BLOB_MAX);
        }
        if (s.frames == NULL) {
            s.frames = (uint8_t *)malloc(NC_SCHED_FRAMES_MAX);
        }
    }
    if (s.blob == NULL || s.frames == NULL) {
        ESP_LOGE(TAG, "緩衝配置失敗（blob %u B、frames %u B）→ 排程停用",
                 (unsigned)NC_SCHED_BLOB_MAX, (unsigned)NC_SCHED_FRAMES_MAX);
        return ESP_ERR_NO_MEM;
    }
    schedule_load();
    return ESP_OK;
}

static void sched_tick(void *arg)
{
    (void)arg;
    if (!s.armed || s.done) {
        return;
    }
    if (!stat_of(NC_SCHED_JSON_PATH, NULL, NULL)) {
        // 檔案被刪：排程即刻失效（用戶刪檔 = 取消），唔好靜靜照跑舊 cache。
        ESP_LOGW(TAG, "%s 已不存在 → 排程停用", NC_SCHED_JSON_PATH);
        s.armed = false;
        return;
    }
    if (s.bus == NULL) {
        return;
    }
    const uint32_t now_ms = (uint32_t)((esp_timer_get_time() - s.t0_us) / 1000);
    while (s.idx < s.view.n_items) {
        const uint32_t due = nc_sched_item_ms(&s.view, s.idx);
        if (due > now_ms) {
            break;
        }
        const uint8_t *frame = NULL;
        size_t len = 0;
        if (nc_sched_item_frame(&s.view, s.idx, &frame, &len) == ESP_OK) {
            if (nc4_bus_push(s.bus, frame, len) == ESP_OK) {
                s.sent++;
                nc4_bus_kick(s.bus);
            } else {
                s.drops++;
                ESP_LOGW(TAG, "item %u（+%u ms）push 失敗（bus 滿）→ 丟",
                         (unsigned)s.idx, (unsigned)due);
            }
        }
        s.idx++;
    }
    if (s.idx >= s.view.n_items) {
        s.cycle++;
        const bool again = (s.repeat < 0) || (s.repeat > 0 && s.cycle < (uint32_t)s.repeat);
        if (again) {
            s.idx = 0;
            s.t0_us = esp_timer_get_time();
        } else {
            s.done = true;
            ESP_LOGI(TAG, "排程完成（%u cycle、共 %u 筆、sent=%u drops=%u）",
                     (unsigned)s.cycle, (unsigned)s.view.n_items, (unsigned)s.sent,
                     (unsigned)s.drops);
        }
    }
}

static size_t sched_status_json(char *out, size_t cap)
{
    if (out == NULL || cap == 0) {
        return 0;
    }
    const uint32_t t_ms = s.t0_us ? (uint32_t)((esp_timer_get_time() - s.t0_us) / 1000) : 0;
    const int n = snprintf(out, cap,
                           "{\"armed\":%d,\"n\":%u,\"repeat\":%d,\"idx\":%u,\"cycle\":%u,"
                           "\"sent\":%u,\"drops\":%u,\"done\":%d,\"t_ms\":%u,"
                           "\"cache\":\"%s\",\"json\":%u,\"bus\":%d}",
                           s.armed ? 1 : 0, (unsigned)s.view.n_items, (int)s.repeat,
                           (unsigned)s.idx, (unsigned)s.cycle, (unsigned)s.sent,
                           (unsigned)s.drops, s.done ? 1 : 0, (unsigned)t_ms,
                           s.cache_state ? s.cache_state : "?", (unsigned)s.json_size,
                           (s.bus != NULL) ? 1 : 0);
    return (n > 0 && (size_t)n < cap) ? (size_t)n : 0;
}

size_t nc_schedule_json(char *out, size_t cap)
{
    return sched_status_json(out, cap);
}

esp_err_t nc_schedule_bind_bus(nc4_bus_handle_t bus)
{
    s.bus = bus;
    ESP_LOGI(TAG, "sched 虛擬線：%s", (bus != NULL) ? "已綁定" : "未綁定（排程唔會送出）");
    return ESP_OK;
}

static const nc_task_provide_t s_provides[] = {
    { .name = "sched.status", .kind = NC_PROVIDE_JSON,
      .desc = "定時排程：armed／筆數／已送／cache 狀態", .json = sched_status_json },
};

static const nc_task_loop_t s_loops[] = {
    {
        // 1 ms 一 tick：排程精度 ≈1–2 ms。唔用 10 ms —— MODE_SET 的對齊要靠它。
        .name = "schedule",
        .fn = sched_tick,
        .stack = 3072,
        .prio = NC_PRIO_OTHERS_MAX,
        .core = NC_TASK_CORE_ANY,     // 由 tasks.json affinity 決定（建議同 decode0 同核）
        .layer = 4,
        .period_ms = 1,
    },
};

static const nc_task_t s_task = {
    .name = "schedule",
    .kind = NC_TASK_NORMAL,
    .level = 4,
    .order = 60,
    .on_start = sched_start,
    .provides = s_provides,
    .nprovides = (int)(sizeof(s_provides) / sizeof(s_provides[0])),
    .loops = s_loops,
    .nloops = 1,
};

NC_TASK_AUTO_REG(schedule, &s_task);
