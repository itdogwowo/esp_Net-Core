// nc_i80_out.c — I80 輸出轉接層（renderer 側；唔含 pixel 命名、唔碰 driver 內部）。
//
// 分層（2026-11-19 更名）：
//   · driver/drv_i80：I80 bus／PCLK／DMA 槽／完成回呼 —— 通用，完全唔識 pixel
//   · 這一支：I80 輸出政策（lane 合成、腳位 claim、slot↔seq、環的 acquire/release）
//   · sw/pixel：環＋編碼器＋效果；render_task：節拍與後端編排
//   · 新增第二個 I80 使用者時，改這裡與 drv_i80，不用動編碼器
//
// 多 lane 合成：codec 每條 lane 輸出一串「單元」（每單元 1 byte，0/1）。
//   這裡把 lane0..laneN 的單元 OR 起來 → 一個 I80 byte（bit0 = D0 = lane0 的資料）。
//   各 lane 時序完全同步（同 bit_cells、同 reset），所以不需要額外對齊。
#include <sdkconfig.h>

#if CONFIG_NETCORE_PIXEL_I80

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "nc_hw.h"
#include "nc_i80_drv.h"
#include "nc_render.h"

static const char *TAG = "i80_out";

#define I80_SLOTS_MAX NC_I80_DRV_SLOTS_MAX
#define I80_LANES_MAX 16                       // 8-bit = 8、16-bit = 16
#define I80_PINS_MAX  18                       // D0..D15、WR、DC（16-bit 模式）

typedef struct {
    nc_pixel_backend_t  be;
    nc_pixel_codec_t   *codec[I80_LANES_MAX]; // 每條 lane 一個（各自的抖動狀態）
    uint32_t            px;                 // 每條 lane 最多幾顆（max line px）
    uint32_t            ring_px;            // canonical frame px（Σ line px）
    uint32_t            units;              // 整幀（含 reset）＝ 一個「大槽」的大小
    uint32_t            units_chunk;        // 一個 DMA 槽實際放幾個 word（分段 = 一塊）
    uint32_t            chunk_px;           // 一次 DMA 送幾顆（0／≥px = 唔分段）
    uint32_t            nchunk;             // 一幀分幾塊（= ceil(px / chunk_px)）
    uint32_t            cur_seq;            // 進行中的環格 seq（0 = 冇）
    uint32_t            cur_off;            // 下一塊由第幾 px 開始
    const uint8_t      *cur_pay;            // 進行中的環格 payload
    uint8_t             n_line;             // >0 = 逐線獨立來源
    bool                seg_mask;           // DMA 槽已預填 pattern → 只寫 mask word
    uint16_t            line_px[16];
    uint32_t            line_off[16];
    uint8_t             lanes;
    uint8_t             bus_width;           // 8 或 16
    uint8_t             slots;
    uint8_t             busy[I80_SLOTS_MAX];// 已 submit、等 slot_done
    uint32_t            nbytes[I80_SLOTS_MAX]; // 這一格要送幾個 byte（分段時 < slot_bytes）
    const uint8_t      *pay[I80_SLOTS_MAX]; // 這一格屬於環的哪一份 payload
    uint32_t            seq[I80_SLOTS_MAX]; // 這一格負責「還」哪一格環（0 = 唔還）
    int                 next;
} i80_be_t;

static i80_be_t s_be;

static bool i80_acquire(nc_pixel_backend_t *b, uint32_t post_seq, uint32_t *slot,
                        const uint8_t **payload, uint32_t *px, uint32_t *seq)
{
    i80_be_t *d = (i80_be_t *)b->ctx;
    // 分段模式：一幀要分 nchunk 次 acquire／encode／submit。第一塊才由環取格，
    // 之後每塊都沿用同一格（cur_pay／cur_off 記住進度），最後一塊交完才還格。
    if (d->cur_pay == NULL) {
        // 取格政策見 nc_px_ring_take()：多子幀＝逐格 FIFO，單子幀＝最新優先。
        const uint8_t *p = nc_px_ring_take(b->ring, post_seq, NULL, seq);
        if (p == NULL) {
            nc_render_stat_starve(1);          // 環裏冇新格：生產者（paint）未出幀
            return false;
        }
        d->cur_pay = p;
        d->cur_seq = *seq;
        d->cur_off = 0;
    }
    for (uint32_t i = 0; i < d->slots; i++) {
        const uint32_t k = (uint32_t)((d->next + i) % d->slots);
        if (!d->busy[k] && d->seq[k] == 0) {
            d->next = (int)((k + 1u) % d->slots);
            d->pay[k] = d->cur_pay;
            *slot = k;
            *payload = d->cur_pay;
            *px = d->ring_px;
            *seq = d->cur_seq;
            return true;
        }
    }
    // 全部在飛：本輪就不要了（下一輪 reclaim 之後再試）。環格仍在 cur_pay，
    // 下一輪由同一個 offset 續，唔會掉格。
    nc_render_stat_starve(2);                  // DMA 槽全部在飛：DMA／reclaim 追唔上
    if (d->cur_off == 0) {
        // 一格都未交出去 → 環格要還（否則阻住最新格）
        nc_px_ring_untake(b->ring, *seq);
        d->cur_pay = NULL;
        d->cur_seq = 0;
    }
    return false;
}

