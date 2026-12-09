// nc_spi_bus.c — 通用 SPI／QSPI 匯流排＋device 實作。
//
// 設計重點：
//   · bus 只 install 一次（host／SCLK／data 線／時鐘）；
//   · 每個 device 一條 CS（+ 可選 DC）；同一條 bus 可以掛多個 device；
//   · 多相位 transaction 用 spi_device_acquire_bus() 鎖住整條 bus，
//     再逐相位 polling_transmit，CS 用 SPI_TRANS_CS_KEEP_ACTIVE 保持，
//     最後一段唔加 flag → CS 自動放開。
//   · 線寬自動切換：
//       1-lane + DC → 傳統 4-wire（cmd 用 hardware cmd phase／DC=0；data 用 DC=1）
//       QSPI（lanes>1 冇 DC）→ 0x02／0x32 opcode＋24-bit addr（單線），data 用 QIO/OCT
//   · 所有 buffer 由呼叫端提供；IDF 會在需要時自動搬去 DMA-capable 內部記憶體
//     （v6.1.1 行為：PSRAM buffer 冇 SPI_TRANS_DMA_USE_PSRAM 會 memcpy）。
#include "nc_spi_bus.h"

#include <string.h>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static const char *TAG = "nc_spi_bus";

#define NC_SPI_MAX_XFER 32768u   // IDF 單筆上限：SPI_LL_DMA_MAX_BIT_LEN = 1<<18 bits
// PSRAM → SPI 的 DMA bounce 大小（2026-12-09 S2 實測）：
//   S3 由 PSRAM 直 DMA 時，只要 CPU 同時大量讀寫 PSRAM（LVGL 繪頁／pack job），
//   spi_master 會報 `DMA TX underflow`（trans 回 ESP_ERR_INVALID_STATE，整頁報廢）。
//   所以 PSRAM 來源一律先 copy 入呢個 internal DMA buffer 再送；SPI DMA 只讀 internal，
//   唔會同 CPU 爭 PSRAM。16 KB 係 h_dma（~40 KB）之下夠安全的大小（一次一筆）。
#define NC_SPI_BOUNCE_BYTES 16384u

typedef struct nc_spi_bus_s {
    bool               ready;
    spi_host_device_t  host;
    uint8_t            lanes;
    uint32_t           clock_hz;
    uint32_t           max_transfer;
    SemaphoreHandle_t  lock;      // 一條 bus 一個 session 鎖
    uint32_t           submitted;
    uint32_t           fail;
} nc_spi_bus_t;

typedef struct nc_spi_dev_s {
    bool               ready;
    nc_spi_bus_t      *bus;
    spi_device_handle_t handle;
    int                cs;
    int                dc;
    bool               qspi;       // lanes>1 且冇 DC → QSPI/OPI 面板協議
    uint32_t           clock_hz;
    uint32_t           max_transfer;
    uint32_t           submitted;
    uint32_t           fail;
    uint8_t           *bounce;      // PSRAM→internal DMA bounce（lazy；NULL = 未要／失敗）
    uint32_t           bounce_bytes;
    bool               bounce_tried;
    bool               streaming;   // frame_begin..end 之間（bus 已 acquire）
} nc_spi_dev_t;

static nc_spi_bus_t s_bus[NC_SPI_BUS_MAX];
static nc_spi_dev_t s_dev[NC_SPI_BUS_MAX * NC_SPI_DEV_MAX];
static int s_bus_count;

// ───────────────────────── 內部 ─────────────────────────

static esp_err_t tx_raw(nc_spi_dev_t *dev, uint32_t flags, uint8_t cmd_bits,
                        uint32_t cmd, uint8_t addr_bits, uint32_t addr,
                        const void *buf, size_t len)
{
    spi_transaction_ext_t t;
    memset(&t, 0, sizeof(t));
    t.base.flags = flags;
    if (cmd_bits > 0) {
        t.base.flags |= SPI_TRANS_VARIABLE_CMD;
        t.command_bits = cmd_bits;
        t.base.cmd = cmd;
    }
    if (addr_bits > 0) {
        t.base.flags |= SPI_TRANS_VARIABLE_ADDR;
        t.address_bits = addr_bits;
        t.base.addr = addr;
    }
    if (len > 0) {
        t.base.length = (uint32_t)(len * 8);
        t.base.tx_buffer = buf;
        // PSRAM 來源（例如 LVGL 全頁緩衝）：一定要開 DMA_USE_PSRAM，否則 IDF 會
        // 逐筆配一個 internal DMA bounce buffer（32 KB 起）→ 大畫面直接 NO_MEM。
        // S3 有 SOC_PSRAM_DMA_CAPABLE，可以同 cache 一齊由 PSRAM DMA 出去。
        if (esp_ptr_external_ram(buf)) {
            t.base.flags |= SPI_TRANS_DMA_USE_PSRAM;
        }
    }
    return spi_device_polling_transmit(dev->handle, &t.base);
}

