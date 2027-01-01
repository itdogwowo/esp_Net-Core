// nc_audio_task.c — audio_task：mode audio.tracks 播放（FreeRTOS loop＋sink）。
//
// 職責：
//   · on_start：建立 sink 同步 primitives（mutex／idle semaphore）。
//   · audio_loop 第一輪：按 Kconfig 註冊 sink——
//       CONFIG_NETCORE_AUDIO_I2S=y 且 BCK／WS／DOUT 合法 → I2S standard mode；
//       否則 → 明示 null sink（只行時間軸、唔出聲，log warning）。
//     然後 loop 叫 nc_audio_mode_pump()：render 256 stereo frames（≈5.8 ms）→
//     sink->write（I2S blocking write 做實時節拍；null sink 用 esp_timer 對時）。
//   · idle（pump 回 0）：等 task notification（wake）或 100 ms timeout。
//
// 時序：nc_audio_mode_start() 由 player_task mode controller（nc_player_mode.c）叫
// （另一 task）；audio_task 只係 sink／pump，唔決定幾時播；
// mutex＋semaphore＋task notification 由 sink callbacks 接入 sw/audio 的
// mode session。I2S 格式固定：Philips I2S、16-bit、stereo、44.1 kHz、master。
//
// ⚠ 硬件未驗證：本 repo 冇任何 board／project 開過 I2S／PCM5102。呢個檔案
//   只做過 target compile（見交付報告），未上板、未聽過聲。
#include "sdkconfig.h"

#if CONFIG_NETCORE_AUDIO

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "nc_audio.h"
#include "nc_audio_task.h"
#include "nc_task.h"

#if CONFIG_NETCORE_AUDIO_I2S
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#endif

static const char *TAG = "audio";

static SemaphoreHandle_t s_mutex;
static SemaphoreHandle_t s_idle_sem;
static TaskHandle_t      s_task_handle;
static int16_t           s_pcm[NC_AUDIO_PUMP_FRAMES * NC_AUDIO_CHANNELS];

// ── sink 同步 callbacks（畀 nc_audio_mode_start／stop／pump 用）─────────
static void sink_lock(void *ctx)
{
    (void)ctx;
    if (s_mutex != NULL) {
        (void)xSemaphoreTake(s_mutex, portMAX_DELAY);
    }
}

static void sink_unlock(void *ctx)
{
    (void)ctx;
    if (s_mutex != NULL) {
        (void)xSemaphoreGive(s_mutex);
    }
}

static void sink_wake(void *ctx)
{
    (void)ctx;
    if (s_task_handle != NULL) {
        (void)xTaskNotifyGive(s_task_handle);
    }
}

static void sink_notify_idle(void *ctx)
{
    (void)ctx;
    if (s_idle_sem != NULL) {
        (void)xSemaphoreGive(s_idle_sem);
    }
}

