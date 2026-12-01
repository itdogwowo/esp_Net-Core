// NC4 出口登記表（純邏輯、零 IDF 依賴，所以 host 都跑得）。
//
// 呢個檔案只做三件事：驗名、記名、交幀。唔建立 bus、唔配記憶體、唔開任務。
// 佢唔知道咩叫 CDC／UART／TCP —— 嗰啲名字同函式由 boot 時的 transport 自己送上門。

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "nc4_link.h"

#if defined(ESP_PLATFORM)
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_heap_caps.h"
#include "esp_log.h"

static const char *TAG = "nc4_link";
#endif

// 計數會被兩個核同時改（decode0 / decode1 都可以轉寄）；但係邊際用原子操作。
// MSVC 沒有 __atomic_*，用 Interlocked；其他（GCC/Clang）用 builtin。
#if defined(_MSC_VER)
#include <intrin.h>
#define LINK_ADD(p, v)   ((void)_InterlockedExchangeAdd((volatile long *)(p), (long)(v)))
#define LINK_LOAD(p)     (*(const volatile uint32_t *)(p))
#define LINK_STORE(p, v) ((void)_InterlockedExchange((volatile long *)(p), (long)(v)))
#else
#define LINK_ADD(p, v)   ((void)__atomic_add_fetch((p), (v), __ATOMIC_RELAXED))
#define LINK_LOAD(p)     __atomic_load_n((p), __ATOMIC_RELAXED)
#define LINK_STORE(p, v) ((void)__atomic_store_n((p), (v), __ATOMIC_RELAXED))
#endif

// 半雙工回音：每條線記住最後 N 個「我自己送出去」的幀（指紋 = 長度＋CRC 欄）。
// N=2 足夠 any stop-and-wait 與小 pipeline（本專案 OTA 是逐 chunk 等 ACK）。
// 不用時間窗：帧本身已經係唯一身份，時間窗只會令慢速線（115200）漏掉回音。
#define NC4_LINK_ECHO_MAX 2

// 半雙工 TX queue：frame 複本住 PSRAM（正常用量 2 格；唔夠就 internal）。
// 呢個係「唯一跨核接口」——producer 只 enqueue，echo 表由 owner task 私有。
#define NC4_LINK_FRAME_MAX  (9 + 8192 + 4)
#define NC4_LINK_TX_DEPTH   2
// 轉寄 staging：路由表有轉寄出口時開機申請（4 格；每格放得落完整最大幀）。
// 用 PSRAM：慢一點但容量足，source／destination 兩邊都唔會互相阻塞。
#define NC4_LINK_TXQ_FWD_DEPTH 4

#if defined(ESP_PLATFORM)
typedef struct {
    uint16_t len;
    uint8_t  data[NC4_LINK_FRAME_MAX];
} nc4_link_tx_t;
#endif

typedef struct {
    uint32_t crc;      // 幀尾 CRC32 欄（原樣，不重算）
    uint16_t len;      // 整幀長度
} nc4_echo_t;

typedef struct {
    char name[NC4_LINK_NAME_MAX];
    nc4_link_write_fn write;
    void *arg;
    uint32_t frames;       // 成功交出的幀數
    uint32_t bytes;        // 成功交出的 bytes
    uint32_t drops;        // 短送／錯誤（整幀沒有交給對方）
    int32_t  last_err;     // 最後一次失敗的 esp_err_t（0 = 未失敗過）
    bool     echo_on;      // 半雙工回音抑制（opt-in）
    uint8_t  echo_n;       // 已記錄幾個（<= NC4_LINK_ECHO_MAX）
    nc4_echo_t echo_q[NC4_LINK_ECHO_MAX];
    int      owner_core;   // echo 線的 owner（task/table 只在這核）；-1 = 未指定
    int16_t  tx_depth;     // queue 深度（0 = 冇 queue，同步寫入）；host build 都要有
    bool     tx_started;   // owner TX task 已啟動（安排階段 false；nc_task_boot 之後 true）
#if defined(ESP_PLATFORM)
    // echo 線：單核 TX task＋有界 queue；echo_q 只由 owner task 寫／filter 讀。
    QueueHandle_t tx_q;
    QueueHandle_t free_q;
    nc4_link_tx_t *tx_buf;
    TaskHandle_t tx_task;
    // fallback（冇 owner／queue 建不到）：用鎖；正常唔會行。
    SemaphoreHandle_t tx_mtx;
#endif
} nc4_link_t;

