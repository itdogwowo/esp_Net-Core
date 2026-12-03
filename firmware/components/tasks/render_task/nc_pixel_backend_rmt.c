// nc_pixel_backend_rmt.c — 渲染器 ↔ RMT 的轉接層：單線歸零碼（WS2812 家族）。
//
// 分層（同 nc_i80_out.c／nc_pixel_backend_spi.c 一樣）：
//   · driver/drv_rmt：RMT channel／tick／encoder／完成回呼 —— 通用，唔識 pixel
//   · 這一支：**應用政策** —— 只吃歸零碼格式、把 timing 換成 bit 波形、
//     每幀編成線材 bytes、reset gap 檢查、環的 acquire／release
//   · sw/pixel：環＋編碼器（GRB／GRBW 次序由 codec 決定）
//
// 為什麼 reset 唔寫入波形：
//   WS2812 的 latch 是「拉低 ≥ 50 µs」。bytes encoder 送完最後一個 bit 之後
//   line 保持 eot_level（低），而 render 節拍係 20 ms（4 子幀 5 ms）——遠大於 reset。
//   所以 driver 唔加 reset symbol（加就會多 4 B／bit 的內部 RAM 符號）；
//   這一支只做兩件事：唔准兩幀排隊（排隊＝中間冇 low gap）、量 gap 做診斷。
#include <sdkconfig.h>

#if CONFIG_NETCORE_PIXEL_RMT

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nc_hw.h"
#include "nc_render.h"
#include "nc_rmt_drv.h"

static const char *TAG = "px_rmt";

#define RMT_SLOTS_MAX NC_RMT_DRV_SLOTS_MAX

typedef struct {
    nc_pixel_backend_t be;
    nc_pixel_codec_t  *codec;
    uint32_t           px;
    uint32_t           lane_bytes;
    uint32_t           nbytes;                // 一幀線材 bytes
    uint32_t           frame_us;              // 理論傳輸時間（一個 frame）
    uint32_t           reset_us;              // 格式要求的 reset（拉低）時間
    uint32_t           gap_drop;              // 因為 reset gap 不足而唔交的幀
    uint32_t           busy_drop;             // 上一幀仲在飛而唔交的幀
    int64_t            last_submit_us;        // 上一次成功提交的時間（0 = 未交過）
    uint8_t            slots;
    uint16_t           zone_px;               // 抖動相位區（0 = 整條一區）
    const uint8_t     *pay[RMT_SLOTS_MAX];    // 這一格屬於環的哪一份 payload
    uint32_t           seq[RMT_SLOTS_MAX];
    uint8_t            sent[RMT_SLOTS_MAX];   // 已 submit、等傳輸完成
    nc_px_format_t     fmt;
    int                next;
} rmt_be_t;

static rmt_be_t s_be;

// driver.json 的 timing 是「幾個 clk cell」：bit 週期 = bit_cells × (1/clk_hz)，
// T0H／T1H 同理。換成 RMT tick（1/resolution 秒）之後就是兩個 symbol。
// 回 false = 時序不合理（唔可以靜默送出一個錯波形）。
static bool wave_to_bits(const nc_px_wave_cfg_t *w, uint32_t res,
                         rmt_symbol_word_t *b0, rmt_symbol_word_t *b1,
                         uint32_t *period_ticks_out)
{
    if (w == NULL || b0 == NULL || b1 == NULL || w->clk_hz == 0 || w->bit_cells == 0 ||
        res == 0 || w->t0h == 0 || w->t1h == 0) {
        return false;
    }
    const uint64_t clk = w->clk_hz;
    const uint64_t t0 = ((uint64_t)w->t0h * res + clk / 2u) / clk;
    const uint64_t t1 = ((uint64_t)w->t1h * res + clk / 2u) / clk;
    const uint64_t period = ((uint64_t)w->bit_cells * res + clk / 2u) / clk;
    // WS2812 家族：高電平 T0H < T1H，兩者都要短過 bit 週期；duration 是 15-bit。
    if (t0 == 0 || t1 == 0 || !(t0 < t1) || !(t1 < period) || period > 0x7FFFu) {
        return false;
    }
    *b0 = (rmt_symbol_word_t){
        .duration0 = (uint16_t)t0, .level0 = 1,
        .duration1 = (uint16_t)(period - t0), .level1 = 0,
    };
    *b1 = (rmt_symbol_word_t){
        .duration0 = (uint16_t)t1, .level0 = 1,
        .duration1 = (uint16_t)(period - t1), .level1 = 0,
    };
    if (period_ticks_out != NULL) {
        *period_ticks_out = (uint32_t)period;
    }
    return true;
}

