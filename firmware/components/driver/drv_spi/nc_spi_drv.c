// nc_spi_drv.c — 舊版「同步送位元流」介面的相容層（LED 後端用）。
//
// 2026-12-05：通用 SPI／QSPI 匯流排搬去 `nc_spi_bus.c`（bus＋device＋多相位）。
// 這個檔只剩：
//   · 由舊 cfg 建一條 1-lane bus＋一個 device＋幾個 DMA 槽；
//   · submit() = 同步送槽內的位元流（CS 每筆自動拉低／放開）；
//   · 帳面數字（submit／fail／clock）保持原契約，LED 後端零改動。
//
// 新代碼（面板、第二個裝置）請用 `nc_spi_bus.h`；唔好再擴充呢個舊介面。
#include "nc_spi_drv.h"

#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "nc_spi_bus.h"

static const char *TAG = "drv_spi";

typedef struct {
    bool           ready;
    uint8_t        slots;
    uint32_t       slot_bytes;
    uint32_t       clock_hz;
    uint8_t       *tx[NC_SPI_DRV_SLOTS_MAX];
    uint32_t       submitted;
    uint32_t       fail;
    nc_spi_bus_t  *bus;
    nc_spi_dev_t  *dev;
} spi_drv_t;

static spi_drv_t s_spi;

static void spi_free(spi_drv_t *d)
{
    for (uint32_t i = 0; i < NC_SPI_DRV_SLOTS_MAX; i++) {
        if (d->tx[i] != NULL) {
            heap_caps_free(d->tx[i]);
            d->tx[i] = NULL;
        }
    }
    if (d->dev != NULL) {
        nc_spi_dev_remove(d->dev);
        d->dev = NULL;
    }
    if (d->bus != NULL) {
        nc_spi_bus_uninstall(d->bus);
        d->bus = NULL;
    }
    d->ready = false;
}

esp_err_t nc_spi_drv_install(const nc_spi_drv_cfg_t *cfg)
{
    if (cfg == NULL || cfg->pin_mosi < 0 || cfg->pin_sclk < 0 || cfg->slot_bytes == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (cfg->mode > 3) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_spi.ready) {
        return ESP_ERR_INVALID_STATE;
    }
    memset(&s_spi, 0, sizeof(s_spi));
    spi_drv_t *d = &s_spi;
    d->slots = (uint8_t)((cfg->slots < 2) ? 2u : cfg->slots);
    if (d->slots > NC_SPI_DRV_SLOTS_MAX) {
        d->slots = NC_SPI_DRV_SLOTS_MAX;
    }
    d->slot_bytes = cfg->slot_bytes;
    d->clock_hz = (cfg->clock_hz == 0) ? 8000000u : cfg->clock_hz;

    nc_spi_bus_cfg_t bus_cfg;
    memset(&bus_cfg, 0, sizeof(bus_cfg));
    for (int i = 0; i < NC_SPI_LANES_MAX; i++) {
        bus_cfg.data[i] = -1;
    }
    bus_cfg.host = cfg->host;
    bus_cfg.sck = cfg->pin_sclk;
    bus_cfg.data[0] = cfg->pin_mosi;
    bus_cfg.n_data = 1;
    bus_cfg.miso = -1;
    bus_cfg.quadwp = -1;
    bus_cfg.quadhd = -1;
    bus_cfg.clock_hz = d->clock_hz;
    bus_cfg.mode = cfg->mode;
    bus_cfg.max_transfer = d->slot_bytes;
    if (bus_cfg.max_transfer > 32768u) {
        bus_cfg.max_transfer = 32768u;
    }
    esp_err_t e = nc_spi_bus_install(&bus_cfg, &d->bus);
    if (e != ESP_OK) {
        return e;
    }

    nc_spi_dev_cfg_t dev_cfg;
    memset(&dev_cfg, 0, sizeof(dev_cfg));
    dev_cfg.cs = cfg->pin_cs;
    dev_cfg.dc = -1;      // 燈鏈冇 DC（純位元流）
    dev_cfg.clock_hz = d->clock_hz;
    dev_cfg.mode = cfg->mode;
    dev_cfg.queue_depth = d->slots;
    e = nc_spi_dev_add(d->bus, &dev_cfg, &d->dev);
    if (e != ESP_OK) {
        nc_spi_bus_uninstall(d->bus);
        d->bus = NULL;
        return e;
    }

    for (uint32_t i = 0; i < d->slots; i++) {
        d->tx[i] = heap_caps_calloc(1, d->slot_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        if (d->tx[i] == NULL) {
            ESP_LOGE(TAG, "SPI 槽 %u（%u B）配置失敗", (unsigned)i, (unsigned)d->slot_bytes);
            spi_free(d);
            return ESP_ERR_NO_MEM;
        }
    }
    d->ready = true;
    ESP_LOGI(TAG, "SPI 就緒：%u Hz、mode %u、CS %d、一槽 %u B、%u 槽",
             (unsigned)d->clock_hz, (unsigned)cfg->mode,
             (cfg->pin_cs >= 0) ? cfg->pin_cs : -1,
             (unsigned)d->slot_bytes, (unsigned)d->slots);
    return ESP_OK;
}

void nc_spi_drv_uninstall(void)
{
    spi_free(&s_spi);
}

bool nc_spi_drv_ready(void)
{
    return s_spi.ready;
}

int nc_spi_drv_slots(void)
{
    return s_spi.ready ? (int)s_spi.slots : 0;
}

uint32_t nc_spi_drv_slot_bytes(void)
{
    return s_spi.slot_bytes;
}

uint8_t *nc_spi_drv_slot_buf(int slot)
{
    if (!s_spi.ready || slot < 0 || slot >= (int)s_spi.slots) {
        return NULL;
    }
    return s_spi.tx[slot];
}

bool nc_spi_drv_submit(int slot, uint32_t bits)
{
    spi_drv_t *d = &s_spi;
    if (!d->ready || slot < 0 || slot >= (int)d->slots || d->tx[slot] == NULL || bits == 0) {
        return false;
    }
    if (nc_spi_dev_raw_tx(d->dev, d->tx[slot], bits) != ESP_OK) {
        d->fail++;
        return false;
    }
    d->submitted++;
    return true;
}

uint32_t nc_spi_drv_submitted(void) { return s_spi.submitted; }
uint32_t nc_spi_drv_fail(void)      { return s_spi.fail; }
uint32_t nc_spi_drv_clock(void)     { return s_spi.clock_hz; }
