#include "nc4_defer.h"

#include <string.h>

#if defined(ESP_PLATFORM)
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
#define DEFER_LOCK()   portENTER_CRITICAL(&s_lock)
#define DEFER_UNLOCK() portEXIT_CRITICAL(&s_lock)
#else
static uint32_t s_host_now_ms;
static uint32_t (*s_host_rnd)(void);
static int s_host_core;
#define DEFER_LOCK()   ((void)0)
#define DEFER_UNLOCK() ((void)0)
#endif

typedef struct {
    bool       used;
    int        core;          // 排程時的核：只由同一個核 poll 送出
    uint32_t   due_ms;
    size_t     len;
    uint8_t    data[NC4_DEFER_FRAME_MAX];
    nc4_send_fn send;
    void      *arg;
} nc4_defer_item_t;

static nc4_defer_item_t s_items[NC4_DEFER_DEPTH];
static uint32_t s_dropped;

// ── 平台層時間／隨機／核 ────────────────────────────────────────
uint32_t nc4_defer_now_ms(void)
{
#if defined(ESP_PLATFORM)
    return (uint32_t)(esp_timer_get_time() / 1000);
#else
    return s_host_now_ms;
#endif
}

uint32_t nc4_defer_rand(void)
{
#if defined(ESP_PLATFORM)
    return esp_random();
#else
    return (s_host_rnd != NULL) ? s_host_rnd() : 12345u;
#endif
}

int nc4_defer_core(void)
{
#if defined(ESP_PLATFORM)
    return (int)xPortGetCoreID();
#else
    return s_host_core;
#endif
}

// ── 排程 ────────────────────────────────────────────────────────
esp_err_t nc4_defer_enqueue(nc4_send_fn send, void *arg,
                            const uint8_t *frame, size_t len, uint32_t delay_ms)
{
    if (send == NULL || frame == NULL || len == 0 || len > NC4_DEFER_FRAME_MAX) {
        return ESP_ERR_INVALID_ARG;
    }
    const uint32_t now = nc4_defer_now_ms();
    const int core = nc4_defer_core();
    esp_err_t err = ESP_ERR_NO_MEM;

    DEFER_LOCK();
    for (size_t i = 0; i < NC4_DEFER_DEPTH; i++) {
        nc4_defer_item_t *it = &s_items[i];
        if (it->used) {
            continue;
        }
        it->used = true;
        it->core = core;
        it->due_ms = now + delay_ms;
        it->len = len;
        memcpy(it->data, frame, len);
        it->send = send;
        it->arg = arg;
        err = ESP_OK;
        break;
    }
    if (err != ESP_OK) {
        s_dropped++;
    }
    DEFER_UNLOCK();
    return err;
}

// ── 到期送出 ────────────────────────────────────────────────────
int nc4_defer_poll(int core)
{
    const uint32_t now = nc4_defer_now_ms();
    int sent = 0;

    for (int guard = 0; guard < NC4_DEFER_POLL_MAX; guard++) {
        nc4_send_fn send = NULL;
        void *arg = NULL;
        uint8_t frame[NC4_DEFER_FRAME_MAX];
        size_t len = 0;
        bool found = false;

        DEFER_LOCK();
        for (size_t i = 0; i < NC4_DEFER_DEPTH; i++) {
            nc4_defer_item_t *it = &s_items[i];
            if (!it->used || it->core != core) {
                continue;
            }
            if ((int32_t)(now - it->due_ms) < 0) {
                continue;               // 未到期
            }
            send = it->send;
            arg = it->arg;
            len = it->len;
            memcpy(frame, it->data, len);
            it->used = false;           // 先釋放：送出期間唔會霸住格
            found = true;
            break;
        }
        DEFER_UNLOCK();

        if (!found) {
            break;
        }
        // 唔可以喺鎖內 call send：send 可能阻塞（UART ring／link queue）。
        (void)send(arg, frame, len);
        sent++;
    }
    return sent;
}

uint32_t nc4_defer_next_ms(int core)
{
    const uint32_t now = nc4_defer_now_ms();
    uint32_t best = 0;

    DEFER_LOCK();
    for (size_t i = 0; i < NC4_DEFER_DEPTH; i++) {
        const nc4_defer_item_t *it = &s_items[i];
        if (!it->used || it->core != core) {
            continue;
        }
        const int32_t d = (int32_t)(it->due_ms - now);
        if (d <= 0) {
            best = 1;                   // 已到期：要求解碼迴圈下輪即刻 poll
            break;
        }
        if (best == 0 || (uint32_t)d < best) {
            best = (uint32_t)d;
        }
    }
    DEFER_UNLOCK();
    return best;
}

size_t nc4_defer_pending(void)
{
    size_t n = 0;
    DEFER_LOCK();
    for (size_t i = 0; i < NC4_DEFER_DEPTH; i++) {
        if (s_items[i].used) {
            n++;
        }
    }
    DEFER_UNLOCK();
    return n;
}

uint32_t nc4_defer_dropped(void)
{
    return s_dropped;
}

// ── host 測試注入 ───────────────────────────────────────────────
#ifdef NC4_DEFER_HOST
void nc4_defer_test_set(uint32_t now_ms, uint32_t (*rnd)(void), int core)
{
    s_host_now_ms = now_ms;
    s_host_rnd = rnd;
    s_host_core = core;
}

void nc4_defer_test_advance(uint32_t ms)
{
    s_host_now_ms += ms;
}

void nc4_defer_test_reset(void)
{
    memset(s_items, 0, sizeof(s_items));
    s_dropped = 0;
    s_host_now_ms = 0;
    s_host_rnd = NULL;
    s_host_core = 0;
}
#endif