static bool rmt_acquire(nc_pixel_backend_t *b, uint32_t post_seq, uint32_t *slot,
                        const uint8_t **payload, uint32_t *px, uint32_t *seq)
{
    rmt_be_t *d = (rmt_be_t *)b->ctx;
    // 取格政策見 nc_px_ring_take()：嚴格 FIFO（一格都唔可以跳）。
    const uint8_t *p = nc_px_ring_take(b->ring, post_seq, NULL, seq);
    if (p == NULL) {
        return false;
    }
    for (uint32_t i = 0; i < d->slots; i++) {
        const uint32_t k = (uint32_t)((d->next + i) % d->slots);
        if (d->seq[k] == 0) {
            d->next = (int)((k + 1u) % d->slots);
            d->seq[k] = *seq;
            d->pay[k] = p;
            d->sent[k] = 0;
            *slot = k;
            *payload = p;
            *px = d->px;
            return true;
        }
    }
    nc_px_ring_untake(b->ring, *seq);
    return false;
}

static bool rmt_encode(nc_pixel_backend_t *b, uint32_t slot)
{
    rmt_be_t *d = (rmt_be_t *)b->ctx;
    if (slot >= d->slots || d->pay[slot] == NULL) {
        return false;
    }
    nc_px_codec_frame(d->codec, d->seq[slot]);
    uint8_t *out = nc_rmt_drv_slot_buf((int)slot);
    if (out == NULL) {
        return false;
    }
    const uint8_t *p = d->pay[slot];
    for (uint32_t i = 0; i < d->px; i++) {
        const uint32_t zone = (d->zone_px == 0) ? 0u : (i / d->zone_px);
        const uint32_t n = nc_px_codec_lane_px(d->codec, p + i * NC_PX_BPP, zone,
                                               out + i * d->lane_bytes);
        if (n != d->lane_bytes) {
            return false;
        }
    }
    return true;
}

static bool rmt_submit(nc_pixel_backend_t *b, uint32_t slot, uint32_t seq)
{
    (void)seq;
    rmt_be_t *d = (rmt_be_t *)b->ctx;
    const int64_t now = esp_timer_get_time();

    // ① 上一幀仲未送完：唔可以排隊。RMT 會把兩筆 transaction 接住送，
    //    中間冇 50 µs low → 燈鏈會當成同一幀（多出的 bit 被忽略／錯位）。
    if (nc_rmt_drv_inflight() > 0) {
        d->busy_drop++;
        d->seq[slot] = 0;
        d->pay[slot] = NULL;
        d->sent[slot] = 0;
        return false;
    }
    // ② 距離上一幀送完的時間不足 reset：今次唔交（下一個節拍再試）。
    if (d->last_submit_us != 0) {
        const int64_t since_start = now - d->last_submit_us;
        const int64_t since_end = since_start - (int64_t)d->frame_us;
        if (since_end < (int64_t)d->reset_us) {
            d->gap_drop++;
            d->seq[slot] = 0;
            d->pay[slot] = NULL;
            d->sent[slot] = 0;
            return false;
        }
    }
    if (!nc_rmt_drv_submit_bytes((int)slot, d->nbytes)) {
        d->seq[slot] = 0;
        d->pay[slot] = NULL;
        d->sent[slot] = 0;
        return false;
    }
    d->last_submit_us = now;
    d->sent[slot] = 1;
    return true;
}