static bool sink_wait_idle(void *ctx, uint32_t timeout_ms)
{
    (void)ctx;
    if (s_idle_sem == NULL) {
        return false;
    }
    return xSemaphoreTake(s_idle_sem, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
}

// ── 明示 null sink：只做實時節拍，唔輸出（CONFIG_NETCORE_AUDIO_I2S 未開）───
#if !CONFIG_NETCORE_AUDIO_I2S
typedef struct {
    int64_t deadline_us;
} null_sink_ctx_t;

static null_sink_ctx_t s_null_ctx;

static esp_err_t null_open(void *ctx, uint32_t rate, uint8_t channels)
{
    (void)rate;
    (void)channels;
    null_sink_ctx_t *c = (null_sink_ctx_t *)ctx;
    c->deadline_us = esp_timer_get_time();
    return ESP_OK;
}

static esp_err_t null_write(void *ctx, const int16_t *pcm, size_t frames,
                            uint32_t timeout_ms)
{
    (void)pcm;
    (void)timeout_ms;
    null_sink_ctx_t *c = (null_sink_ctx_t *)ctx;
    c->deadline_us += (int64_t)(((uint64_t)frames * 1000000ull) / NC_AUDIO_RATE);
    const int64_t now = esp_timer_get_time();
    const int64_t wait_us = c->deadline_us - now;
    if (wait_us > 0) {
        uint32_t ms = (uint32_t)((wait_us + 999) / 1000);
        if (ms == 0) {
            ms = 1;
        }
        vTaskDelay(pdMS_TO_TICKS(ms));
    }
    return ESP_OK;
}

static void null_close(void *ctx)
{
    (void)ctx;
}
#endif  // !CONFIG_NETCORE_AUDIO_I2S

// ── I2S standard-mode sink（CONFIG_NETCORE_AUDIO_I2S=y 先 compile）─────────
#if CONFIG_NETCORE_AUDIO_I2S
typedef struct {
    i2s_chan_handle_t tx;
    bool open;
} i2s_sink_ctx_t;

static i2s_sink_ctx_t s_i2s_ctx;

static bool i2s_pin_ok(int gpio)
{
    return gpio >= 0 && GPIO_IS_VALID_OUTPUT_GPIO(gpio);
}

static bool i2s_pins_valid(void)
{
    const int bck = CONFIG_NETCORE_AUDIO_I2S_BCK_GPIO;
    const int ws = CONFIG_NETCORE_AUDIO_I2S_WS_GPIO;
    const int dout = CONFIG_NETCORE_AUDIO_I2S_DOUT_GPIO;
    const int mclk = CONFIG_NETCORE_AUDIO_I2S_MCLK_GPIO;
    const int xsmt = CONFIG_NETCORE_AUDIO_I2S_XSMT_GPIO;
    if (!i2s_pin_ok(bck) || !i2s_pin_ok(ws) || !i2s_pin_ok(dout)) {
        return false;
    }
    if (bck == ws || bck == dout || ws == dout) {
        return false;
    }
    if (mclk >= 0) {
        if (!i2s_pin_ok(mclk) || mclk == bck || mclk == ws || mclk == dout) {
            return false;
        }
    }
    if (xsmt >= 0) {
        if (!i2s_pin_ok(xsmt) || xsmt == bck || xsmt == ws || xsmt == dout ||
            xsmt == mclk) {
            return false;
        }
    }
    return true;
}

static esp_err_t i2s_open(void *ctx, uint32_t rate, uint8_t channels)
{
    i2s_sink_ctx_t *c = (i2s_sink_ctx_t *)ctx;
    if (c->open) {
        return ESP_OK;
    }
    if (rate != NC_AUDIO_RATE || channels != NC_AUDIO_CHANNELS) {
        return ESP_ERR_INVALID_ARG;
    }

    i2s_chan_config_t chan_cfg =
        I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_AUTO, I2S_ROLE_MASTER);
    // DMA underrun／停寫時自動送 0，避免重播上一個 buffer；未上板驗證。
    chan_cfg.auto_clear = true;
    i2s_chan_handle_t tx = NULL;
    esp_err_t e = i2s_new_channel(&chan_cfg, &tx, NULL);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "i2s_new_channel 失敗：%s", esp_err_to_name(e));
        return e;
    }

    const i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(NC_AUDIO_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                        I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = (CONFIG_NETCORE_AUDIO_I2S_MCLK_GPIO >= 0)
                        ? (gpio_num_t)CONFIG_NETCORE_AUDIO_I2S_MCLK_GPIO
                        : I2S_GPIO_UNUSED,
            .bclk = (gpio_num_t)CONFIG_NETCORE_AUDIO_I2S_BCK_GPIO,
            .ws = (gpio_num_t)CONFIG_NETCORE_AUDIO_I2S_WS_GPIO,
            .dout = (gpio_num_t)CONFIG_NETCORE_AUDIO_I2S_DOUT_GPIO,
            .din = I2S_GPIO_UNUSED,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            },
        },
    };
    e = i2s_channel_init_std_mode(tx, &std_cfg);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "i2s_channel_init_std_mode 失敗：%s", esp_err_to_name(e));
        (void)i2s_del_channel(tx);
        return e;
    }
    e = i2s_channel_enable(tx);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "i2s_channel_enable 失敗：%s", esp_err_to_name(e));
        (void)i2s_del_channel(tx);
        return e;
    }
    c->tx = tx;
    c->open = true;

    // PCM5102 的 XSMT 要軟件拉高先出聲（舊項目踩過嘅坑）；冇接就唔理。
    if (CONFIG_NETCORE_AUDIO_I2S_XSMT_GPIO >= 0) {
        gpio_config_t io = {
            .pin_bit_mask = 1ULL << CONFIG_NETCORE_AUDIO_I2S_XSMT_GPIO,
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        const esp_err_t ge = gpio_config(&io);
        if (ge != ESP_OK) {
            ESP_LOGW(TAG, "XSMT gpio_config 失敗：%s（DAC 可能保持靜音）",
                     esp_err_to_name(ge));
        } else {
            (void)gpio_set_level((gpio_num_t)CONFIG_NETCORE_AUDIO_I2S_XSMT_GPIO, 1);
        }
    }
    ESP_LOGI(TAG, "I2S sink open：%u Hz／%u ch／16-bit（BCK=%d WS=%d DOUT=%d）",
             (unsigned)rate, (unsigned)channels,
             (int)CONFIG_NETCORE_AUDIO_I2S_BCK_GPIO,
             (int)CONFIG_NETCORE_AUDIO_I2S_WS_GPIO,
             (int)CONFIG_NETCORE_AUDIO_I2S_DOUT_GPIO);
    return ESP_OK;
}

