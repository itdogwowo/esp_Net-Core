#include "nc_hw.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/queue.h"

static const char *TAG = "nc_hw";

// ── 容量：有幾多用幾多（2026-12-05）────────────────────────────
//
// 舊版係「固定 32 格 × 552 B」＋「固定 64 條 claim」，即使全機只有一個
// resource 都用咗 17.6 KB。現在：
//   · resource：一個 owner 一個 node（heap），snapshot 容量由 register 宣告，
//     2 × snap_max 一次配。冇 register = 0 B。
//   · claim：開機期間按需倍增，B08 之後 nc_hw_freeze() 收縮到實際條數並關閘。
//   · 加減資源＝改 config ＋重啟（runtime 冇 add/remove 路徑），所以呢兩張表
//     唔需要 free/grow API；reset 只係測試用。
//
// 名字契約：name／owner／label **只存指標，唔會複製**。呼叫端要傳字面量或者
// config 擁有的字串（生命週期＝程式）；臨時 buffer（stack 上 char[]）唔可以傳。

typedef struct hw_res {
    struct hw_res *next;
    const char    *name;      // 字面量（見上面的契約）
    QueueHandle_t  q;
    _Atomic uint32_t seq;
    uint16_t       len[2];
    uint16_t       cap;       // 每個 snapshot buffer 幾多 B（0 = 唔發佈 snapshot）
    uint8_t       *buf[2];    // 2 × cap；register 時一次配
} hw_res_t;

typedef struct {
    int16_t     pin;
    uint8_t     flags;
    uint8_t     pad;
    const char *owner;        // 字面量
    const char *label;        // 字面量或 config 擁有的字串
} hw_claim_t;                 // 12 B（舊版 56 B：兩個 24 B 副本）

static hw_res_t   *s_res_head;
static hw_res_t  **s_res_tail = &s_res_head;
static hw_claim_t *s_claim;
static int         s_nclaims;
static int         s_claim_cap;
static int         s_nres;
static bool        s_ok = true;
static bool        s_inited;
static bool        s_closed;   // freeze 之後唔再接受 register／claim

static hw_res_t *find(const char *name)
{
    if (name == NULL) {
        return NULL;
    }
    for (hw_res_t *r = s_res_head; r != NULL; r = r->next) {
        if (strcmp(r->name, name) == 0) {
            return r;
        }
    }
    return NULL;
}

static void res_free(hw_res_t *r)
{
    if (r == NULL) {
        return;
    }
    if (r->q != NULL) {
        vQueueDelete(r->q);
    }
    heap_caps_free(r->buf[0]);
    heap_caps_free(r->buf[1]);
    heap_caps_free(r);
}