static void rmt_reclaim(nc_pixel_backend_t *b)
{
    rmt_be_t *d = (rmt_be_t *)b->ctx;
    for (uint32_t i = 0; i < d->slots; i++) {
        if (d->seq[i] != 0 && d->sent[i] && nc_rmt_drv_slot_done((int)i)) {
            nc_px_ring_release(b->ring, d->seq[i]);
            d->seq[i] = 0;
            d->pay[i] = NULL;
            d->sent[i] = 0;
        }
    }
}

static size_t rmt_json(nc_pixel_backend_t *b, char *out, size_t cap)
{
    rmt_be_t *d = (rmt_be_t *)b->ctx;
    const int n = snprintf(out, cap,
                           "\"fmt\":\"%s\",\"px\":%u,\"bytes\":%u,\"res\":%u,"
                           "\"dma\":%d,\"slots\":%u,\"submitted\":%u,\"done\":%u,"
                           "\"fail\":%u,\"inflight\":%u,\"gap_drop\":%u,\"busy_drop\":%u}",
                           nc_px_format_name(d->fmt), (unsigned)d->px, (unsigned)d->nbytes,
                           (unsigned)nc_rmt_drv_resolution(), nc_rmt_drv_dma() ? 1 : 0,
                           (unsigned)d->slots, (unsigned)nc_rmt_drv_submitted(),
                           (unsigned)nc_rmt_drv_done_count(), (unsigned)nc_rmt_drv_fail(),
                           (unsigned)nc_rmt_drv_inflight(),
                           (unsigned)d->gap_drop, (unsigned)d->busy_drop);
    return (n > 0 && (size_t)n < cap) ? (size_t)n : 0;
}

static void rmt_be_free(rmt_be_t *d)
{
    if (d->codec != NULL) {
        nc_px_codec_free(d->codec);
        d->codec = NULL;
    }
    nc_rmt_drv_uninstall();
}