static esp_err_t i2s_write(void *ctx, const int16_t *pcm, size_t frames,
                           uint32_t timeout_ms)
{
    i2s_sink_ctx_t *c = (i2s_sink_ctx_t *)ctx;
    if (!c->open || c->tx == NULL) {
        return ESP_FAIL;
    }
    const size_t total = frames * NC_AUDIO_CHANNELS * sizeof(int16_t);
    size_t done = 0;
    while (done < total) {
        size_t wrote = 0;
        const esp_err_t e = i2s_channel_write(
            c->tx, (const uint8_t *)pcm + done, total - done, &wrote, timeout_ms);
        if (e != ESP_OK) {
            ESP_LOGW(TAG, "i2s_channel_write 失敗：%s", esp_err_to_name(e));
            return e;
        }
        if (wrote == 0) {
            return ESP_FAIL;
        }
        done += wrote;
    }
    return ESP_OK;
}

static void i2s_close(void *ctx)
{
    i2s_sink_ctx_t *c = (i2s_sink_ctx_t *)ctx;
    if (CONFIG_NETCORE_AUDIO_I2S_XSMT_GPIO >= 0) {
        (void)gpio_set_level((gpio_num_t)CONFIG_NETCORE_AUDIO_I2S_XSMT_GPIO, 0);
    }
    if (c->open && c->tx != NULL) {
        (void)i2s_channel_disable(c->tx);
        (void)i2s_del_channel(c->tx);
    }
    c->tx = NULL;
    c->open = false;
}
#endif  // CONFIG_NETCORE_AUDIO_I2S

