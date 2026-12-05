// I80 backend host test 的 stub：DRV 記錄＋可控 slot_done／時間。
#include <string.h>

#include "esp_timer.h"
#include "freertos/task.h"
#include "nc_i80_drv.h"

#define TX_MAX 16
typedef struct {
    int    cmd;
    size_t bytes;
    uint8_t data[32];
} tx_rec_t;

tx_rec_t g_tx[TX_MAX];
int      g_ntx;
bool     g_drv_installed;
bool     g_tx_param_fail;
bool     g_submit_fail;
bool     g_slot_done = true;
bool     g_timeout_mode;
int64_t  g_fake_us;

static uint32_t g_slot_bytes = 4;
static uint8_t  g_slot[4096];
static nc_i80_drv_cfg_t g_cfg;

esp_err_t nc_i80_drv_install(const nc_i80_drv_cfg_t *cfg)
{
    g_cfg = *cfg;
    g_drv_installed = true;
    g_slot_bytes = cfg->slot_bytes;
    return ESP_OK;
}

void nc_i80_drv_uninstall(void)
{
    g_drv_installed = false;
}

uint32_t nc_i80_drv_slot_bytes(void) { return g_slot_bytes; }

uint8_t *nc_i80_drv_slot_buf(int slot)
{
    (void)slot;
    return g_drv_installed ? g_slot : NULL;
}

static void record(int cmd, const void *buf, size_t bytes)
{
    if (g_ntx >= TX_MAX) {
        return;
    }
    tx_rec_t *r = &g_tx[g_ntx++];
    memset(r, 0, sizeof(*r));
    r->cmd = cmd;
    r->bytes = bytes;
    const size_t take = bytes < sizeof(r->data) ? bytes : sizeof(r->data);
    if (buf != NULL) {
        memcpy(r->data, buf, take);
    }
}

bool nc_i80_drv_submit_cmd(int slot, int lcd_cmd, size_t bytes)
{
    (void)slot;
    if (g_submit_fail) {
        return false;
    }
    record(lcd_cmd, g_slot, bytes);
    return true;
}

bool nc_i80_drv_tx_param(int lcd_cmd, const void *params, size_t n)
{
    if (g_tx_param_fail) {
        return false;
    }
    record(lcd_cmd, params, n);
    return true;
}

bool nc_i80_drv_slot_done(int slot)
{
    (void)slot;
    if (g_timeout_mode) {
        g_fake_us += 2000;   // 每次查詢前進 2 ms → 1000 ms 後 timeout
        return false;
    }
    return g_slot_done;
}

int64_t esp_timer_get_time(void) { return g_fake_us; }
void vTaskDelay(TickType_t ticks) { (void)ticks; }