nc_pixel_backend_t *nc_px_backend_rmt(const nc_px_rmt_cfg_t *cfg)
{
    if (cfg == NULL || cfg->px == 0) {
        return NULL;
    }
    const nc_px_formatspec_t *spec = nc_px_format_spec(cfg->fmt);
    if (spec == NULL) {
        return NULL;
    }
    if (spec->clk) {
        // 時脈式燈（WS2801／APA102）唔屬 RMT：它們要一條 SCLK，走 SPI 後端。
        ESP_LOGE(TAG, "格式 %s 有時脈線（不是歸零碼）→ RMT 後端唔建立（用 spi）",
                 nc_px_format_name(cfg->fmt));
        return NULL;
    }
    if (cfg->pin < 0 || cfg->pin > 48) {
        ESP_LOGE(TAG, "RMT 腳位 %d 無效", cfg->pin);
        return NULL;
    }
    if (nc_hw_reserved(cfg->pin)) {
        ESP_LOGE(TAG, "GPIO%d 是保留腳（PSRAM／flash／USB／console／strapping）→ 換腳",
                 cfg->pin);
        return NULL;
    }

    rmt_be_t *d = &s_be;
    rmt_be_free(d);
    memset(d, 0, sizeof(*d));
    d->px = cfg->px;
    d->slots = (uint8_t)((cfg->slots < 2) ? 2u : cfg->slots);
    if (d->slots > RMT_SLOTS_MAX) {
        d->slots = RMT_SLOTS_MAX;
    }
    d->fmt = cfg->fmt;
    d->lane_bytes = spec->lane_bytes;
    d->nbytes = d->px * d->lane_bytes;
    d->reset_us = (spec->reset_us_hint > 0) ? spec->reset_us_hint : 50u;

    nc_px_codec_cfg_t cc = {
        .fmt = cfg->fmt,
        .wave = cfg->wave,
        .bits = (uint8_t)((cfg->dither_bits < 8) ? 8 : cfg->dither_bits),
        .dither_mode = cfg->dither_mode,
        .zone_px = cfg->zone_px,
        .px = d->px,
        .bright = 255,
    };
    d->codec = nc_px_codec_init(nc_px_codec_new(), &cc);
    if (d->codec == NULL) {
        return NULL;
    }
    d->zone_px = cfg->zone_px;

    rmt_symbol_word_t bit0, bit1;
    uint32_t period_ticks = 0;
    const uint32_t res = CONFIG_NETCORE_PIXEL_RMT_RESOLUTION_HZ;
    if (!wave_to_bits(&cfg->wave, res, &bit0, &bit1, &period_ticks)) {
        ESP_LOGE(TAG, "RMT 時序不合理（clk %u、bit_cells %u、t0h %u、t1h %u、res %u）→ 停用",
                 (unsigned)cfg->wave.clk_hz, (unsigned)cfg->wave.bit_cells,
                 (unsigned)cfg->wave.t0h, (unsigned)cfg->wave.t1h, (unsigned)res);
        rmt_be_free(d);
        return NULL;
    }
    d->frame_us = (uint32_t)(((uint64_t)d->nbytes * 8u * period_ticks * 1000000u) / res);

    (void)nc_hw_claim(cfg->pin, "pixel", "rmt", NC_HW_CLAIM_WRITE);

#ifdef CONFIG_NETCORE_PIXEL_RMT_DMA
    const bool use_dma = true;
#else
    const bool use_dma = false;
#endif
    nc_rmt_drv_cfg_t dc = {
        .pin = cfg->pin,
        .resolution_hz = res,
        .slot_bytes = d->nbytes,
        .mem_block_symbols = (uint16_t)CONFIG_NETCORE_PIXEL_RMT_MEM_SYMBOLS,
        .slots = d->slots,
        .with_dma = use_dma,
        .invert_out = false,
    };
    esp_err_t err = nc_rmt_drv_install(&dc);
#if defined(SOC_RMT_SUPPORT_DMA) && SOC_RMT_SUPPORT_DMA
    if (err == ESP_ERR_NOT_SUPPORTED && dc.with_dma) {
        // 有啲封裝／舊 revision 會話 DMA 唔支援；明示降級（W）再試一次。
        ESP_LOGW(TAG, "RMT DMA 唔支援 → 改用 no-DMA（效能會差，但波形一樣）");
        dc.with_dma = false;
        err = nc_rmt_drv_install(&dc);
    }
#endif
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "RMT driver 安裝失敗（pin=%d、%u B、dma=%d）：%s",
                 cfg->pin, (unsigned)d->nbytes, dc.with_dma ? 1 : 0, esp_err_to_name(err));
        rmt_be_free(d);
        return NULL;
    }
    if (nc_rmt_drv_set_bits(&bit0, &bit1, true) != ESP_OK) {
        ESP_LOGE(TAG, "RMT bytes encoder 建立失敗");
        rmt_be_free(d);
        return NULL;
    }
    d->slots = (uint8_t)nc_rmt_drv_slots();

    (void)snprintf(d->be.name, sizeof(d->be.name), "rmt");
    d->be.lanes = 1;
    d->be.ctx = d;
    d->be.acquire = rmt_acquire;
    d->be.encode = rmt_encode;
    d->be.submit = rmt_submit;
    d->be.reclaim = rmt_reclaim;
    d->be.json = rmt_json;
    ESP_LOGI(TAG, "RMT adapter 就緒：%s、%u 顆、一幀 %u B、%.2f ms、%s、reset ≥ %u µs、%u 槽",
             nc_px_format_name(cfg->fmt), (unsigned)d->px, (unsigned)d->nbytes,
             (double)d->frame_us / 1000.0, nc_rmt_drv_dma() ? "DMA" : "no-DMA",
             (unsigned)d->reset_us, (unsigned)d->slots);
    return &d->be;
}

#else   // !CONFIG_NETCORE_PIXEL_RMT

#include "nc_render.h"

nc_pixel_backend_t *nc_px_backend_rmt(const nc_px_rmt_cfg_t *cfg)
{
    (void)cfg;
    return NULL;
}

#endif  // CONFIG_NETCORE_PIXEL_RMT
