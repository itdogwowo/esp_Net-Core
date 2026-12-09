// bus_spi.c — SPI／QSPI backend（nc_spi_bus：1/2/4/8 線自動、cmd/frame 多相位）。
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "nc_tft_bus_spi.h"

static const char *TAG = "bus_spi";

typedef struct {
    nc_spi_bus_t      *bus;
    nc_spi_dev_t      *dev;
    nc_tft_bus_ops_t ops;
} spi_ctx_t;

static esp_err_t op_cmd(void *ctx, uint8_t cmd, const uint8_t *param, size_t n)
{
    spi_ctx_t *c = (spi_ctx_t *)ctx;
    return nc_spi_dev_cmd(c->dev, cmd, param, n);
}

static esp_err_t op_pixels(void *ctx, uint8_t ramwr_cmd, const void *buf, size_t bytes)
{
    spi_ctx_t *c = (spi_ctx_t *)ctx;
    return nc_spi_dev_frame(c->dev, ramwr_cmd, buf, bytes);
}

static esp_err_t op_set_window(void *ctx, const nc_tft_window_t *win,
                               int x, int y, int w, int h)
{
    spi_ctx_t *c = (spi_ctx_t *)ctx;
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
    esp_err_t e = nc_spi_dev_cmd(c->dev, win->caset, buf, n);
    if (e != ESP_OK) {
        return e;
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
    return nc_spi_dev_cmd(c->dev, win->raset, buf, n);
}

static esp_err_t op_frame_begin(void *ctx, uint8_t ramwr_cmd)
{
    spi_ctx_t *c = (spi_ctx_t *)ctx;
    return nc_spi_dev_frame_begin(c->dev, ramwr_cmd);
}

static esp_err_t op_frame_chunk(void *ctx, const void *buf, size_t bytes, bool last)
{
    spi_ctx_t *c = (spi_ctx_t *)ctx;
    return nc_spi_dev_frame_chunk(c->dev, buf, bytes, last);
}

static esp_err_t op_frame_end(void *ctx)
{
    spi_ctx_t *c = (spi_ctx_t *)ctx;
    return nc_spi_dev_frame_end(c->dev);
}

static uint8_t op_lanes(void *ctx)
{
    spi_ctx_t *c = (spi_ctx_t *)ctx;
    return nc_spi_bus_lanes(c->bus);
}

static bool op_dc(void *ctx)
{
    spi_ctx_t *c = (spi_ctx_t *)ctx;
    return nc_spi_dev_dc(c->dev) >= 0;
}

esp_err_t nc_tft_bus_spi_install(const nc_tft_bus_spi_cfg_t *cfg,
                                    const nc_tft_bus_ops_t **ops,
                                    void **ctx)
{
    if (cfg == NULL || ops == NULL || ctx == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    spi_ctx_t *c = calloc(1, sizeof(*c));
    if (c == NULL) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t e = nc_spi_bus_install(&cfg->bus, &c->bus);
    if (e != ESP_OK) {
        free(c);
        return e;
    }
    e = nc_spi_dev_add(c->bus, &cfg->dev, &c->dev);
    if (e != ESP_OK) {
        nc_spi_bus_uninstall(c->bus);
        free(c);
        return e;
    }
    c->ops.name = "spi";
    c->ops.kind = NC_TFT_LINK_SPI;
    c->ops.caps = NC_TFT_BUS_CAP_WINDOW_CMD;
    c->ops.ctx = c;
    c->ops.cmd = op_cmd;
    c->ops.set_window = op_set_window;
    c->ops.write_pixels = op_pixels;
    c->ops.frame_begin = op_frame_begin;
    c->ops.frame_chunk = op_frame_chunk;
    c->ops.frame_end = op_frame_end;
    c->ops.lanes = op_lanes;
    c->ops.has_dc = op_dc;
    *ops = &c->ops;
    *ctx = c;
    ESP_LOGI(TAG, "SPI backend 就緒（%u 線）", (unsigned)nc_spi_bus_lanes(c->bus));
    return ESP_OK;
}

void nc_tft_bus_spi_uninstall(void *ctx)
{
    spi_ctx_t *c = (spi_ctx_t *)ctx;
    if (c == NULL) {
        return;
    }
    if (c->dev != NULL) {
        nc_spi_dev_remove(c->dev);
    }
    if (c->bus != NULL) {
        nc_spi_bus_uninstall(c->bus);
    }
    free(c);
}