static bool i80_encode(nc_pixel_backend_t *b, uint32_t slot)
{
    i80_be_t *d = (i80_be_t *)b->ctx;
    if (slot >= d->slots || d->cur_pay == NULL) {
        return false;
    }
    const uint8_t *p = d->cur_pay;
    uint8_t *out = nc_i80_drv_slot_buf((int)slot);
    if (out == NULL) {
        return false;
    }
    for (uint8_t k = 0; k < d->lanes; k++) {
        if (d->codec[k] == NULL) {
            return false;
        }
        nc_px_codec_frame(d->codec[k], d->cur_seq);
    }
    // 2026-11-28：逐線獨立來源（每條 lane 自己的 px／offset）。
    if (d->n_line > 0) {
        // 分段（chunk）：只編這一段，輸出由 out[0] 開始，送出 byte 數 = 真正寫了幾個 word。
        const uint32_t px0 = d->cur_off;
        uint32_t cnt = (d->chunk_px == 0 || px0 + d->chunk_px > d->px)
                           ? (d->px - px0) : d->chunk_px;
        if (cnt == 0) {
            return false;
        }
        uint32_t tick = 0;
        if (d->seg_mask) {
            tick = nc_px_codec_pack_bus_seg_mask_range(d->codec, p, d->line_px, d->line_off,
                                                       d->lanes, d->px, out, d->bus_width,
                                                       px0, cnt);
        } else {
            tick = nc_px_codec_pack_bus_seg(d->codec, p, d->line_px, d->line_off,
                                            d->lanes, d->px, out, d->bus_width);
            // 未預填 pattern 時只能整幀一次過寫（分段要靠 seg_mask 的固定 word）
            cnt = d->px;
        }
        if (tick == 0) {
            return false;
        }
        d->nbytes[slot] = tick * (uint32_t)(d->bus_width / 8);
        d->cur_off = px0 + cnt;
        d->be.chunk_i = (uint8_t)((d->chunk_px == 0) ? 0u : (px0 / d->chunk_px));
        if (d->cur_off >= d->px) {
            // 最後一塊：由這一格負責還環（DMA 完成後才還 → 唔會 torn frame）
            d->seq[slot] = d->cur_seq;
            d->cur_pay = NULL;
            d->cur_seq = 0;
            d->cur_off = 0;
        }
        return true;
    }
    // 單 lane／8-bit：直接用「線材 byte → 波形 LUT」的 memcpy 路徑。
    // 廣播路徑係逐 tick 寫；1 lane 時舊 merge8 一次寫 8 tick 反而快（實測 64 px：
    // pack_bus 840 µs vs 舊路徑 357 µs）。所以 1 lane 保留最直接的那條。
    if (d->lanes == 1 && d->bus_width == 8) {
        return nc_px_codec_wave_frame(d->codec[0], p, d->px, out, d->units) != 0;
    }
    // Task 6：一次過「展開＋轉置」，直接寫 DMA 槽；唔再經每條 lane 的 packed
    // 中間緩衝（16×600 舊路徑 16 × 5,400 B ＝ 86.4 KB 寫＋讀，新路徑 0）。
    // 8-bit／無抖動行廣播快路徑；12-bit dither 行完整 8×8 轉置（host 逐 byte 對拍）。
    return nc_px_codec_pack_bus(d->codec, p, d->px, out, d->lanes, d->bus_width) != 0;
}

