// bus_spi.c — SPI／QSPI backend（nc_spi_bus：1/2/4/8 線自動、cmd/frame 多相位）。
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "nc_render_spi.h"

static const char *TAG = "bus_spi";

typedef struct {
    nc_spi_bus_t      *bus;
    nc_spi_dev_t      *dev;
    nc_render_bus_ops_t ops;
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

esp_err_t nc_render_bus_spi_install(const nc_render_spi_cfg_t *cfg,
                                    const nc_render_bus_ops_t **ops,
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
    c->ops.kind = NC_RENDER_BUS_SPI;
    c->ops.ctx = c;
    c->ops.cmd = op_cmd;
    c->ops.write_pixels = op_pixels;
    c->ops.lanes = op_lanes;
    c->ops.has_dc = op_dc;
    *ops = &c->ops;
    *ctx = c;
    ESP_LOGI(TAG, "SPI backend 就緒（%u 線）", (unsigned)nc_spi_bus_lanes(c->bus));
    return ESP_OK;
}

void nc_render_bus_spi_uninstall(void *ctx)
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
