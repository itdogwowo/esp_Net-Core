// nc_render_spi.h — SPI／QSPI 總線 backend 工廠（渲染器用）。
#pragma once

#include "esp_err.h"
#include "nc_render_bus.h"
#include "nc_spi_bus.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    nc_spi_bus_cfg_t bus;
    nc_spi_dev_cfg_t dev;
} nc_render_spi_cfg_t;

// 建立 SPI bus＋device；回 ops（生命週期跟 ctx）。renderer 唔擁有它，呼叫端負責 uninstall。
esp_err_t nc_render_bus_spi_install(const nc_render_spi_cfg_t *cfg,
                                    const nc_render_bus_ops_t **ops,
                                    void **ctx);
void nc_render_bus_spi_uninstall(void *ctx);

#ifdef __cplusplus
}
#endif