// 同 tx_raw 一樣的 transaction 形狀，但用 interrupt queue：
//   queue_trans() 交 DMA 之後 **block 喺 ret_queue 等完成**（唔 busy-wait）。
//   CPU 喺傳輸期間可以跑其他 task；render／lcd_out 只需要等 semaphore（0% CPU）。
//   前提：呼叫端已經 spi_device_acquire_bus()（CS_KEEP_ACTIVE 需要）。
static esp_err_t tx_raw_wait(nc_spi_dev_t *dev, uint32_t flags, uint8_t cmd_bits,
                             uint32_t cmd, uint8_t addr_bits, uint32_t addr,
                             const void *buf, size_t len)
{
    spi_transaction_ext_t t;
    memset(&t, 0, sizeof(t));
    t.base.flags = flags;
    if (cmd_bits > 0) {
        t.base.flags |= SPI_TRANS_VARIABLE_CMD;
        t.command_bits = cmd_bits;
        t.base.cmd = cmd;
    }
    if (addr_bits > 0) {
        t.base.flags |= SPI_TRANS_VARIABLE_ADDR;
        t.address_bits = addr_bits;
        t.base.addr = addr;
    }
    if (len > 0) {
        t.base.length = (uint32_t)(len * 8);
        t.base.tx_buffer = buf;
        if (esp_ptr_external_ram(buf)) {
            t.base.flags |= SPI_TRANS_DMA_USE_PSRAM;
        }
    }
    esp_err_t e = spi_device_queue_trans(dev->handle, &t.base, portMAX_DELAY);
    if (e != ESP_OK) {
        return e;
    }
    spi_transaction_t *rt = NULL;
    e = spi_device_get_trans_result(dev->handle, &rt, portMAX_DELAY);
    if (e != ESP_OK) {
        return e;
    }
    if (rt != NULL && (rt->flags & (SPI_TRANS_DMA_RX_FAIL | SPI_TRANS_DMA_TX_FAIL))) {
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

static esp_err_t bus_lock(nc_spi_bus_t *bus)
{
    if (bus == NULL || bus->lock == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return (xSemaphoreTake(bus->lock, portMAX_DELAY) == pdTRUE) ? ESP_OK : ESP_ERR_TIMEOUT;
}

static void bus_unlock(nc_spi_bus_t *bus)
{
    if (bus != NULL && bus->lock != NULL) {
        xSemaphoreGive(bus->lock);
    }
}

static esp_err_t dev_acquire(nc_spi_dev_t *dev)
{
    if (dev == NULL || !dev->ready) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t e = bus_lock(dev->bus);
    if (e != ESP_OK) {
        return e;
    }
    e = spi_device_acquire_bus(dev->handle, portMAX_DELAY);
    if (e != ESP_OK) {
        bus_unlock(dev->bus);
        return e;
    }
    return ESP_OK;
}

static void dev_release(nc_spi_dev_t *dev, esp_err_t e)
{
    spi_device_release_bus(dev->handle);
    bus_unlock(dev->bus);
    if (e != ESP_OK) {
        dev->fail++;
    }
}

static void dev_set_dc(nc_spi_dev_t *dev, int level)
{
    if (dev->dc >= 0) {
        gpio_set_level((gpio_num_t)dev->dc, level ? 1 : 0);
    }
}

// 1-lane 的多段 tx：cmd 用硬件 cmd phase（DC=0），params／data 用 data phase（DC=1）。
// QSPI：opcode＋addr 單線，params 單線，data 用 QIO/OCT。
static esp_err_t dev_cmd_locked(nc_spi_dev_t *dev, uint32_t cmd,
                                const void *params, size_t nparams)
{
    esp_err_t e;
    if (dev->qspi) {
        // 一條 transaction 完成 cmd+addr+params；addr = cmd << 8（Waveshare 慣例）。
        return tx_raw(dev, SPI_TRANS_VARIABLE_CMD | SPI_TRANS_VARIABLE_ADDR,
                      8, 0x02, 24, (uint32_t)(cmd & 0xFF) << 8, params, nparams);
    }
    dev_set_dc(dev, 0);
    if (nparams > 0) {
        // cmd 保持 CS，params 收尾放開。
        e = tx_raw(dev, SPI_TRANS_CS_KEEP_ACTIVE | SPI_TRANS_VARIABLE_CMD,
                   8, cmd & 0xFF, 0, 0, NULL, 0);
        if (e != ESP_OK) {
            return e;
        }
        dev_set_dc(dev, 1);
        return tx_raw(dev, 0, 0, 0, 0, 0, params, nparams);
    }
    return tx_raw(dev, SPI_TRANS_VARIABLE_CMD, 8, cmd & 0xFF, 0, 0, NULL, 0);
}

// ───────────────────────── bus ─────────────────────────

esp_err_t nc_spi_bus_install(const nc_spi_bus_cfg_t *cfg, nc_spi_bus_t **out)
{
    if (out != NULL) {
        *out = NULL;
    }
    if (cfg == NULL || cfg->sck < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    uint8_t n = 0;
    while (n < NC_SPI_LANES_MAX && cfg->data[n] >= 0) {
        n++;
    }
    if (n == 0 || (n != 1 && n != 2 && n != 4 && n != 8)) {
        ESP_LOGE(TAG, "data 線數 %u 唔支援（只可以 1／2／4／8）", (unsigned)n);
        return ESP_ERR_INVALID_ARG;
    }
    if (s_bus_count >= NC_SPI_BUS_MAX) {
        return ESP_ERR_NO_MEM;
    }
    const spi_host_device_t host =
        (cfg->host < 0) ? SPI2_HOST : (spi_host_device_t)cfg->host;

    nc_spi_bus_t *bus = &s_bus[s_bus_count];
    memset(bus, 0, sizeof(*bus));
    bus->host = host;
    bus->lanes = n;
    bus->clock_hz = (cfg->clock_hz == 0) ? 80000000u : cfg->clock_hz;
    bus->max_transfer = (cfg->max_transfer == 0) ? NC_SPI_MAX_XFER : cfg->max_transfer;
    if (bus->max_transfer > NC_SPI_MAX_XFER) {
        bus->max_transfer = NC_SPI_MAX_XFER;
    }

    spi_bus_config_t bcfg;
    memset(&bcfg, 0, sizeof(bcfg));
    bcfg.sclk_io_num = cfg->sck;
    bcfg.mosi_io_num = cfg->data[0];
    bcfg.miso_io_num = (n >= 2) ? cfg->data[1] : cfg->miso;
    bcfg.quadwp_io_num = (n >= 4) ? ((cfg->quadwp >= 0) ? cfg->quadwp : cfg->data[2]) : -1;
    bcfg.quadhd_io_num = (n >= 4) ? ((cfg->quadhd >= 0) ? cfg->quadhd : cfg->data[3]) : -1;
    bcfg.data4_io_num = (n >= 8) ? cfg->data[4] : -1;
    bcfg.data5_io_num = (n >= 8) ? cfg->data[5] : -1;
    bcfg.data6_io_num = (n >= 8) ? cfg->data[6] : -1;
    bcfg.data7_io_num = (n >= 8) ? cfg->data[7] : -1;
    bcfg.max_transfer_sz = (int)bus->max_transfer;
    bcfg.flags = SPICOMMON_BUSFLAG_MASTER;
    if (n >= 2) {
        bcfg.flags |= SPICOMMON_BUSFLAG_DUAL;
    }
    if (n >= 4) {
        bcfg.flags |= SPICOMMON_BUSFLAG_QUAD;
    }
    if (n >= 8) {
        bcfg.flags |= SPICOMMON_BUSFLAG_OCTAL;
    }

    esp_err_t e = spi_bus_initialize(host, &bcfg, SPI_DMA_CH_AUTO);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_initialize 失敗（host=%d）：%s", (int)host, esp_err_to_name(e));
        return e;
    }
    bus->lock = xSemaphoreCreateMutex();
    if (bus->lock == NULL) {
        (void)spi_bus_free(host);
        return ESP_ERR_NO_MEM;
    }
    bus->ready = true;
    s_bus_count++;
    ESP_LOGI(TAG, "SPI bus %d 就緒：host=%d、%u 條 data、clk %u Hz、單筆上限 %u B",
             s_bus_count - 1, (int)host, (unsigned)n,
             (unsigned)bus->clock_hz, (unsigned)bus->max_transfer);
    if (out != NULL) {
        *out = bus;
    }
    return ESP_OK;
}

void nc_spi_bus_uninstall(nc_spi_bus_t *bus)
{
    if (bus == NULL || !bus->ready) {
        return;
    }
    for (int i = 0; i < (int)(sizeof(s_dev) / sizeof(s_dev[0])); i++) {
        if (s_dev[i].ready && s_dev[i].bus == bus) {
            nc_spi_dev_remove(&s_dev[i]);
        }
    }
    (void)spi_bus_free(bus->host);
    if (bus->lock != NULL) {
        vSemaphoreDelete(bus->lock);
    }
    memset(bus, 0, sizeof(*bus));
    if (s_bus_count > 0) {
        s_bus_count--;
    }
}

bool nc_spi_bus_ready(const nc_spi_bus_t *bus)
{
    return bus != NULL && bus->ready;
}

uint8_t nc_spi_bus_lanes(const nc_spi_bus_t *bus)
{
    return (bus != NULL && bus->ready) ? bus->lanes : 0;
}

uint32_t nc_spi_bus_clock(const nc_spi_bus_t *bus)
{
    return (bus != NULL && bus->ready) ? bus->clock_hz : 0;
}

int nc_spi_bus_count(void)
{
    return s_bus_count;
}

nc_spi_bus_t *nc_spi_bus_at(int index)
{
    if (index < 0 || index >= s_bus_count) {
        return NULL;
    }
    return &s_bus[index];
}

// ───────────────────────── device ─────────────────────────

esp_err_t nc_spi_dev_add(nc_spi_bus_t *bus, const nc_spi_dev_cfg_t *cfg,
                         nc_spi_dev_t **out)
{
    if (out != NULL) {
        *out = NULL;
    }
    if (bus == NULL || !bus->ready || cfg == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (cfg->mode > 3) {
        return ESP_ERR_INVALID_ARG;
    }
    nc_spi_dev_t *dev = NULL;
    for (int i = 0; i < (int)(sizeof(s_dev) / sizeof(s_dev[0])); i++) {
        if (!s_dev[i].ready) {
            dev = &s_dev[i];
            break;
        }
    }
    if (dev == NULL) {
        return ESP_ERR_NO_MEM;
    }
    memset(dev, 0, sizeof(*dev));
    dev->bus = bus;
    dev->cs = cfg->cs;
    dev->dc = cfg->dc;
    dev->qspi = (bus->lanes > 1) && (cfg->dc < 0);
    dev->clock_hz = (cfg->clock_hz == 0) ? bus->clock_hz : cfg->clock_hz;
    dev->max_transfer = bus->max_transfer;

    if (dev->cs < 0) {
        ESP_LOGW(TAG, "device 冇 CS：同一條 bus 多個 device 會撞（只限單一 device 用途）");
    }
    if (dev->dc >= 0) {
        gpio_config_t io = {
            .pin_bit_mask = 1ULL << dev->dc,
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        esp_err_t e = gpio_config(&io);
        if (e != ESP_OK) {
            return e;
        }
        gpio_set_level((gpio_num_t)dev->dc, 0);
    }

    spi_device_interface_config_t dcfg;
    memset(&dcfg, 0, sizeof(dcfg));
    dcfg.clock_speed_hz = (int)dev->clock_hz;
    dcfg.mode = cfg->mode;
    dcfg.spics_io_num = dev->cs;
    dcfg.queue_size = (cfg->queue_depth == 0) ? 2 : cfg->queue_depth;
    // 顯示／燈鏈都係單向寫；half-duplex 唔使配置 MISO。
    dcfg.flags = SPI_DEVICE_HALFDUPLEX;

    esp_err_t e = spi_bus_add_device(bus->host, &dcfg, &dev->handle);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_add_device 失敗：%s", esp_err_to_name(e));
        return e;
    }
    // PSRAM→internal DMA bounce **lazy**：第一次送 PSRAM frame 才配（16 KB internal）。
    // 非顯示 device（sensor／燈鏈）唔會白白食 16 KB。
    dev->ready = true;
    ESP_LOGI(TAG, "SPI device 就緒：CS %d、DC %d、%u Hz、mode %u、%s",
             dev->cs, dev->dc, (unsigned)dev->clock_hz, (unsigned)cfg->mode,
             dev->qspi ? "QSPI 協議" : "1-lane＋DC");
    if (out != NULL) {
        *out = dev;
    }
    return ESP_OK;
}

void nc_spi_dev_remove(nc_spi_dev_t *dev)
{
    if (dev == NULL || !dev->ready) {
        return;
    }
    (void)spi_bus_remove_device(dev->handle);
    heap_caps_free(dev->bounce);
    dev->bounce = NULL;
    memset(dev, 0, sizeof(*dev));
}

bool nc_spi_dev_qspi(const nc_spi_dev_t *dev)
{
    return dev != NULL && dev->ready && dev->qspi;
}

int nc_spi_dev_cs(const nc_spi_dev_t *dev)
{
    return (dev != NULL && dev->ready) ? dev->cs : -1;
}

int nc_spi_dev_dc(const nc_spi_dev_t *dev)
{
    return (dev != NULL && dev->ready) ? dev->dc : -1;
}

esp_err_t nc_spi_dev_cmd(nc_spi_dev_t *dev, uint32_t cmd,
                         const void *params, size_t nparams)
{
    if (dev == NULL || !dev->ready) {
        return ESP_ERR_INVALID_STATE;
    }
    if (nparams > dev->max_transfer) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t e = dev_acquire(dev);
    if (e != ESP_OK) {
        return e;
    }
    e = dev_cmd_locked(dev, cmd, params, nparams);
    dev_release(dev, e);
    if (e == ESP_OK) {
        dev->submitted++;
        dev->bus->submitted++;
    }
    return e;
}

esp_err_t nc_spi_dev_frame(nc_spi_dev_t *dev, uint32_t ramwr_cmd,
                           const void *data, size_t len)
{
    if (dev == NULL || !dev->ready || (data == NULL && len > 0)) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t e = dev_acquire(dev);
    if (e != ESP_OK) {
        return e;
    }
    const uint32_t ramwr = ramwr_cmd & 0xFF;
    // 前導：1-lane → hardware cmd phase（DC=0）；QSPI → 0x32＋addr（單線）。
    if (dev->qspi) {
        e = tx_raw(dev, SPI_TRANS_VARIABLE_CMD | SPI_TRANS_VARIABLE_ADDR |
                        SPI_TRANS_CS_KEEP_ACTIVE,
                   8, 0x32, 24, ramwr << 8, NULL, 0);
    } else {
        dev_set_dc(dev, 0);
        e = tx_raw(dev, SPI_TRANS_VARIABLE_CMD | SPI_TRANS_CS_KEEP_ACTIVE,
                   8, ramwr, 0, 0, NULL, 0);
        dev_set_dc(dev, 1);
    }
    if (e != ESP_OK) {
        dev_release(dev, e);
        return e;
    }

    // 資料：逐 chunk（IDF 單筆上限 32 KB；CS 保持到最後一塊）。
    // PSRAM 來源先 copy 入 internal bounce（見 NC_SPI_BOUNCE_BYTES 的註解）。
    const uint8_t *p = (const uint8_t *)data;
    const bool src_ext = esp_ptr_external_ram(p);
    if (src_ext && !dev->bounce_tried) {
        // 一次性配置（失敗都只試一次；之後行 PSRAM 直 DMA 並已 warn）。
        dev->bounce_tried = true;
        const uint32_t bs = (dev->max_transfer < NC_SPI_BOUNCE_BYTES)
                                ? dev->max_transfer
                                : NC_SPI_BOUNCE_BYTES;
        dev->bounce = heap_caps_malloc(bs, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        if (dev->bounce != NULL) {
            dev->bounce_bytes = bs;
        } else {
            ESP_LOGW(TAG, "DMA bounce buffer（%u B internal）配唔到 → PSRAM 直 DMA，"
                          "有 underflow 風險", (unsigned)bs);
        }
    }
    const size_t chunk_max = (src_ext && dev->bounce != NULL)
                                 ? dev->bounce_bytes
                                 : dev->max_transfer;
    size_t remaining = len;
    int chunk = 0;
    while (remaining > 0) {
        size_t n = remaining;
        if (n > chunk_max) {
            n = chunk_max;
        }
        const void *src = p;
        if (src_ext && dev->bounce != NULL) {
            memcpy(dev->bounce, p, n);
            src = dev->bounce;
        }
        const bool last = (n == remaining);
        uint32_t flags = 0;
        if (!last) {
            flags |= SPI_TRANS_CS_KEEP_ACTIVE;
        }
        if (dev->qspi) {
            flags |= SPI_TRANS_MODE_QIO;
        }
        // 大筆資料用 interrupt queue＋block 等完成：線路時間唔再計入 CPU。
        e = tx_raw_wait(dev, flags, 0, 0, 0, 0, src, n);
        if (e != ESP_OK) {
            break;
        }
        p += n;
        remaining -= n;
        chunk++;
    }
    dev_release(dev, e);
    if (e == ESP_OK) {
        dev->submitted++;
        dev->bus->submitted++;
        ESP_LOGD(TAG, "frame %u B／%d chunk 完成", (unsigned)len, chunk);
    }
    return e;
}

// 串流 frame：begin 做 acquire＋RAMWR；chunk 逐塊 queue DMA＋block 等；end 放 CS／bus。
esp_err_t nc_spi_dev_frame_begin(nc_spi_dev_t *dev, uint32_t ramwr_cmd)
{
    if (dev == NULL || !dev->ready || dev->streaming) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t e = dev_acquire(dev);
    if (e != ESP_OK) {
        return e;
    }
    const uint32_t ramwr = ramwr_cmd & 0xFF;
    if (dev->qspi) {
        e = tx_raw(dev, SPI_TRANS_VARIABLE_CMD | SPI_TRANS_VARIABLE_ADDR |
                        SPI_TRANS_CS_KEEP_ACTIVE,
                   8, 0x32, 24, ramwr << 8, NULL, 0);
    } else {
        dev_set_dc(dev, 0);
        e = tx_raw(dev, SPI_TRANS_VARIABLE_CMD | SPI_TRANS_CS_KEEP_ACTIVE,
                   8, ramwr, 0, 0, NULL, 0);
        dev_set_dc(dev, 1);
    }
    if (e != ESP_OK) {
        dev_release(dev, e);
        return e;
    }
    dev->streaming = true;
    return ESP_OK;
}

esp_err_t nc_spi_dev_frame_chunk(nc_spi_dev_t *dev, const void *buf,
                                 size_t len, bool last)
{
    if (dev == NULL || !dev->ready || !dev->streaming) {
        return ESP_ERR_INVALID_STATE;
    }
    if (len == 0) {
        return ESP_OK;
    }
    const uint8_t *p = (const uint8_t *)buf;
    const uint8_t *end = p + len;
    esp_err_t e = ESP_OK;
    while (p < end) {
        size_t n = (size_t)(end - p);
        if (n > NC_SPI_MAX_XFER) {
            n = NC_SPI_MAX_XFER;
        }
        const bool last_piece = (p + n == end) && last;
        const void *src = p;
        if (esp_ptr_external_ram(p) && dev->bounce != NULL) {
            // 同 frame() 一樣：PSRAM 先落 internal bounce。
            if (!dev->bounce_tried) {
                dev->bounce_tried = true;
            }
            if (n > dev->bounce_bytes) {
                n = dev->bounce_bytes;
            }
            memcpy(dev->bounce, p, n);
            src = dev->bounce;
        }
        uint32_t flags = last_piece ? 0 : SPI_TRANS_CS_KEEP_ACTIVE;
        if (dev->qspi) {
            flags |= SPI_TRANS_MODE_QIO;
        }
        e = tx_raw_wait(dev, flags, 0, 0, 0, 0, src, n);
        if (e != ESP_OK) {
            break;
        }
        p += n;
    }
    dev->submitted++;
    dev->bus->submitted++;
    return e;
}

esp_err_t nc_spi_dev_frame_end(nc_spi_dev_t *dev)
{
    if (dev == NULL || !dev->ready || !dev->streaming) {
        return ESP_ERR_INVALID_STATE;
    }
    dev->streaming = false;
    dev_release(dev, ESP_OK);
    return ESP_OK;
}

esp_err_t nc_spi_dev_raw_tx(nc_spi_dev_t *dev, const void *buf, size_t bits)
{
    if (dev == NULL || !dev->ready || buf == NULL || bits == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if ((bits + 7) / 8 > dev->max_transfer) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t e = dev_acquire(dev);
    if (e != ESP_OK) {
        return e;
    }
    spi_transaction_t t;
    memset(&t, 0, sizeof(t));
    t.length = (uint32_t)bits;
    t.tx_buffer = buf;
    e = spi_device_polling_transmit(dev->handle, &t);
    dev_release(dev, e);
    if (e == ESP_OK) {
        dev->submitted++;
        dev->bus->submitted++;
    }
    return e;
}

uint32_t nc_spi_dev_submitted(const nc_spi_dev_t *dev)
{
    return (dev != NULL) ? dev->submitted : 0;
}

uint32_t nc_spi_dev_fail(const nc_spi_dev_t *dev)
{
    return (dev != NULL) ? dev->fail : 0;
}
