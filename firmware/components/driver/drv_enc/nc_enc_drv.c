// nc_enc_drv.c — GPIO 正交解碼＋按鈕 latch（ISR 版）。
#include "nc_enc_drv.h"

#include <stdatomic.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "drv_enc";

#define ENC_DEBOUNCE_US 30000
#define ENC_ISR_FLAGS   0

typedef struct {
    bool             ready;
    int              a;
    int              b;
    int              confirm;
    int              back;
    bool             invert;
    uint8_t          steps;
    atomic_int       last;          // (A<<1)|B
    atomic_int       delta;         // raw 累積（未套 invert／steps）
    atomic_bool      confirm_hit;
    atomic_bool      back_hit;
    atomic_uint      edges;
    atomic_uint      presses;
    atomic_uint      longs;
    atomic_int       virt_delta;    // 虛擬注入（已解碼邏輯增量）
    atomic_int       pos;           // 累計邏輯步數（detent；invert/steps 已套）
    int              acc;           // steps 除數餘數
    bool             btn_active_high[2];
    atomic_uint      virt;          // 虛擬事件數
    struct {
        bool     down;
        bool     fired;
        uint32_t t0;
    } btn[2];               // 0 = confirm、1 = back
} enc_state_t;

static enc_state_t s;
static TaskHandle_t s_poll_task;
static void enc_poll_task(void *arg);

static void IRAM_ATTR enc_isr(void *arg)
{
    (void)arg;
    const int st = (gpio_get_level((gpio_num_t)s.a) << 1) |
                   gpio_get_level((gpio_num_t)s.b);
    const int prev = atomic_load_explicit(&s.last, memory_order_relaxed);
    const int d = nc_enc_decode_step(prev, st);
    if (d != 0) {
        atomic_fetch_add_explicit(&s.delta, d, memory_order_relaxed);
        atomic_fetch_add_explicit(&s.edges, 1, memory_order_relaxed);
    }
    atomic_store_explicit(&s.last, st, memory_order_relaxed);
}

static void IRAM_ATTR btn_isr(void *arg)
{
    static atomic_uint last_ms;
    const int pin = (int)(intptr_t)arg;
    const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    const uint32_t prev = atomic_load_explicit(&last_ms, memory_order_relaxed);
    if ((uint32_t)(now_ms - prev) < (ENC_DEBOUNCE_US / 1000u)) {
        return;
    }
    atomic_store_explicit(&last_ms, now_ms, memory_order_relaxed);
    if (pin == s.confirm) {
        atomic_store(&s.confirm_hit, true);
    } else if (pin == s.back) {
        atomic_store(&s.back_hit, true);
    }
    atomic_fetch_add_explicit(&s.presses, 1, memory_order_relaxed);
}

static void gpio_in_pullup(int pin)
{
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << pin,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    (void)gpio_config(&io);
}

esp_err_t nc_enc_drv_install(const nc_enc_drv_cfg_t *cfg)
{
    if (cfg == NULL || cfg->a < 0 || cfg->b < 0 || cfg->a == cfg->b) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s.ready) {
        return ESP_ERR_INVALID_STATE;
    }
    memset(&s, 0, sizeof(s));
    s.a = cfg->a;
    s.b = cfg->b;
    s.confirm = cfg->confirm;
    s.back = cfg->back;
    s.invert = cfg->invert;
    s.steps = cfg->steps ? cfg->steps : 1;

    // A/B pull-up；改由 display loop 每 tick poll（唔再靠 GPIO ISR，
    // 避免 ISR service 同其他 driver 衝突時完全收唔到輸入）。
    gpio_in_pullup(s.a);
    gpio_in_pullup(s.b);
    if (s.confirm >= 0) gpio_in_pullup(s.confirm);
    if (s.back >= 0) gpio_in_pullup(s.back);

    atomic_store(&s.last, (gpio_get_level((gpio_num_t)s.a) << 1) |
                          gpio_get_level((gpio_num_t)s.b));
    // 按鈕極性：idle 高 = active-low；idle 低 = active-high（呢塊板 IO1/IO2 idle 低）。
    s.btn_active_high[0] = (s.confirm >= 0) && (gpio_get_level((gpio_num_t)s.confirm) == 0);
    s.btn_active_high[1] = (s.back >= 0) && (gpio_get_level((gpio_num_t)s.back) == 0);
    s.ready = true;
    xTaskCreate(enc_poll_task, "enc_poll", 3072, NULL, 10, &s_poll_task);
    ESP_LOGI(TAG, "ENC 初始電平：A=%d B=%d C=%d K=%d",
             gpio_get_level((gpio_num_t)s.a), gpio_get_level((gpio_num_t)s.b),
             s.confirm >= 0 ? gpio_get_level((gpio_num_t)s.confirm) : -1,
             s.back >= 0 ? gpio_get_level((gpio_num_t)s.back) : -1);
    ESP_LOGI(TAG, "編碼器就緒：A=%d B=%d confirm=%d back=%d%s（steps %u）",
             s.a, s.b, s.confirm, s.back, s.invert ? " inverted" : "",
             (unsigned)s.steps);
    return ESP_OK;
}

void nc_enc_drv_uninstall(void)
{
    if (!s.ready) {
        return;
    }
    if (s_poll_task != NULL) {
        vTaskDelete(s_poll_task);
        s_poll_task = NULL;
    }
    gpio_isr_handler_remove((gpio_num_t)s.a);
    gpio_isr_handler_remove((gpio_num_t)s.b);
    if (s.confirm >= 0) {
        gpio_isr_handler_remove((gpio_num_t)s.confirm);
    }
    if (s.back >= 0) {
        gpio_isr_handler_remove((gpio_num_t)s.back);
    }
    s.ready = false;
}