static bool i80_submit(nc_pixel_backend_t *b, uint32_t slot, uint32_t seq)
{
    (void)seq;
    i80_be_t *d = (i80_be_t *)b->ctx;
    if (slot >= d->slots || d->busy[slot]) {
        return false;
    }
    // 分段時只送真正寫過的 byte 數（其餘 word 是固定的 pattern，唔會變）
    const uint32_t nb = (d->nbytes[slot] != 0) ? d->nbytes[slot]
                                               : nc_i80_drv_slot_bytes();
    if (!nc_i80_drv_submit_cmd((int)slot, -1, nb)) {
        d->seq[slot] = 0;
        d->pay[slot] = NULL;
        // 送出失敗：整幀放棄（唔可以留住 cur_pay 指向已經還了的環格）
        d->cur_pay = NULL;
        d->cur_seq = 0;
        d->cur_off = 0;
        return false;
    }
    d->busy[slot] = 1;
    return true;
}

static void i80_reclaim(nc_pixel_backend_t *b)
{
    i80_be_t *d = (i80_be_t *)b->ctx;
    for (uint32_t i = 0; i < d->slots; i++) {
        if (!d->busy[i] || !nc_i80_drv_slot_done((int)i)) {
            continue;
        }
        d->busy[i] = 0;
        // DMA 完成了才可以還格（P6 陷阱 1：提前還 = torn frame）。
        // 分段時只有「最後一塊」那一格記住 seq，所以一幀只會還一次。
        if (d->seq[i] != 0) {
            nc_px_ring_release(b->ring, d->seq[i]);
            d->seq[i] = 0;
        }
        d->pay[i] = NULL;
    }
}

static size_t i80_json(nc_pixel_backend_t *b, char *out, size_t cap)
{
    i80_be_t *d = (i80_be_t *)b->ctx;
    const int n = snprintf(out, cap,
                           "\"lanes\":%u,\"width\":%u,\"px\":%u,\"units\":%u,\"slots\":%u,"
                           "\"chunk_px\":%u,\"nchunk\":%u,\"slot_b\":%u,"
                           "\"submitted\":%u,\"done\":%u,\"fail\":%u,\"inflight\":%u,"
                           "\"under\":%u,\"pclk\":%u}",
                           (unsigned)d->lanes, (unsigned)d->bus_width, (unsigned)d->px,
                           (unsigned)d->units, (unsigned)d->slots,
                           (unsigned)d->chunk_px, (unsigned)d->nchunk,
                           (unsigned)(d->units_chunk * (uint32_t)(d->bus_width / 8)),
                           (unsigned)nc_i80_drv_submitted(),
                           (unsigned)nc_i80_drv_done_count(), (unsigned)nc_i80_drv_fail(),
                           (unsigned)nc_i80_drv_inflight(),
                           (unsigned)nc_i80_drv_underrun(),
                           (unsigned)nc_i80_drv_pclk());
    return (n > 0 && (size_t)n < cap) ? (size_t)n : 0;
}

static void i80_be_free(i80_be_t *d)
{
    for (int ln = 0; ln < I80_LANES_MAX; ln++) {
        if (d->codec[ln] != NULL) {
            nc_px_codec_free(d->codec[ln]);
            d->codec[ln] = NULL;
        }
    }
    nc_i80_drv_uninstall();
}