static nc4_link_t s_links[NC4_LINK_MAX];
static int s_count;
static uint32_t s_echo_drops;   // 被認出是回音而丟棄的幀數（STATUS 可觀察）

static bool name_ok(const char *name)
{
    if (name == NULL || name[0] == '\0') {
        return false;
    }
    // 太長就拒絕，唔截斷：截斷會令 "UART1" 同 "UART2" 靜靜變成同一條。
    return strlen(name) < NC4_LINK_NAME_MAX;
}

static nc4_link_t *find(const char *name)
{
    if (name == NULL) {
        return NULL;
    }
    for (int i = 0; i < s_count; i++) {
        if (strcmp(s_links[i].name, name) == 0) {
            return &s_links[i];
        }
    }
    return NULL;
}

// 最小幀長（9 B 表頭 + 4 B CRC32）。刻意唔 include nc4.h：這個檔的契約是
// 「只靠 esp_err.h + libc」，host 測試才可以直接編它（見 link_test/run.sh）。
#define NC4_LINK_MIN_FRAME (9 + 4)

// 幀指紋：尾 4 B 的 CRC32 欄（同 parser 驗證的是同一個值）。唔重算，只讀。
static uint32_t frame_tail_crc(const uint8_t *f, size_t len)
{
    const size_t o = len - 4;
    return (uint32_t)f[o] | ((uint32_t)f[o + 1] << 8) |
           ((uint32_t)f[o + 2] << 16) | ((uint32_t)f[o + 3] << 24);
}

// 記住「這一幀是我送出去的」。只記整幀成功交出的（短送／錯誤的半幀不會回音成完整幀）。
static void echo_record(nc4_link_t *l, const uint8_t *frame, size_t len)
{
    if (l == NULL || !l->echo_on || len < NC4_LINK_MIN_FRAME || len > 0xFFFFu) {
        return;
    }
    if (l->echo_n >= NC4_LINK_ECHO_MAX) {
        // 滿了丟最舊的（FIFO）；寧可漏一次回音，也不可以覆蓋最近那一幀。
        for (uint8_t i = 1; i < NC4_LINK_ECHO_MAX; i++) {
            l->echo_q[i - 1] = l->echo_q[i];
        }
        l->echo_n = NC4_LINK_ECHO_MAX - 1;
    }
    l->echo_q[l->echo_n].crc = frame_tail_crc(frame, len);
    l->echo_q[l->echo_n].len = (uint16_t)len;
    l->echo_n++;
}

