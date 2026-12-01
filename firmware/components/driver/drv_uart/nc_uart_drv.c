// UART 迴路驅動器 —— 實作。設計說明見 include/nc_uart_drv.h。
#include "nc_uart_drv.h"

#include <string.h>

#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_rom_sys.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "uart_drv";

static bool s_ready;
static nc_uart_drv_cfg_t s_cfg;

esp_err_t nc_uart_drv_install(const nc_uart_drv_cfg_t *cfg, uint32_t baud)
{
    if (cfg == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_ready) {
        return ESP_OK;
    }
    const uart_config_t uc = {
        .baud_rate = (int)baud,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_RETURN_ON_ERROR(uart_driver_install(cfg->port, cfg->rx_ring, cfg->tx_ring,
                                            0, NULL, 0),
                        TAG, "uart driver");
    ESP_RETURN_ON_ERROR(uart_param_config(cfg->port, &uc), TAG, "uart param");
    ESP_RETURN_ON_ERROR(uart_set_pin(cfg->port, cfg->tx_pin, cfg->rx_pin,
                                     UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE),
                        TAG, "uart pins");
    if (cfg->loopback) {
        // 測試用：內部 loopback（TX 直接入 RX，唔需要外接線）。
        // 用嚟驗 bridge 的 RX→parser→轉寄 同半雙工回音抑制。
        const esp_err_t le = uart_set_loop_back(cfg->port, true);
        ESP_LOGW(TAG, "UART 內部 loopback：%s（測試用）", esp_err_to_name(le));
    }
    if (cfg->invert_tx || cfg->invert_rx) {
        // AO3400 N-MOSFET 單線驅動（G=TX、D=RX=bus、1k pull-up 3V3）：
        // TX 經 MOSFET 反相 → invert_tx=1 之後 bus 上係標準 UART（idle high）。
        uint32_t mask = 0;
        if (cfg->invert_tx) {
            mask |= UART_SIGNAL_TXD_INV;
        }
        if (cfg->invert_rx) {
            mask |= UART_SIGNAL_RXD_INV;
        }
        const esp_err_t ie = uart_set_line_inverse(cfg->port, mask);
        ESP_LOGW(TAG, "UART 反相：TX=%s RX=%s（MOSFET 單線驅動）：%s",
                 cfg->invert_tx ? "on" : "off", cfg->invert_rx ? "on" : "off",
                 esp_err_to_name(ie));
    }
    if (cfg->open_drain) {
        // 單線半雙工（2026-11-30）：TX 只拉低，唔 push high；idle 靠匯流排外部
        // pull-up。`tx == rx` 時 IDF 已經用 GPIO matrix 同時 route 兩個方向，
        // 這裡再幫同一支腳開 internal pull-up（~45 kΩ）——冇外接電阻時低 baud
        // 都行得；要高 baud 就一定要外接 1–2.2 kΩ。
        const esp_err_t oe = gpio_od_enable((gpio_num_t)cfg->tx_pin);
        if (cfg->rx_pin == cfg->tx_pin) {
            (void)gpio_set_pull_mode((gpio_num_t)cfg->tx_pin, GPIO_PULLUP_ONLY);
        }
        ESP_LOGW(TAG, "UART TX=%d open-drain（單線半雙工 %s）：%s",
                 cfg->tx_pin,
                 (cfg->rx_pin == cfg->tx_pin) ? "TX==RX 一支腳" : "TX/RX 要外部並埋",
                 esp_err_to_name(oe));
    }
    if (cfg->en_pin >= 0) {
        gpio_config_t io = {
            .pin_bit_mask = (1ULL << cfg->en_pin),
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        (void)gpio_config(&io);
        gpio_set_level(cfg->en_pin, 0);      // idle = receive
    }
    s_cfg = *cfg;
    s_cfg.baud = baud;
    s_ready = true;
    ESP_LOGW(TAG, "UART 已啟動：port=%d TX=%d RX=%d baud=%u invert=%d/%d "
                  "open_drain=%d（ring %d/%d%s）",
             cfg->port, cfg->tx_pin, cfg->rx_pin, (unsigned)baud,
             cfg->invert_tx ? 1 : 0, cfg->invert_rx ? 1 : 0,
             cfg->open_drain ? 1 : 0,
             cfg->rx_ring, cfg->tx_ring,
             (cfg->en_pin >= 0) ? "，RS485 DE" : "");
    return ESP_OK;
}

bool nc_uart_drv_ready(void)
{
    return s_ready;
}

int nc_uart_drv_port(void)
{
    return s_ready ? s_cfg.port : -1;
}

uint32_t nc_uart_drv_baud(void)
{
    return s_ready ? s_cfg.baud : 0;
}

int nc_uart_drv_read(void *arg, uint8_t *buf, size_t cap)
{
    (void)arg;
    if (!s_ready) {
        vTaskDelay(1);
        return 0;       // 尚未安裝（driver 由 bus 所屬核的 owner_init 安裝）
    }
    if (buf == NULL || cap == 0) {
        return 0;
    }

    // 阻塞等「第一個 byte」（ISR 同核、wake 本地，portMAX_DELAY 安全），
    // 然後把環裡已經有的全部搬走（最多 cap），立即返回。
    //
    // 為什麼唔用 `uart_read_bytes(port, buf, cap, portMAX_DELAY)`：
    // IDF 的實作會**一直等到收滿 cap 才返回**。cap = slot_size = 1 KB 的年代，
    // 一幀 18 B 的指令要等 1 KB 到齊才被讀走 —— 等於 UART 的延遲沒有上限。
    // 實測：送 1 幀（77 B）之後 producer 一直卡在 read，rx 永遠是 0。
    const int n = uart_read_bytes(s_cfg.port, buf, 1, portMAX_DELAY);
    if (n <= 0) {
        return (n < 0) ? -1 : 0;
    }
    size_t avail = 0;
    if (uart_get_buffered_data_len(s_cfg.port, &avail) == ESP_OK &&
        avail > 0 && cap > 1) {
        const size_t want = (avail < cap - 1) ? avail : (cap - 1);
        const int more = uart_read_bytes(s_cfg.port, buf + 1, want, 0);
        if (more > 0) {
            return n + more;
        }
    }
    return n;
}

int nc_uart_drv_write(const uint8_t *frame, size_t len)
{
    if (!s_ready) {
        return -1;      // 未安裝（例如 GPIO7 已經被 SD 的 CLK 佔用）
    }
    if (frame == NULL || len == 0) {
        return 0;
    }
    if (s_cfg.en_pin >= 0) {
        // 舊專案 _Rs485Uart：拉高 DE → settle → 寫 → 等 TX 真正排空 → 等最後一個 byte
        // 離開 shift register → 放低 DE。0 ms 實測會吃掉 start bit，預設 1 ms。
        gpio_set_level(s_cfg.en_pin, 1);
        esp_rom_delay_us((uint32_t)s_cfg.en_settle_ms * 1000u);
        const int n = uart_write_bytes(s_cfg.port, (const char *)frame, len);
        if (n > 0) {
            const uint32_t baud = (s_cfg.baud > 0) ? s_cfg.baud : 115200;
            const uint32_t ms = ((uint32_t)n * 10u * 1000u) / baud + 100u;
            (void)uart_wait_tx_done(s_cfg.port, pdMS_TO_TICKS(ms));
            esp_rom_delay_us((10u * 1000000u) / baud + 20u);
        }
        gpio_set_level(s_cfg.en_pin, 0);
        return n;
    }
    // TX 非阻塞（2026-11-30，依 tx-path-design §9.2 的結論）：
    // 有 tx_ring 時 `uart_write_bytes()` 會 block 到**整幀入環**為止。單線 19200
    // 下一幀 4 KB ≈ 2 s，若對面未接通／冇回覆，主機重試會連續灌大幀 → 環滿 →
    // decode 被 block > 5 s → task WDT（真機踩過 rst=6）。
    // 正確語義：環夠位就整幀 copy 入去（µs 返回，硬件背景送）；**唔夠位就即刻
    // 回 -1**，由 nc4_link 計 drops（呼叫端會 count「轉寄失敗」），decode 永遠
    // 唔會為低 baud 等。冇時間常數、冇 vTaskDelay。
    // 註：tx_ring 由 hardware.json 的 txbuf 決定；本 lab 兩個配置都係 16384 B
    //     （≥ 4 幀 4 KB），正常操作（921600／單線控制指令）唔會撞滿。
    size_t free_sz = 0;
    const esp_err_t q = uart_get_tx_buffer_free_size(s_cfg.port, &free_sz);
    if (q != ESP_OK) {
        // 唔可以靜默落 blocking write：driver 未裝／ring 關閉時 uart_write_bytes
        // 會等整幀入環（低 baud 可達秒級），decode 就死喺呢度。
        ESP_LOGW(TAG, "TX free 查詢失敗（%s）→ 整幀丟棄", esp_err_to_name(q));
        return -1;
    }
    if (free_sz < len) {
        return -1;          // 環滿：立即明示失敗（link 計 drop），唔阻塞 decode
    }
    return uart_write_bytes(s_cfg.port, (const char *)frame, len);
}

esp_err_t nc_uart_drv_send(void *arg, const uint8_t *frame, size_t len)
{
    (void)arg;
    return (nc_uart_drv_write(frame, len) == (int)len) ? ESP_OK : ESP_FAIL;
}