static void audio_loop(void *arg)
{
    (void)arg;
    s_task_handle = xTaskGetCurrentTaskHandle();

    nc_audio_sink_t sink;
    memset(&sink, 0, sizeof(sink));
    sink.ctx = NULL;
    sink.name = "none";
    sink.kind = (uint8_t)NC_AUDIO_SINK_NONE;
    sink.lock = sink_lock;
    sink.unlock = sink_unlock;
    sink.wake = sink_wake;
    sink.notify_idle = sink_notify_idle;
    sink.wait_idle = sink_wait_idle;

#if CONFIG_NETCORE_AUDIO_I2S
    if (i2s_pins_valid()) {
        sink.ctx = &s_i2s_ctx;
        sink.name = "i2s";
        sink.kind = (uint8_t)NC_AUDIO_SINK_I2S;
        sink.open = i2s_open;
        sink.write = i2s_write;
        sink.close = i2s_close;
    } else {
        // Kconfig 開咗 I2S 但腳位未設好：唔好扮有聲，亦唔好靜默 fallback null。
        // 唔註冊 backend → nc_audio_mode_start() 回 no_backend；task 保持 idle。
        ESP_LOGE(TAG,
                 "CONFIG_NETCORE_AUDIO_I2S=y 但腳位無效（BCK=%d WS=%d DOUT=%d MCLK=%d "
                 "XSMT=%d）→ 唔註冊 audio backend；audio.tracks 會回 no_backend",
                 (int)CONFIG_NETCORE_AUDIO_I2S_BCK_GPIO,
                 (int)CONFIG_NETCORE_AUDIO_I2S_WS_GPIO,
                 (int)CONFIG_NETCORE_AUDIO_I2S_DOUT_GPIO,
                 (int)CONFIG_NETCORE_AUDIO_I2S_MCLK_GPIO,
                 (int)CONFIG_NETCORE_AUDIO_I2S_XSMT_GPIO);
        for (;;) {
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
        }
    }
#else
    // I2S 未開：用明示 null sink（只行時間軸、唔出聲）。大聲 log，唔係靜默降級。
    sink.ctx = &s_null_ctx;
    sink.name = "null";
    sink.kind = (uint8_t)NC_AUDIO_SINK_NULL;
    sink.open = null_open;
    sink.write = null_write;
    sink.close = null_close;
    ESP_LOGW(TAG,
             "CONFIG_NETCORE_AUDIO_I2S 未開 → sink=null（只行時間軸、唔出聲；"
             "要出聲請開 I2S 同設 BCK／WS／DOUT GPIO）");
#endif

    const esp_err_t e = nc_audio_backend_register(&sink);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "audio backend 註冊失敗：%s", esp_err_to_name(e));
        return;
    }
    ESP_LOGI(TAG, "audio_task 開始：sink=%s（44.1 kHz／16-bit／stereo）",
             sink.name);

    for (;;) {
        const int r = nc_audio_mode_pump(s_pcm, NC_AUDIO_PUMP_FRAMES, 200);
        if (r == 0) {
            // idle：等 start／stop 的 wake；timeout 只係保險。
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
        } else if (r < 0) {
            // pump 已經收咗 session（sink error）；細 delay 再等下一次 wake。
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
}

static esp_err_t audio_start(const nc_task_res_view_t *res, int nres)
{
    (void)res;
    (void)nres;
    if (s_mutex == NULL) {
        s_mutex = xSemaphoreCreateMutex();
    }
    if (s_idle_sem == NULL) {
        s_idle_sem = xSemaphoreCreateBinary();
    }
    if (s_mutex == NULL || s_idle_sem == NULL) {
        return ESP_ERR_NO_MEM;
    }
    s_task_handle = NULL;
    return ESP_OK;
}

static void audio_stop(void)
{
    nc_audio_mode_stop();
    for (int i = 0; i < 200; i++) {
        nc_audio_status_t st;
        nc_audio_mode_status(&st);
        if (!st.active) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    (void)nc_audio_backend_unregister();
}

static const nc_task_loop_t s_loops[] = {
    {
        // 播 WAV 要讀 FAT（SPI flash → IDF disable cache）；同 player_read 一樣
        // 唔可以放 PSRAM stack。stack 6144：engine render 約 1 KB＋I2S write。
        .name = "audio_loop",
        .fn = audio_loop,
        .stack = 6144,
        .stack_in_ext = false,
        .prio = 5,
        .core = NC_TASK_CORE_ANY,
        .layer = 6,
        .period_ms = 0,
        .watchdog = false,
    },
};

static const nc_task_t s_task = {
    .name = NC_AUDIO_TASK_NAME,
    .is_task = true,
    .kind = NC_TASK_NORMAL,
    .level = 4,
    .order = 28,          // 排喺 player_mix（26）／player_read（27）之後
    .on_start = audio_start,
    .on_stop = audio_stop,
    .loops = s_loops,
    .nloops = 1,
};

NC_TASK_AUTO_REG(audio, &s_task);

#endif  // CONFIG_NETCORE_AUDIO