#if defined(ESP_PLATFORM)
// 只喺 owner core 跑：write＋echo record＋stats 全部單核，echo_q 唔會跨核。
static void link_tx_task(void *arg)
{
    nc4_link_t *l = (nc4_link_t *)arg;
    for (;;) {
        nc4_link_tx_t *b = NULL;
        if (xQueueReceive(l->tx_q, &b, portMAX_DELAY) != pdTRUE || b == NULL) {
            continue;
        }
        const int w = l->write(l->arg, b->data, b->len);
        if (w < 0) {
            LINK_ADD(&l->drops, 1u);
            LINK_STORE(&l->last_err, (int32_t)ESP_FAIL);
        } else if ((size_t)w != b->len) {
            LINK_ADD(&l->drops, 1u);
            LINK_STORE(&l->last_err, (int32_t)ESP_ERR_TIMEOUT);
        } else {
            LINK_ADD(&l->frames, 1u);
            LINK_ADD(&l->bytes, (uint32_t)b->len);
            echo_record(l, b->data, b->len);
        }
        (void)xQueueSend(l->free_q, &b, 0);
    }
}
// 「安排階段」：只配置 queue／buffer／owner core，**唔建 task**。
// depth：echo 線 2 格就夠；轉寄 staging 用 4 格（開機按路由表決定）。
// task 由 link_txq_start() 在 nc_task_boot() 之後才建立（同 UART producer 一樣：
// decode／planner 未起之前唔應該有 runtime task 搶 CPU）。
static bool link_txq_prepare(nc4_link_t *l, int depth)
{
    if (l->tx_q != NULL) {
        return true;
    }
    if (l->owner_core < 0) {
        return false;
    }
    if (depth <= 0) {
        depth = NC4_LINK_TX_DEPTH;
    }
    if (depth > 8) {
        depth = 8;
    }

    QueueHandle_t tq = xQueueCreate((UBaseType_t)depth, sizeof(nc4_link_tx_t *));
    QueueHandle_t fq = xQueueCreate((UBaseType_t)depth, sizeof(nc4_link_tx_t *));
    nc4_link_tx_t *buf = (nc4_link_tx_t *)heap_caps_malloc(
        sizeof(nc4_link_tx_t) * (size_t)depth, MALLOC_CAP_SPIRAM);
    const char *where = "PSRAM";
    if (buf == NULL) {
        buf = (nc4_link_tx_t *)heap_caps_malloc(
            sizeof(nc4_link_tx_t) * (size_t)depth, MALLOC_CAP_INTERNAL);
        where = "internal";
    }
    if (tq == NULL || fq == NULL || buf == NULL) {
        ESP_LOGW(TAG, "%s：TX queue 建不到（%d 格）→ 沿用同步寫入", l->name, depth);
        if (tq != NULL) { vQueueDelete(tq); }
        if (fq != NULL) { vQueueDelete(fq); }
        if (buf != NULL) { heap_caps_free(buf); }
        return false;
    }
    for (int i = 0; i < depth; i++) {
        nc4_link_tx_t *b = &buf[i];
        (void)xQueueSend(fq, &b, 0);
    }
    l->tx_q = tq;
    l->free_q = fq;
    l->tx_buf = buf;
    l->tx_depth = (int16_t)depth;
    l->tx_task = NULL;              // 未啟動；link_txq_start() 才建 task
    l->tx_started = false;
    ESP_LOGI(TAG, "%s：TX queue 準備好 %d 格 × %u B（%s，core %d；task 等 nc_task_boot 之後）",
             l->name, depth, (unsigned)sizeof(nc4_link_tx_t), where, l->owner_core);
    return true;
}

// 「啟動階段」：所有欄位已安排妥當之後，才建立 owner TX task。
// 失敗就整組拆返（唔留半套），返回 false 讓呼叫端 fallback 同步寫入。
static bool link_txq_start(nc4_link_t *l)
{
    if (l->tx_q == NULL || l->tx_depth <= 0) {
        return false;
    }
    if (l->tx_task != NULL) {
        return true;                // 已啟動
    }
    if (xTaskCreatePinnedToCore(link_tx_task, l->name, 3072, l, 3,
                                &l->tx_task, l->owner_core) != pdPASS) {
        ESP_LOGW(TAG, "%s：TX task 建立失敗 → 拆返 queue，沿用同步寫入", l->name);
        l->tx_task = NULL;
        vQueueDelete(l->tx_q);
        vQueueDelete(l->free_q);
        heap_caps_free(l->tx_buf);
        l->tx_q = NULL;
        l->free_q = NULL;
        l->tx_buf = NULL;
        l->tx_depth = 0;
        l->tx_started = false;
        return false;
    }
    l->tx_started = true;
    ESP_LOGI(TAG, "%s：TX task 啟動（core %d、queue %d 格 × %u B）", l->name,
             l->owner_core, (int)l->tx_depth, (unsigned)sizeof(nc4_link_tx_t));
    return true;
}

