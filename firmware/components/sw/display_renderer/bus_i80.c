// bus_i80.c — I80 backend：把 renderer 的 cmd／write_pixels 映射到 nc_i80_drv（esp_lcd）。
//
// 語義：renderer 係同步的（init／window／draw 完成才回）。I80 本質係非同步 DMA，
// 所以 backend 喺 write_pixels 入面逐 chunk 送 + 等 slot_done；cmd 用 tx_param（本身同步）。
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nc_i80_drv.h"
#include "nc_render_i80.h"
#include "sdkconfig.h"

static const char *TAG = "bus_i80";

#define I80_SLOT_BYTES_DEFAULT 4096u
#define I80_SLOTS_DEFAULT      3u
#define I80_DMA_TIMEOUT_MS     1000u

typedef struct {
    nc_render_bus_ops_t ops;
    uint8_t             bus_width;
} i80_ctx_t;

static esp_err_t op_cmd(void *ctx, uint8_t cmd, const uint8_t *param, size_t n)
{
    (void)ctx;
    if (!nc_i80_drv_tx_param(cmd, param, n)) {
        ESP_LOGE(TAG, "I80 cmd 0x%02X（%u B）失敗", cmd, (unsigned)n);
        return ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t wait_slot_done(int slot)
{
    const int64_t t0 = esp_timer_get_time();
    while (!nc_i80_drv_slot_done(slot)) {
        if ((esp_timer_get_time() - t0) / 1000 > (int64_t)I80_DMA_TIMEOUT_MS) {
            ESP_LOGE(TAG, "I80 slot %d DMA timeout（%u ms）", slot, I80_DMA_TIMEOUT_MS);
            return ESP_ERR_TIMEOUT;
        }
        vTaskDelay(1);
    }
    return ESP_OK;
}

static esp_err_t op_pixels(void *ctx, uint8_t ramwr_cmd, const void *buf, size_t bytes)
{
    (void)ctx;
    const uint32_t slot_bytes = nc_i80_drv_slot_bytes();
    uint8_t *slot = nc_i80_drv_slot_buf(0);
    if (slot == NULL || slot_bytes == 0) {
        return ESP_ERR_INVALID_STATE;
    }
    const uint8_t *p = (const uint8_t *)buf;
    size_t off = 0;
    bool first = true;
    while (off < bytes) {
        const size_t n = (bytes - off < slot_bytes) ? (bytes - off) : slot_bytes;
        memcpy(slot, p + off, n);
        const int cmd = first ? (int)ramwr_cmd : -1;
        if (!nc_i80_drv_submit_cmd(0, cmd, n)) {
            ESP_LOGE(TAG, "I80 submit_cmd 失敗（off=%u/%u）", (unsigned)off, (unsigned)bytes);
            return ESP_FAIL;
        }
        const esp_err_t e = wait_slot_done(0);
        if (e != ESP_OK) {
            return e;
        }
        first = false;
        off += n;
    }
    return ESP_OK;
}

static esp_err_t op_set_window(void *ctx, const nc_render_window_t *win,
                               int x, int y, int w, int h)
{
    (void)ctx;
    if (win == NULL || x < 0 || y < 0 || w <= 0 || h <= 0) {
        return ESP_ERR_INVALID_ARG;
    }
    const int x0 = x + win->x_off;
    const int x1 = x + w - 1 + win->x_off;
    const int y0 = y + win->y_off;
    const int y1 = y + h - 1 + win->y_off;
    uint8_t buf[4];
    size_t n = 0;
    if (win->xy_bytes == 1) {
        buf[0] = (uint8_t)x0;
        buf[1] = (uint8_t)x1;
        n = 2;
    } else {
        buf[0] = (uint8_t)(x0 >> 8);
        buf[1] = (uint8_t)(x0 & 0xFF);
        buf[2] = (uint8_t)(x1 >> 8);
        buf[3] = (uint8_t)(x1 & 0xFF);
        n = 4;
    }
    if (!nc_i80_drv_tx_param(win->caset, buf, n)) {
        return ESP_FAIL;
    }
    if (win->xy_bytes == 1) {
        buf[0] = (uint8_t)y0;
        buf[1] = (uint8_t)y1;
        n = 2;
    } else {
        buf[0] = (uint8_t)(y0 >> 8);
        buf[1] = (uint8_t)(y0 & 0xFF);
        buf[2] = (uint8_t)(y1 >> 8);
        buf[3] = (uint8_t)(y1 & 0xFF);
        n = 4;
    }
    return nc_i80_drv_tx_param(win->raset, buf, n) ? ESP_OK : ESP_FAIL;
}

static uint8_t op_lanes(void *ctx)
{
    i80_ctx_t *c = (i80_ctx_t *)ctx;
    return c->bus_width;
}

static bool op_dc(void *ctx)
{
    (void)ctx;
    return true;   // 8080 並口一定有 DC 相位
}

esp_err_t nc_render_bus_i80_install(const nc_render_i80_cfg_t *cfg,
                                    const nc_render_bus_ops_t **ops,
                                    void **ctx)
{
    if (cfg == NULL || cfg->data == NULL || ops == NULL || ctx == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (cfg->bus_width != 8 && cfg->bus_width != 16) {
        return ESP_ERR_INVALID_ARG;
    }
    if (cfg->wr < 0 || cfg->dc < 0 || cfg->pclk_hz == 0) {
        return ESP_ERR_INVALID_ARG;
    }
#if CONFIG_NETCORE_PIXEL_I80_DIRECT
    ESP_LOGE(TAG, "I80 面板 backend 要 esp_lcd 版；CONFIG_NETCORE_PIXEL_I80_DIRECT 唔支援");
    return ESP_ERR_NOT_SUPPORTED;
#else
    i80_ctx_t *c = calloc(1, sizeof(*c));
    if (c == NULL) {
        return ESP_ERR_NO_MEM;
    }
    int pins[18];
    for (int i = 0; i < cfg->bus_width; i++) {
        pins[i] = (int)cfg->data[i];
    }
    pins[cfg->bus_width] = cfg->wr;
    pins[cfg->bus_width + 1] = cfg->dc;

    nc_i80_drv_cfg_t dc;
    memset(&dc, 0, sizeof(dc));
    dc.pins = pins;
    dc.cs_pin = cfg->cs;
    dc.cs_active_high = false;
    dc.cmd_bits = 8;
    dc.dc_idle_level = 0;
    dc.dc_cmd_level = 0;
    dc.dc_dummy_level = 0;
    dc.dc_data_level = 1;
    dc.pclk_hz = cfg->pclk_hz;
    dc.slot_bytes = cfg->slot_bytes ? cfg->slot_bytes : I80_SLOT_BYTES_DEFAULT;
    dc.slots = cfg->slots ? cfg->slots : I80_SLOTS_DEFAULT;
    dc.bus_width = cfg->bus_width;

    const esp_err_t e = nc_i80_drv_install(&dc);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "I80 driver install 失敗：%s", esp_err_to_name(e));
        free(c);
        return e;
    }
    c->bus_width = cfg->bus_width;
    c->ops.name = "i80";
    c->ops.kind = NC_RENDER_BUS_I80;
    c->ops.caps = NC_RENDER_BUS_CAP_WINDOW_CMD;
    c->ops.ctx = c;
    c->ops.cmd = op_cmd;
    c->ops.set_window = op_set_window;
    c->ops.write_pixels = op_pixels;
    c->ops.lanes = op_lanes;
    c->ops.has_dc = op_dc;
    *ops = &c->ops;
    *ctx = c;
    ESP_LOGI(TAG, "I80 backend 就緒（%u-bit、pclk %u Hz、slot %u B × %u）",
             (unsigned)cfg->bus_width, (unsigned)cfg->pclk_hz,
             (unsigned)dc.slot_bytes, (unsigned)dc.slots);
    return ESP_OK;
#endif
}

void nc_render_bus_i80_uninstall(void *ctx)
{
    i80_ctx_t *c = (i80_ctx_t *)ctx;
    if (c == NULL) {
        return;
    }
    nc_i80_drv_uninstall();
    free(c);
}