// claim 表擴充（開機期間用）；freeze 之後唔會再叫。
static bool claim_reserve(int need)
{
    if (need <= s_claim_cap) {
        return true;
    }
    if (need > NC_HW_CLAIM_MAX) {
        ESP_LOGE(TAG, "claim 超過防呆上限 %d（要 %d 條）→ 拒絕", NC_HW_CLAIM_MAX, need);
        s_ok = false;
        return false;
    }
    int cap = (s_claim_cap > 0) ? s_claim_cap : 8;
    while (cap < need) {
        cap *= 2;
    }
    if (cap > NC_HW_CLAIM_MAX) {
        cap = NC_HW_CLAIM_MAX;
    }
    hw_claim_t *p = heap_caps_realloc(s_claim, (size_t)cap * sizeof(*p),
                                      MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (p == NULL) {
        ESP_LOGE(TAG, "claim 表擴充失敗（%d 條）", cap);
        s_ok = false;
        return false;
    }
    s_claim = p;
    s_claim_cap = cap;
    return true;
}

esp_err_t nc_hw_init(size_t claim_cap)
{
    if (s_inited) {
        return ESP_OK;
    }
    s_res_head = NULL;
    s_res_tail = &s_res_head;
    s_claim = NULL;
    s_nclaims = 0;
    s_claim_cap = 0;
    s_nres = 0;
    s_closed = false;
    s_ok = true;
    s_inited = true;
    // 容量只係 hint：0 = 第一次 claim 才配（開機掃描完就知實際數字）。
    if (claim_cap > 0 && !claim_reserve((int)claim_cap)) {
        s_inited = false;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void nc_hw_reset(void)
{
    hw_res_t *r = s_res_head;
    while (r != NULL) {
        hw_res_t *next = r->next;
        res_free(r);
        r = next;
    }
    s_res_head = NULL;
    s_res_tail = &s_res_head;
    if (s_claim != NULL) {
        heap_caps_free(s_claim);
    }
    s_claim = NULL;
    s_nclaims = 0;
    s_claim_cap = 0;
    s_nres = 0;
    s_ok = true;
    s_inited = false;
    s_closed = false;
}

esp_err_t nc_hw_register(const char *name, size_t snap_max)
{
    if (!s_inited) {
        (void)nc_hw_init(0);
    }
    if (s_closed) {
        // 加減資源＝改 config ＋重啟；boot 之後仲有人 register = 程式 bug，要大聲。
        ESP_LOGE(TAG, "boot 已 freeze，遲來的 register 被拒絕：%s",
                 (name != NULL) ? name : "(null)");
        return ESP_ERR_INVALID_STATE;
    }
    if (name == NULL || name[0] == '\0' || strlen(name) >= NC_HW_NAME_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    if (snap_max > NC_HW_SNAP_MAX) {
        ESP_LOGE(TAG, "resource %s：snap_max %u > 上限 %u", name,
                 (unsigned)snap_max, (unsigned)NC_HW_SNAP_MAX);
        return ESP_ERR_INVALID_ARG;
    }
    if (find(name) != NULL) {
        ESP_LOGE(TAG, "resource 重名：%s", name);
        return ESP_ERR_INVALID_STATE;
    }
    if (s_nres >= NC_HW_MAX) {
        ESP_LOGE(TAG, "resource 超過防呆上限 %d → %s 拒絕", NC_HW_MAX, name);
        return ESP_ERR_NO_MEM;
    }

    hw_res_t *r = heap_caps_calloc(1, sizeof(*r), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (r == NULL) {
        ESP_LOGE(TAG, "resource %s：node 配不到（%u B）", name, (unsigned)sizeof(*r));
        return ESP_ERR_NO_MEM;
    }
    r->q = xQueueCreate(NC_HW_CMD_MAX, sizeof(nc_hw_cmd_t));
    if (r->q == NULL) {
        ESP_LOGE(TAG, "resource %s：queue 建立失敗", name);
        heap_caps_free(r);
        return ESP_ERR_NO_MEM;
    }
    if (snap_max > 0) {
        r->buf[0] = heap_caps_malloc(snap_max, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        r->buf[1] = heap_caps_malloc(snap_max, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (r->buf[0] == NULL || r->buf[1] == NULL) {
            ESP_LOGE(TAG, "resource %s：snapshot %u B ×2 配不到", name, (unsigned)snap_max);
            res_free(r);
            return ESP_ERR_NO_MEM;
        }
        r->cap = (uint16_t)snap_max;
    }
    r->name = name;

    *s_res_tail = r;             // 保持登記次序（status 輸出穩定）
    s_res_tail = &r->next;
    s_nres++;
    ESP_LOGI(TAG, "resource 登記：%s（node %u B，snapshot %u B ×2）", name,
             (unsigned)sizeof(*r), (unsigned)snap_max);
    return ESP_OK;
}

void nc_hw_freeze(void)
{
    if (!s_inited || s_closed) {
        return;
    }
    s_closed = true;
    // 收縮到實際條數：boot 期間倍增係為咗唔知總數；freeze 之後唔會再加。
    if (s_nclaims == 0) {
        if (s_claim != NULL) {
            heap_caps_free(s_claim);
            s_claim = NULL;
        }
        s_claim_cap = 0;
    } else if (s_claim_cap != s_nclaims) {
        hw_claim_t *p = heap_caps_realloc(s_claim, (size_t)s_nclaims * sizeof(*p),
                                          MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (p != NULL) {
            s_claim = p;
            s_claim_cap = s_nclaims;
        } else {
            ESP_LOGW(TAG, "claim 收縮失敗：維持 %d 格（實際 %d）", s_claim_cap, s_nclaims);
        }
    }
    ESP_LOGI(TAG, "freeze：resources %d、claims %d（%d B）", s_nres, s_nclaims,
             s_nclaims * (int)sizeof(hw_claim_t));
}

bool nc_hw_recv(const char *name, nc_hw_cmd_t *cmd, uint32_t timeout_ms)
{
    hw_res_t *r = find(name);
    if (r == NULL || cmd == NULL) {
        return false;
    }
    return xQueueReceive(r->q, cmd, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

esp_err_t nc_hw_send(const char *name, const nc_hw_cmd_t *cmd)
{
    hw_res_t *r = find(name);
    if (r == NULL || cmd == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
    if (xQueueSend(r->q, cmd, 0) != pdTRUE) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

esp_err_t nc_hw_publish(const char *name, const void *data, size_t len)
{
    hw_res_t *r = find(name);
    if (r == NULL || data == NULL || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (r->cap == 0) {
        // 冇宣告 snapshot 容量就唔會靜靜當成功（鐵律 9）。
        ESP_LOGE(TAG, "resource %s 未宣告 snapshot 容量 → 唔發佈", name);
        return ESP_ERR_INVALID_STATE;
    }
    if (len > r->cap) {
        ESP_LOGE(TAG, "snapshot 太大（%u > %u）：%s", (unsigned)len,
                 (unsigned)r->cap, name);
        return ESP_ERR_INVALID_SIZE;
    }
    const uint32_t s = atomic_load_explicit(&r->seq, memory_order_relaxed);
    atomic_store_explicit(&r->seq, s + 1, memory_order_release);   // odd = writing
    // 兩個 buffer 輪替：s 每次 +2；第一個 publish 寫 idx 1，第二個寫 0。
    const int idx = (int)(((s >> 1) + 1u) & 1u);
    memcpy(r->buf[idx], data, len);
    r->len[idx] = (uint16_t)len;
    atomic_store_explicit(&r->seq, s + 2, memory_order_release);   // even = stable
    return ESP_OK;
}

size_t nc_hw_snapshot(const char *name, void *out, size_t cap)
{
    hw_res_t *r = find(name);
    if (r == NULL || out == NULL || cap == 0 || r->cap == 0) {
        return 0;
    }
    for (int tries = 0; tries < 8; tries++) {
        const uint32_t s1 = atomic_load_explicit(&r->seq, memory_order_acquire);
        if (s1 & 1u) {
            continue;
        }
        const int idx = (int)((s1 >> 1) & 1u);
        const size_t n = r->len[idx];
        const size_t c = (n < cap) ? n : cap;
        memcpy(out, r->buf[idx], c);
        const uint32_t s2 = atomic_load_explicit(&r->seq, memory_order_acquire);
        if (s1 == s2) {
            return c;
        }
    }
    return 0;
}

bool nc_hw_reserved(int pin)
{
#if CONFIG_IDF_TARGET_ESP32S3
    // N16R8：26–32 flash、33–37 octal PSRAM；19/20 USB；43/44 console；0/3/45/46 strapping。
    if (pin >= 26 && pin <= 37) {
        return true;
    }
    if (pin == 19 || pin == 20 || pin == 43 || pin == 44) {
        return true;
    }
    if (pin == 0 || pin == 3 || pin == 45 || pin == 46) {
        return true;
    }
#endif
    return pin < 0;
}

esp_err_t nc_hw_claim(int pin, const char *owner, const char *label, uint32_t flags)
{
    if (!s_inited) {
        (void)nc_hw_init(0);
    }
    if (s_closed) {
        ESP_LOGE(TAG, "boot 已 freeze，遲來的 claim 被拒絕：pin %d（%s）", pin,
                 (owner != NULL) ? owner : "?");
        return ESP_ERR_INVALID_STATE;
    }
    if (pin < 0 || owner == NULL || owner[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    if (nc_hw_reserved(pin)) {
        ESP_LOGE(TAG, "claim pin %d（%s）→ 保留腳位，拒絕", pin, owner);
        s_ok = false;
        return ESP_ERR_INVALID_STATE;
    }
    if (flags == 0) {
        flags = NC_HW_CLAIM_WRITE;
    }
    for (int i = 0; i < s_nclaims; i++) {
        if (s_claim[i].pin != pin) {
            continue;
        }
        if ((s_claim[i].flags & NC_HW_CLAIM_WRITE) && (flags & NC_HW_CLAIM_WRITE) &&
            strcmp(s_claim[i].owner, owner) != 0) {
            ESP_LOGE(TAG, "claim pin %d 衝突：%s 已寫，%s 再寫",
                     pin, s_claim[i].owner, owner);
            s_ok = false;
            return ESP_ERR_INVALID_STATE;
        }
    }
    if (!claim_reserve(s_nclaims + 1)) {
        return ESP_ERR_NO_MEM;
    }
    hw_claim_t *c = &s_claim[s_nclaims++];
    c->pin = (int16_t)pin;
    c->owner = owner;
    c->label = (label != NULL) ? label : "";
    c->flags = (uint8_t)flags;
    return ESP_OK;
}

bool nc_hw_claim_ok(void)
{
    return s_ok;
}

bool nc_hw_pin_claimed_by_other(int pin, const char *owner)
{
    for (int i = 0; i < s_nclaims; i++) {
        if (s_claim[i].pin != pin) {
            continue;
        }
        if (owner == NULL || strcmp(s_claim[i].owner, owner) != 0) {
            return true;
        }
    }
    return false;
}

size_t nc_hw_json(char *out, size_t cap)
{
    if (out == NULL || cap == 0) {
        return 0;
    }
    size_t off = 0;
    off += (size_t)snprintf(out + off, (off < cap) ? cap - off : 0,
                            "{\"resources\":{");
    bool first = true;
    for (hw_res_t *r = s_res_head; r != NULL; r = r->next) {
        off += (size_t)snprintf(out + off, (off < cap) ? cap - off : 0,
                                "%s\"%s\":%u", first ? "" : ",",
                                r->name, (unsigned)uxQueueMessagesWaiting(r->q));
        first = false;
    }
    off += (size_t)snprintf(out + off, (off < cap) ? cap - off : 0,
                            "},\"claims\":[");
    for (int i = 0; i < s_nclaims; i++) {
        off += (size_t)snprintf(out + off, (off < cap) ? cap - off : 0,
                                "%s{\"pin\":%d,\"owner\":\"%s\",\"label\":\"%s\","
                                "\"flags\":%u}",
                                (i == 0) ? "" : ",",
                                (int)s_claim[i].pin, s_claim[i].owner,
                                s_claim[i].label, (unsigned)s_claim[i].flags);
    }
    off += (size_t)snprintf(out + off, (off < cap) ? cap - off : 0, "]}");
    return (off < cap) ? off : cap;
}