// 全部已準備的 link TX task 一次過啟動；呼叫點：main.c 喺 nc_task_boot() 之後。
void nc4_link_start_txq_all(void)
{
    int started = 0;
    for (int i = 0; i < s_count; i++) {
        nc4_link_t *l = &s_links[i];
        if (l->tx_task != NULL || l->tx_depth <= 0) {
            continue;
        }
        if (link_txq_start(l)) {
            started++;
        }
    }
    if (started > 0) {
        ESP_LOGI(TAG, "link TX task：%d 條已啟動（安排階段只準備 queue）", started);
    }
}
#endif

esp_err_t nc4_link_set_owner(const char *name, int core)
{
    nc4_link_t *l = find(name);
    if (l == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
    l->owner_core = core;
    return ESP_OK;
}

esp_err_t nc4_link_set_echo(const char *name, bool on)
{
    nc4_link_t *l = find(name);
    if (l == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
#if defined(ESP_PLATFORM)
    if (on && l->tx_mtx == NULL) {
        l->tx_mtx = xSemaphoreCreateMutex();
        if (l->tx_mtx == NULL) {
            return ESP_ERR_NO_MEM;     // 唔開 echo 好過開咗但 race
        }
    }
    // owner 已知 → 建「單核 TX task＋有界 queue」，echo 表只屬 owner。
    if (on && l->tx_q == NULL && l->owner_core >= 0) {
        (void)link_txq_prepare(l, NC4_LINK_TX_DEPTH);
    }
#endif
    l->echo_on = on;
    if (!on) {
        l->echo_n = 0;      // 關掉時清空：再開不會拿舊記錄誤殺
    }
    return ESP_OK;
}

// 轉寄 staging（2026-12-01 用家定案）：開機時如果路由表有「轉寄去其他總線」的
// 出口，就在 PSRAM 申請一條「放得落完整指令」的 TX queue（owner task 單核送出）。
// 以前用最小內部 SRAM 追求速度，轉寄時放唔落完整幀；有了 staging，decode 可以
// 即刻放返來源緩衝，目的地慢啲都唔會阻塞對方。
esp_err_t nc4_link_enable_txq(const char *name, int core)
{
    nc4_link_t *l = find(name);
    if (l == NULL) {
        return ESP_ERR_NOT_FOUND;
    }
#if defined(ESP_PLATFORM)
    if (core >= 0) {
        l->owner_core = core;
    }
    if (l->tx_q != NULL) {
        return ESP_OK;          // 已經有（echo 或另一條 route 建過）
    }
    if (l->owner_core < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (link_txq_prepare(l, NC4_LINK_TXQ_FWD_DEPTH)) {
        return ESP_OK;
    }
    if (link_txq_prepare(l, NC4_LINK_TX_DEPTH)) {   // 容量減半再試
        return ESP_OK;
    }
    return ESP_ERR_NO_MEM;
#else
    (void)core;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

bool nc4_link_is_echo(const char *name, const uint8_t *frame, size_t len)
{
    nc4_link_t *l = find(name);
    if (l == NULL || !l->echo_on || frame == NULL ||
        len < NC4_LINK_MIN_FRAME || len > 0xFFFFu) {
        return false;
    }
#if defined(ESP_PLATFORM)
    // queue 路徑：filter 只會在 owner core 跑，echo_q 係單核，唔使鎖。
    bool locked = false;
    if (l->tx_q == NULL && l->tx_mtx != NULL) {
        locked = (xSemaphoreTake(l->tx_mtx, portMAX_DELAY) == pdTRUE);
    }
#else
    const bool locked = false;
    (void)locked;
#endif
    bool hit = false;
    const uint32_t crc = frame_tail_crc(frame, len);
    for (uint8_t i = 0; i < l->echo_n; i++) {
        if (l->echo_q[i].len != (uint16_t)len || l->echo_q[i].crc != crc) {
            continue;
        }
        // 命中：消耗這一格（同一個回音只會來一次）
        for (uint8_t k = i + 1; k < l->echo_n; k++) {
            l->echo_q[k - 1] = l->echo_q[k];
        }
        l->echo_n--;
        LINK_ADD(&s_echo_drops, 1u);
        hit = true;
        break;
    }
#if defined(ESP_PLATFORM)
    if (locked) {
        xSemaphoreGive(l->tx_mtx);
    }
#endif
    return hit;
}

esp_err_t nc4_link_register(const char *name, nc4_link_write_fn write, void *arg)
{
    if (!name_ok(name) || write == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (find(name) != NULL) {
        return ESP_ERR_INVALID_STATE;   // 一條線只有一個出口；重名唔可以靜靜蓋掉
    }
    if (s_count >= NC4_LINK_MAX) {
        return ESP_ERR_NO_MEM;
    }
    nc4_link_t *l = &s_links[s_count];
    memset(l, 0, sizeof(*l));
    l->owner_core = -1;
    memcpy(l->name, name, strlen(name) + 1);
    l->write = write;
    l->arg = arg;
    s_count++;
    return ESP_OK;
}

void nc4_link_reset(void)
{
    memset(s_links, 0, sizeof(s_links));
    s_count = 0;
    LINK_STORE(&s_echo_drops, 0u);
}

size_t nc4_link_names(const char **out, size_t max)
{
    size_t n = 0;
    for (int i = 0; i < s_count; i++) {
        if (out != NULL && n < max) {
            out[n] = s_links[i].name;
        }
        n++;
    }
    return (out != NULL && n > max) ? max : n;
}

bool nc4_link_has(const char *name)
{
    return find(name) != NULL;
}

size_t nc4_link_count(void)
{
    return (size_t)s_count;
}

esp_err_t nc4_link_send(const char *name, const uint8_t *frame, size_t len)
{
    if (frame == NULL || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    nc4_link_t *l = find(name);
    if (l == NULL) {
        return ESP_ERR_NOT_FOUND;
    }

#if defined(ESP_PLATFORM)
    // 半雙工 echo 線：只 enqueue（copy 入 PSRAM buffer），owner task 單核寫。
    // producer 唔會 touch echo_q；queue 滿 = 明示 backpressure。
    if (l->tx_q != NULL) {
        if (len > NC4_LINK_FRAME_MAX) {
            LINK_ADD(&l->drops, 1u);
            LINK_STORE(&l->last_err, (int32_t)ESP_ERR_INVALID_SIZE);
            return ESP_ERR_INVALID_SIZE;
        }
        nc4_link_tx_t *b = NULL;
        if (xQueueReceive(l->free_q, &b, 0) != pdTRUE || b == NULL) {
            LINK_ADD(&l->drops, 1u);
            LINK_STORE(&l->last_err, (int32_t)ESP_ERR_NO_MEM);
            return ESP_ERR_NO_MEM;
        }
        b->len = (uint16_t)len;
        memcpy(b->data, frame, len);
        if (xQueueSend(l->tx_q, &b, 0) != pdTRUE) {
            (void)xQueueSend(l->free_q, &b, 0);
            LINK_ADD(&l->drops, 1u);
            LINK_STORE(&l->last_err, (int32_t)ESP_ERR_NO_MEM);
            return ESP_ERR_NO_MEM;
        }
        return ESP_OK;
    }
#endif

    // 半雙工線：TX 同 echo 表要序列化（send 同 RX filter 可以唔同核）。
    // 全雙工／USB／TCP 唔會行呢段（echo_on 預設 0）。
#if defined(ESP_PLATFORM)
    // 半雙工線：TX 鎖唔等 —— 第二個送 = 協議上唔應該發生（master 要等回覆），
    // 明示拒絕（上層計 drop），唔好 block decode 去等另一個 writer。
    bool locked = false;
    if (l->echo_on && l->tx_mtx != NULL) {
        if (xSemaphoreTake(l->tx_mtx, 0) != pdTRUE) {
            LINK_ADD(&l->drops, 1u);
            LINK_STORE(&l->last_err, (int32_t)ESP_ERR_INVALID_STATE);
            return ESP_ERR_INVALID_STATE;
        }
        locked = true;
    }
#else
    const bool locked = false;
    (void)locked;
#endif

    esp_err_t rc = ESP_OK;
    const int w = l->write(l->arg, frame, len);
    if (w < 0) {
        LINK_ADD(&l->drops, 1u);
        LINK_STORE(&l->last_err, (int32_t)ESP_FAIL);
        rc = ESP_FAIL;
        goto out;
    }
    if ((size_t)w != len) {
        // 短送：對方只收了一部分 → 那半幀已經在線路上，唔可以再補（會變兩幀）。
        // 只能計 drop，讓 STATUS 看得到（轉寄的來源緩衝 handler 返回後就失效）。
        LINK_ADD(&l->drops, 1u);
        LINK_STORE(&l->last_err, (int32_t)ESP_ERR_TIMEOUT);
        rc = ESP_ERR_TIMEOUT;
        goto out;
    }

    LINK_ADD(&l->frames, 1u);
    LINK_ADD(&l->bytes, (uint32_t)len);
    echo_record(l, frame, len);    // 半雙工線：記住它，回來時認得出是自己的
out:
#if defined(ESP_PLATFORM)
    if (locked) {
        xSemaphoreGive(l->tx_mtx);
    }
#endif
    return rc;
}

void nc4_link_stats(const char *name, uint32_t *frames, uint32_t *bytes, uint32_t *drops)
{
    const nc4_link_t *l = find(name);
    if (frames != NULL) {
        *frames = (l != NULL) ? LINK_LOAD(&l->frames) : 0;
    }
    if (bytes != NULL) {
        *bytes = (l != NULL) ? LINK_LOAD(&l->bytes) : 0;
    }
    if (drops != NULL) {
        *drops = (l != NULL) ? LINK_LOAD(&l->drops) : 0;
    }
}

void nc4_link_stats_reset(void)
{
    for (int i = 0; i < s_count; i++) {
        LINK_STORE(&s_links[i].frames, 0u);
        LINK_STORE(&s_links[i].bytes, 0u);
        LINK_STORE(&s_links[i].drops, 0u);
        LINK_STORE(&s_links[i].last_err, 0);
    }
}

// 追加式格式化：永遠留一個 NUL；滿咗就唔再寫（唔會越界），回傳實際長度。
static size_t jappend(char *buf, size_t cap, size_t len, const char *fmt, ...)
{
    if (len + 1 >= cap) {
        return len;
    }
    va_list ap;
    va_start(ap, fmt);
    const int w = vsnprintf(buf + len, cap - len, fmt, ap);
    va_end(ap);
    if (w < 0) {
        return len;
    }
    const size_t n = (size_t)w;
    if (n >= cap - len) {
        return cap - 1;
    }
    return len + n;
}

size_t nc4_link_json(char *buf, size_t cap)
{
    if (buf == NULL || cap == 0) {
        return 0;
    }
    size_t len = 0;
    len = jappend(buf, cap, len, "{\"max\":%d,\"echo_drop\":%u,\"links\":[",
                  NC4_LINK_MAX, (unsigned)LINK_LOAD(&s_echo_drops));
    for (int i = 0; i < s_count; i++) {
        const nc4_link_t *l = &s_links[i];
        len = jappend(buf, cap, len,
                      "%s{\"name\":\"%s\",\"frames\":%u,\"bytes\":%u,\"drops\":%u,"
                      "\"echo\":%d,\"txq\":%d,\"txrun\":%d}",
                      (i == 0) ? "" : ",", l->name,
                      (unsigned)LINK_LOAD(&l->frames),
                      (unsigned)LINK_LOAD(&l->bytes),
                      (unsigned)LINK_LOAD(&l->drops),
                      l->echo_on ? 1 : 0, (int)l->tx_depth,
                      l->tx_started ? 1 : 0);
    }
    len = jappend(buf, cap, len, "]}");
    return len;
}