bool nc_enc_drv_ready(void)
{
    return s.ready;
}

void nc_enc_drv_poll_inputs(void)
{
    if (!s.ready) return;
    const int st = (gpio_get_level((gpio_num_t)s.a) << 1) |
                   gpio_get_level((gpio_num_t)s.b);
    const int prev = atomic_load_explicit(&s.last, memory_order_relaxed);
    const int d = nc_enc_decode_step(prev, st);
    if (st != prev) {
        ESP_LOGI(TAG, "ENC raw A=%d B=%d", (st >> 1) & 1, st & 1);
        // 一定要更新 last：否則 invalid 跳變會令 st != prev 永遠成立，
        // 每次 poll 都 log 同一行，而且狀態卡死。
        atomic_store_explicit(&s.last, st, memory_order_relaxed);
        // 只有合法單 bit 正交轉換才計 delta；11→00 呢類雙 bit 跳變只 resync。
        if (d != 0) {
            int raw = atomic_load_explicit(&s.delta, memory_order_relaxed);
            atomic_store_explicit(&s.delta, raw + d, memory_order_relaxed);
            atomic_fetch_add_explicit(&s.edges, 1, memory_order_relaxed);
        }
    }
}

static void enc_poll_task(void *arg)
{
    (void)arg;
    while (1) {
        nc_enc_drv_poll_inputs();
        vTaskDelay(pdMS_TO_TICKS(1));
    }
}

int nc_enc_drv_take_delta(void)
{
    const int raw = atomic_exchange(&s.delta, 0);
    const int virt = atomic_exchange(&s.virt_delta, 0);
    const int div = (s.steps == 0) ? 1 : (int)s.steps;
    const int acc = s.acc + raw;
    const int out = acc / div;
    s.acc = acc - out * div;
    const int total = (s.invert ? -out : out) + virt;
    if (total != 0) {
        // 累計位置：UI 每 tick 取走的邏輯步數總和（真硬件＋虛擬注入）。
        atomic_fetch_add(&s.pos, total);
    }
    return total;
}

int32_t nc_enc_drv_steps(void)
{
    return atomic_load(&s.pos);
}

void nc_enc_drv_inject_delta(int delta)
{
    if (delta == 0) {
        return;
    }
    atomic_fetch_add(&s.virt_delta, delta);
    atomic_fetch_add(&s.virt, 1);
    atomic_fetch_add(&s.edges, 1);
}

void nc_enc_drv_inject_confirm(void)
{
    atomic_store(&s.confirm_hit, true);
    atomic_fetch_add(&s.presses, 1);
    atomic_fetch_add(&s.virt, 1);
}

void nc_enc_drv_inject_back(void)
{
    atomic_store(&s.back_hit, true);
    atomic_fetch_add(&s.presses, 1);
    atomic_fetch_add(&s.virt, 1);
}

int nc_enc_drv_raw(void)
{
    if (!s.ready) return -1;
    int v = 0;
    if (gpio_get_level((gpio_num_t)s.a)) v |= 0x1;
    if (gpio_get_level((gpio_num_t)s.b)) v |= 0x2;
    if (s.confirm >= 0 && gpio_get_level((gpio_num_t)s.confirm)) v |= 0x4;
    if (s.back >= 0 && gpio_get_level((gpio_num_t)s.back)) v |= 0x8;
    return v;
}

uint32_t nc_enc_drv_virtual(void)
{
    return atomic_load(&s.virt);
}

bool nc_enc_drv_take_confirm(void)
{
    return atomic_exchange(&s.confirm_hit, false);
}

bool nc_enc_drv_take_back(void)
{
    return atomic_exchange(&s.back_hit, false);
}

uint8_t nc_enc_drv_poll(uint32_t now_ms)
{
    uint8_t flags = 0;
    const int pins[2] = { s.confirm, s.back };
    const uint8_t bit[2] = { NC_ENC_LONG_CONFIRM, NC_ENC_LONG_BACK };
    for (int i = 0; i < 2; i++) {
        if (pins[i] < 0 || !s.ready) {
            continue;
        }
        const int lvl = gpio_get_level((gpio_num_t)pins[i]);
        const bool down = s.btn_active_high[i] ? (lvl != 0) : (lvl == 0);
        if (down) {
            if (!s.btn[i].down) {
                s.btn[i].down = true;
                s.btn[i].fired = false;
                s.btn[i].t0 = now_ms;
                ESP_LOGI(TAG, "BTN %s down（GPIO %d）", i == 0 ? "confirm" : "back", pins[i]);
                if (i == 0) atomic_store(&s.confirm_hit, true);
                else atomic_store(&s.back_hit, true);
                atomic_fetch_add(&s.presses, 1);
            } else if (!s.btn[i].fired && (now_ms - s.btn[i].t0) >= 700u) {
                s.btn[i].fired = true;
                flags |= bit[i];
                atomic_fetch_add(&s.longs, 1);
            }
        } else {
            s.btn[i].down = false;
            s.btn[i].fired = false;
        }
    }
    return flags;
}

uint32_t nc_enc_drv_longs(void)
{
    return atomic_load(&s.longs);
}

uint32_t nc_enc_drv_edges(void)
{
    return atomic_load(&s.edges);
}

uint32_t nc_enc_drv_presses(void)
{
    return atomic_load(&s.presses);
}