nc_pixel_backend_t *nc_px_backend_i80(const nc_px_i80_cfg_t *cfg)
{
    if (cfg == NULL || cfg->pins == NULL || cfg->px == 0) {
        return NULL;
    }
    i80_be_t *d = &s_be;
    i80_be_free(d);
    memset(d, 0, sizeof(*d));
    d->bus_width = (cfg->bus_width == 16) ? 16u : 8u;
    d->lanes = (uint8_t)((cfg->lanes == 0) ? 1u : cfg->lanes);
    if (d->lanes > d->bus_width) {
        d->lanes = d->bus_width;               // 8-bit 最多 8 lane、16-bit 最多 16
    }
    d->px = (cfg->dma_px > 0) ? cfg->dma_px : cfg->px;
    d->ring_px = (cfg->ring_px > 0) ? cfg->ring_px : d->px;
    d->n_line = (cfg->n_line > 16) ? 16 : cfg->n_line;
    // 分段：只有 16-bit 逐線（seg_mask 預填 pattern）才分得開——每塊的固定 word
    // 開機填一次，之後每塊只寫 mask；唔係這條路就強制整幀一筆（nchunk = 1）。
    d->chunk_px = (cfg->chunk_px > 0 && cfg->chunk_px < d->px && d->n_line > 0 &&
                   d->bus_width == 16) ? cfg->chunk_px : d->px;
    d->nchunk = (d->chunk_px >= d->px) ? 1u : ((d->px + d->chunk_px - 1u) / d->chunk_px);
    if (d->n_line > 0) {
        uint32_t off = 0;
        for (uint8_t k = 0; k < d->n_line; k++) {
            d->line_px[k] = cfg->line_px[k];
            d->line_off[k] = off;
            off += cfg->line_px[k];
        }
        if (off < d->ring_px) {
            d->ring_px = off;      // Σ line px 才是 canonical frame
        }
    }

    nc_px_codec_cfg_t cc = {
        .fmt = cfg->fmt,
        .wave = cfg->wave,
        .bits = (uint8_t)((cfg->dither_bits < 8) ? 8 : cfg->dither_bits),
        .dither_mode = cfg->dither_mode,
        .zone_px = cfg->zone_px,
        .px = d->px,
        .bright = 255,
    };
    if (cc.wave.bit_cells == 0) {
        nc_px_wave_default(cfg->fmt, &cc.wave);
    }
    if (cfg->pclk_hz != 0) {
        cc.wave.clk_hz = cfg->pclk_hz;
    }
    for (uint8_t ln = 0; ln < d->lanes; ln++) {
        d->codec[ln] = nc_px_codec_init(nc_px_codec_new(), &cc);
        if (d->codec[ln] == NULL) {
            i80_be_free(d);
            return NULL;
        }
    }
    d->units = nc_px_codec_total_units(d->codec[0]);
    if (d->units == 0) {
        ESP_LOGE(TAG, "一幀 0 B（px=%u）", (unsigned)d->px);
        i80_be_free(d);
        return NULL;
    }
    // 分段時 DMA 槽只放「一塊」的 word：[active][mask][0] × 每 px 24 bit × bit_cells。
    // 由整幀 units 按 px 比例拆（codec 的 spec 欄位在這層係 opaque），尾數 +16 word 餘裕。
    d->units_chunk = (d->nchunk <= 1)
                         ? d->units
                         : (uint32_t)(((uint64_t)d->units * d->chunk_px + d->px - 1u) /
                                      d->px) + 16u;
    if (d->units_chunk > d->units) {
        d->units_chunk = d->units;
    }
    // Task 6：一次過轉置，唔再配置每條 lane 的 packed 中間緩衝
    //（16×600 舊版 8 × 5,400 B ＝ 43.2 KB PSRAM；新版 0）。
    // 2026-12-02 修正：舊版這行寫死「（internal）」而且 d->slots 這時仍然是 0
    //（要 install 之後才填）→ 16×600 明明係 3 × 86,400 B PSRAM，log 卻報「× 0（internal）」，
    // 同 driver 真正的政策（>48 KB 就落 PSRAM，見 nc_i80_drv_direct.c:430）對不上，
    // 之前查記憶體時就係被這行誤導。
    {
        const size_t slot_b = (size_t)d->units_chunk * (uint32_t)(d->bus_width / 8);
        const uint32_t nslots = (cfg->slots < 2u) ? 2u : (uint32_t)cfg->slots;
        const uint32_t per_clock = (uint32_t)(d->bus_width / 8);
        ESP_LOGI(TAG, "預算：px=%u lanes=%u bus=%u-bit → 一次過轉置（冇 packed 中間緩衝）、"
                      "DMA 槽 %u B × %u（%s；一筆 %.2f ms 線路時間；一幀 %u 塊 × %u px）",
                 (unsigned)d->px, (unsigned)d->lanes, (unsigned)d->bus_width,
                 (unsigned)slot_b, (unsigned)nslots,
                 (slot_b * nslots <= 48u * 1024u) ? "internal"
                                                  : "PSRAM（槽總數 > 48 KB）",
                 (double)slot_b * 1000.0 /
                     ((double)cc.wave.clk_hz * (double)per_clock),
                 (unsigned)d->nchunk, (unsigned)d->chunk_px);
    }

    // ① 政策：要用的腳都要有效、唔可以重複、唔可以踩保留腳。
    //    GPIO3 在 S3 是 strapping（JTAG signal source），但 boot 之後當 WS2812 資料線
    //    冇問題（LED 的 DIN 是高阻抗輸入）；LED Textkit（GPIO1–5）要用它，所以只准
    //    這一個例外，其餘保留腳照樣擋。
    //
    //    DIRECT 版只 route 真正接燈的 lane → 只需要檢查／claim lanes 支；
    //    esp_lcd 版仍然要 bus_width+2 支（data＋WR＋DC）。
#if CONFIG_NETCORE_PIXEL_I80_DIRECT
    const int pin_n = (int)d->lanes;
#else
    const int pin_n = (int)d->bus_width + 2;
#endif
    for (int i = 0; i < pin_n; i++) {
        if (cfg->pins[i] < 0 || cfg->pins[i] > 48) {
            ESP_LOGE(TAG, "I80 腳位第 %d 個 = %d 不是有效 GPIO", i + 1, cfg->pins[i]);
            i80_be_free(d);
            return NULL;
        }
        const bool lane_pin = (i < d->lanes);
        const bool allow_strap = lane_pin && cfg->pins[i] == 3;
        if (nc_hw_reserved(cfg->pins[i])) {
            if (!allow_strap) {
                ESP_LOGE(TAG, "GPIO%d 是保留腳（PSRAM／flash／USB／console／strapping）→ 換腳",
                         cfg->pins[i]);
                i80_be_free(d);
                return NULL;
            }
            ESP_LOGW(TAG, "GPIO3 是 strapping 腳，但當 I80 資料線使用（LED Textkit）");
        }
        for (int j = 0; j < i; j++) {
            if (cfg->pins[j] == cfg->pins[i]) {
                ESP_LOGE(TAG, "GPIO%d 重複（第 %d 與第 %d 個）", cfg->pins[i], j + 1, i + 1);
                i80_be_free(d);
                return NULL;
            }
        }
    }
#if CONFIG_NETCORE_PIXEL_I80_DIRECT
    // 「有登記才生效」：wr／dc／cs 三個選填控制腳，>=0 就同 lane 腳一樣要檢查＋claim；
    // 冇寫（-1）就完全唔理。唔會像 esp_lcd 那樣「缺 wr／dc 就整條 lane 唔建立」。
    for (int k = 0; k < 3; k++) {
        const int pin = (k == 0) ? cfg->wr : ((k == 1) ? cfg->dc : cfg->cs);
        if (pin < 0) {
            continue;
        }
        if (pin > 48) {
            ESP_LOGE(TAG, "控制腳（%s）= %d 不是有效 GPIO",
                     (k == 0) ? "wr" : ((k == 1) ? "dc" : "cs"), pin);
            i80_be_free(d);
            return NULL;
        }
        if (nc_hw_reserved(pin)) {
            ESP_LOGE(TAG, "GPIO%d 是保留腳（PSRAM／flash／USB／console／strapping）→ 換腳", pin);
            i80_be_free(d);
            return NULL;
        }
        for (int i = 0; i < (int)d->lanes; i++) {
            if (cfg->pins[i] == pin) {
                ESP_LOGE(TAG, "GPIO%d 重複（已用作 lane）", pin);
                i80_be_free(d);
                return NULL;
            }
        }
        for (int j = 0; j < k; j++) {
            const int prev = (j == 0) ? cfg->wr : ((j == 1) ? cfg->dc : cfg->cs);
            if (prev == pin) {
                ESP_LOGE(TAG, "GPIO%d 重複（控制腳之間）", pin);
                i80_be_free(d);
                return NULL;
            }
        }
    }
#endif
    for (int i = 0; i < pin_n; i++) {
        const bool is_wr = (i == d->bus_width);
        const bool is_dc = (i == d->bus_width + 1);
        const char *label = is_wr ? "i80_wr" : (is_dc ? "i80_dc" : "i80_d");
        if (nc_hw_reserved(cfg->pins[i])) {
            continue;               // 上面的例外（GPIO3）：nc_hw 一定會拒絕，唔 claim
        }
        // dummy 腳被其他 owner 佔用只是少幾條沒用的資料線 → 警告，不擋整條 lane。
        if (nc_hw_claim(cfg->pins[i], "pixel", label, NC_HW_CLAIM_WRITE) != ESP_OK) {
            if (i < d->lanes || is_wr || is_dc) {
                ESP_LOGW(TAG, "GPIO%d（%s）已被其他 owner 佔用", cfg->pins[i], label);
            }
        }
    }
#if CONFIG_NETCORE_PIXEL_I80_DIRECT
    // 有登記的控制腳才 claim（冇寫 = 唔用，唔 claim）
    {
        const int pins3[3] = { cfg->wr, cfg->dc, cfg->cs };
        const char *labels[3] = { "i80_wr", "i80_dc", "i80_cs" };
        for (int k = 0; k < 3; k++) {
            if (pins3[k] < 0) {
                continue;
            }
            if (nc_hw_claim(pins3[k], "pixel", labels[k], NC_HW_CLAIM_WRITE) != ESP_OK) {
                ESP_LOGW(TAG, "GPIO%d（%s）已被其他 owner 佔用", pins3[k], labels[k]);
            }
        }
    }
#endif

    // ② 硬體交給 driver：bus／PCLK／DMA 槽／完成回呼都在那一層。
#if CONFIG_NETCORE_PIXEL_I80_DIRECT
    // 直驅：只給 lane_pins（lanes 支）；wr／dc／cs **有登記（>=0）才 route**。
    // LED lane 模式三個都係 -1（唔寫就唔用）；面板就填幾多生效幾多。
    const nc_i80_drv_cfg_t dc = {
        .pins = NULL,
        .lane_pins = cfg->pins,
        .lanes = d->lanes,
        .wr_pin = cfg->wr,
        .dc_pin = cfg->dc,
        .cs_pin = cfg->cs,
        .cs_active_high = false,
        .pclk_hz = cc.wave.clk_hz,
#else
    // esp_lcd 版：pins[] 已經係 data＋WR＋DC（API 要求齊）；cfg->wr／dc 由 pins 帶入
    const nc_i80_drv_cfg_t dc = {
        .pins = cfg->pins,
        .wr_pin = -1,
        .dc_pin = -1,
        .cs_pin = cfg->cs,
        .cs_active_high = false,
        .pclk_hz = cc.wave.clk_hz,
#endif
        .slot_bytes = d->units_chunk * (uint32_t)(d->bus_width / 8),
        .slots = cfg->slots,
        .bus_width = d->bus_width,
    };
    if (nc_i80_drv_install(&dc) != ESP_OK) {
        ESP_LOGE(TAG, "I80 driver 安裝失敗");
        i80_be_free(d);
        return NULL;
    }
    d->slots = (uint8_t)nc_i80_drv_slots();

    // 逐線獨立 + 最常見 WS2812 波形（bc=3、t0h=1、t1h=2）：
    // 每個 bit 的 bus word 是 [active][mask][0]；[active] 同 [0] 固定，
    // 開機把每個 DMA 槽預填一次，之後每幀只寫中間 mask（少 2/3 輸出寫入）。
    if (d->n_line > 0 && d->bus_width == 16 &&
        nc_px_codec_wave_is_3_1_2(d->codec[0])) {
        {
            const uint16_t active = (uint16_t)((1u << d->lanes) - 1u);
            for (uint8_t sl = 0; sl < d->slots; sl++) {
                uint16_t *o = (uint16_t *)nc_i80_drv_slot_buf((int)sl);
                if (o == NULL) {
                    continue;
                }
                for (uint32_t t = 0; t + 2u < d->units_chunk; t += 3u) {
                    o[t] = active;
                    o[t + 2u] = 0;
                }
            }
            d->seg_mask = true;
        }
    }

    (void)snprintf(d->be.name, sizeof(d->be.name), "i80");
    d->be.lanes = d->lanes;
    d->be.width = d->bus_width;
    d->be.chunk_n = (uint8_t)d->nchunk;
    d->be.chunk_i = 0;
    d->be.ctx = d;
    d->be.acquire = i80_acquire;
    d->be.encode = i80_encode;
    d->be.submit = i80_submit;
    d->be.reclaim = i80_reclaim;
    d->be.json = i80_json;
    ESP_LOGI(TAG, "I80 adapter 就緒：%u-bit、%u lane × %u 顆、一幀 %u B、%u 槽"
                  "（一幀 %u 塊 × %u px，每塊 %u B）",
             (unsigned)d->bus_width, (unsigned)d->lanes, (unsigned)d->px,
             (unsigned)(d->units * (d->bus_width / 8)), (unsigned)d->slots,
             (unsigned)d->nchunk, (unsigned)d->chunk_px,
             (unsigned)(d->units_chunk * (d->bus_width / 8)));
    return &d->be;
}

#else   // !CONFIG_NETCORE_PIXEL_I80

#include "nc_render.h"

// 這塊板沒開 I80：回 NULL，渲染器會退到下一個後端。
nc_pixel_backend_t *nc_px_backend_i80(const nc_px_i80_cfg_t *cfg)
{
    (void)cfg;
    return NULL;
}

#endif  // CONFIG_NETCORE_PIXEL_I80
