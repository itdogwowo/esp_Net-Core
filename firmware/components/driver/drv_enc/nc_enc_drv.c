// nc_enc_drv.c — GPIO 正交解碼＋按鈕 latch（ISR 版）。
#include "nc_enc_drv.h"

#include <stdatomic.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_timer.h"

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
    atomic_uint      virt;          // 虛擬事件數
    struct {
        bool     down;
        bool     fired;
        uint32_t t0;
    } btn[2];               // 0 = confirm、1 = back
} enc_state_t;

static enc_state_t s;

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

    // A/B 兩線都 pull-up＋any-edge；解碼喺 ISR 做（唔使 poll，唔會漏格）。
    gpio_in_pullup(s.a);
    gpio_in_pullup(s.b);
    gpio_set_intr_type((gpio_num_t)s.a, GPIO_INTR_ANYEDGE);
    gpio_set_intr_type((gpio_num_t)s.b, GPIO_INTR_ANYEDGE);
    if (s.confirm >= 0) {
        gpio_in_pullup(s.confirm);
        gpio_set_intr_type((gpio_num_t)s.confirm, GPIO_INTR_NEGEDGE);
    }
    if (s.back >= 0) {
        gpio_in_pullup(s.back);
        gpio_set_intr_type((gpio_num_t)s.back, GPIO_INTR_NEGEDGE);
    }

    const esp_err_t svc = gpio_install_isr_service(ENC_ISR_FLAGS);
    if (svc != ESP_OK && svc != ESP_ERR_INVALID_STATE) {
        ESP_LOGE(TAG, "gpio ISR service 失敗：%s", esp_err_to_name(svc));
        return svc;
    }
    gpio_isr_handler_add((gpio_num_t)s.a, enc_isr, NULL);
    gpio_isr_handler_add((gpio_num_t)s.b, enc_isr, NULL);
    if (s.confirm >= 0) {
        gpio_isr_handler_add((gpio_num_t)s.confirm, btn_isr,
                             (void *)(intptr_t)s.confirm);
    }
    if (s.back >= 0) {
        gpio_isr_handler_add((gpio_num_t)s.back, btn_isr, (void *)(intptr_t)s.back);
    }
    atomic_store(&s.last, (gpio_get_level((gpio_num_t)s.a) << 1) |
                          gpio_get_level((gpio_num_t)s.b));
    s.ready = true;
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

int nc_enc_drv_take_delta(void)
{
    const int raw = atomic_exchange(&s.delta, 0);
    const int virt = atomic_exchange(&s.virt_delta, 0);
    return nc_enc_apply(raw, s.invert, s.steps) + virt;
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
        const bool down = (gpio_get_level((gpio_num_t)pins[i]) == 0);
        if (down) {
            if (!s.btn[i].down) {
                s.btn[i].down = true;
                s.btn[i].fired = false;
                s.btn[i].t0 = now_ms;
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
