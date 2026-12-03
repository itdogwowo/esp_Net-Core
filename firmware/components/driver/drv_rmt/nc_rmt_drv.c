// nc_rmt_drv.c — RMT TX 驅動實作（IDF v6.x 的 channel + encoder API）。
//
// 只管硬體：channel、tick、記憶體、兩個 encoder（bytes／copy）、完成回呼。
// IDF v6.1.1 同舊版最大的分別：冇 `rmt_config_t`／`rmt_item32_t` 那套；
// 改成 `rmt_new_tx_channel()` ＋ `rmt_new_bytes_encoder()`／`rmt_new_copy_encoder()`
// ＋ `rmt_transmit()`，完成由 `on_trans_done` 回呼通知。
//
// 2026-12-03：同 drv_i80 一樣的分層 —— driver 通用，波形／像素／格式全在上層。
#include "nc_rmt_drv.h"

#include <string.h>

#include "driver/rmt_tx.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"

static const char *TAG = "drv_rmt";

#define RMT_DEFAULT_RESOLUTION_HZ 40000000u   // 25 ns／tick：WS2812 的 0.4／0.8 µs 剛好整除
#define RMT_DEFAULT_MEM_SYMBOLS   1024u
#define RMT_MIN_MEM_SYMBOLS       48u         // SOC_RMT_MEM_WORDS_PER_CHANNEL

typedef struct {
    bool                  ready;
    rmt_channel_handle_t  chan;
    rmt_encoder_handle_t  enc_bytes;
    rmt_encoder_handle_t  enc_copy;
    uint32_t              resolution_hz;
    uint32_t              slot_bytes;
    uint8_t               slots;
    bool                  with_dma;
    uint8_t              *buf[NC_RMT_DRV_SLOTS_MAX];
    // 完成回呼只講「有一筆完成了」，唔會講係邊個槽；RMT 按提交次序完成，
    // 所以用一個細 FIFO 對應。ISR 同 submit 兩邊都要保護。
    portMUX_TYPE          mux;
    uint8_t               fifo[NC_RMT_DRV_SLOTS_MAX];
    uint8_t               fifo_head;
    uint8_t               fifo_n;
    volatile uint8_t      busy[NC_RMT_DRV_SLOTS_MAX];
    volatile uint8_t      done[NC_RMT_DRV_SLOTS_MAX];
    volatile uint32_t     submitted;
    volatile uint32_t     done_count;
    volatile uint32_t     fail;
    volatile uint32_t     inflight;
    volatile uint32_t     lost;         // 完成回呼但 FIFO 空（不應該發生）
} rmt_drv_t;

static rmt_drv_t s_rmt;

static void rmt_free(rmt_drv_t *d)
{
    if (d->chan != NULL) {
        (void)rmt_disable(d->chan);
        // 等最後一筆送完才拆：channel 拆掉之後 encoder 唔可以再讀 payload。
        (void)rmt_tx_wait_all_done(d->chan, 100);
    }
    if (d->enc_bytes != NULL) {
        (void)rmt_del_encoder(d->enc_bytes);
        d->enc_bytes = NULL;
    }
    if (d->enc_copy != NULL) {
        (void)rmt_del_encoder(d->enc_copy);
        d->enc_copy = NULL;
    }
    if (d->chan != NULL) {
        (void)rmt_del_channel(d->chan);
        d->chan = NULL;
    }
    for (uint32_t i = 0; i < NC_RMT_DRV_SLOTS_MAX; i++) {
        if (d->buf[i] != NULL) {
            heap_caps_free(d->buf[i]);
            d->buf[i] = NULL;
        }
    }
    d->ready = false;
}

// 傳輸完成（ISR）：把最舊的一筆標成 done。
static bool IRAM_ATTR rmt_done_cb(rmt_channel_handle_t chan,
                                  const rmt_tx_done_event_data_t *edata, void *user_ctx)
{
    (void)chan;
    (void)edata;
    rmt_drv_t *d = (rmt_drv_t *)user_ctx;
    portENTER_CRITICAL_ISR(&d->mux);
    if (d->fifo_n > 0) {
        const uint8_t slot = d->fifo[d->fifo_head];
        d->fifo_head = (uint8_t)((d->fifo_head + 1u) % d->slots);
        d->fifo_n--;
        d->busy[slot] = 0;
        d->done[slot] = 1;
        if (d->inflight > 0) {
            d->inflight--;
        }
        d->done_count++;
    } else {
        d->lost++;                  // 唔應該發生：有完成就一定有提交紀錄
    }
    portEXIT_CRITICAL_ISR(&d->mux);
    return false;                   // 冇喚醒高優先任務
}

esp_err_t nc_rmt_drv_install(const nc_rmt_drv_cfg_t *cfg)
{
    if (cfg == NULL || cfg->slot_bytes == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_rmt.ready) {
        return ESP_ERR_INVALID_STATE;
    }
    memset(&s_rmt, 0, sizeof(s_rmt));
    rmt_drv_t *d = &s_rmt;
    // memset 之後 owner = 0，但 spinlock 的「未上鎖」值是 0xB33FFFFF，唔係 0。
    portMUX_INITIALIZE(&d->mux);
    d->slots = (uint8_t)((cfg->slots < 2) ? 2u : cfg->slots);
    if (d->slots > NC_RMT_DRV_SLOTS_MAX) {
        d->slots = NC_RMT_DRV_SLOTS_MAX;
    }
    d->slot_bytes = cfg->slot_bytes;
    d->resolution_hz = (cfg->resolution_hz == 0) ? RMT_DEFAULT_RESOLUTION_HZ
                                                 : cfg->resolution_hz;

    // DMA 由**應用**決定（2026-12-03）：frame symbols = slot_bytes × 8（bytes encoder
    // 每個 byte 最多 8 個 symbol）。放得落 RMT 自己的 48-word RAM 就用 no-DMA
    // ——唔佔 GDMA、留返條池俾 i80／SPI；更大先至值得向 GDMA 攞。
    // cfg->dma：-1 = 自動（預設）；0／1 = 強制（escape hatch）。
    const uint32_t frame_sym = (uint32_t)cfg->slot_bytes * 8u;
    bool want_dma;
    if (cfg->dma < 0) {
        want_dma = (frame_sym > RMT_MIN_MEM_SYMBOLS);
    } else {
        want_dma = (cfg->dma != 0);
    }
#if !SOC_RMT_SUPPORT_DMA
    want_dma = false;
#endif

    // 非 DMA 模式只用通道的一個 48-word block（ping-pong refill 已經夠；
    // 用多個 block 會令 mem_block_num 超出硬件供應，IDF 直接回 NOT_FOUND）。
    uint32_t mem_sym = cfg->mem_block_symbols;
    if (!want_dma) {
        mem_sym = RMT_MIN_MEM_SYMBOLS;
    } else if (mem_sym == 0) {
        mem_sym = RMT_DEFAULT_MEM_SYMBOLS;
    }
    if (mem_sym < RMT_MIN_MEM_SYMBOLS) {
        mem_sym = RMT_MIN_MEM_SYMBOLS;
    }
    mem_sym &= ~1u;                 // IDF 要求偶數

    rmt_tx_channel_config_t cc = {
        .gpio_num = cfg->pin,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = d->resolution_hz,
        .mem_block_symbols = mem_sym,
        .trans_queue_depth = d->slots,
        .intr_priority = 0,
        .flags = {
            .invert_out = cfg->invert_out,
            .with_dma = want_dma,
            .allow_pd = false,
            .init_level = false,    // idle 拉低：WS2812 reset／匯流排空閒都在低電平
        },
    };
    esp_err_t err = rmt_new_tx_channel(&cc, &d->chan);
    if (err != ESP_OK && want_dma && cfg->dma < 0) {
        // 自動模式拿唔到 GDMA（池用爆／晶片唔支援）→ 明示降級，唔靜默失敗。
        ESP_LOGW(TAG, "RMT DMA 拿唔到（%s）→ 改 no-DMA（ISR 多啲，波形一樣）",
                 esp_err_to_name(err));
        want_dma = false;
        cc.flags.with_dma = false;
        cc.mem_block_symbols = RMT_MIN_MEM_SYMBOLS;
        mem_sym = RMT_MIN_MEM_SYMBOLS;
        err = rmt_new_tx_channel(&cc, &d->chan);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "rmt_new_tx_channel 失敗（pin=%d res=%u dma=%d）：%s",
                 cfg->pin, (unsigned)d->resolution_hz, want_dma ? 1 : 0,
                 esp_err_to_name(err));
        return err;
    }
    d->with_dma = want_dma;
    const rmt_tx_event_callbacks_t cbs = { .on_trans_done = rmt_done_cb };
    err = rmt_tx_register_event_callbacks(d->chan, &cbs, d);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "rmt_tx_register_event_callbacks 失敗：%s", esp_err_to_name(err));
        rmt_free(d);
        return err;
    }
    rmt_copy_encoder_config_t cec = {};
    err = rmt_new_copy_encoder(&cec, &d->enc_copy);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "rmt_new_copy_encoder 失敗：%s", esp_err_to_name(err));
        rmt_free(d);
        return err;
    }
    for (uint32_t i = 0; i < d->slots; i++) {
        // payload 一定要 internal：rmt_transmit 明文拒絕 PSRAM（cache disabled 時
        // encoder 讀唔到），所以唔可以靜靜放 PSRAM。
        d->buf[i] = heap_caps_calloc(1, d->slot_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
        if (d->buf[i] == NULL) {
            ESP_LOGE(TAG, "RMT 槽 %u（%u B）配置失敗", (unsigned)i, (unsigned)d->slot_bytes);
            rmt_free(d);
            return ESP_ERR_NO_MEM;
        }
    }
    err = rmt_enable(d->chan);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "rmt_enable 失敗：%s", esp_err_to_name(err));
        rmt_free(d);
        return err;
    }
    d->ready = true;
    ESP_LOGI(TAG, "RMT 就緒：pin %d、res %u Hz、%s、mem %u symbols、一槽 %u B、%u 槽",
             cfg->pin, (unsigned)d->resolution_hz, d->with_dma ? "DMA" : "no-DMA",
             (unsigned)mem_sym, (unsigned)d->slot_bytes, (unsigned)d->slots);
    return ESP_OK;
}

void nc_rmt_drv_uninstall(void)
{
    rmt_free(&s_rmt);
}

bool nc_rmt_drv_ready(void)
{
    return s_rmt.ready;
}

int nc_rmt_drv_slots(void)
{
    return s_rmt.ready ? (int)s_rmt.slots : 0;
}

uint32_t nc_rmt_drv_slot_bytes(void)
{
    return s_rmt.slot_bytes;
}

uint8_t *nc_rmt_drv_slot_buf(int slot)
{
    if (!s_rmt.ready || slot < 0 || slot >= (int)s_rmt.slots) {
        return NULL;
    }
    return s_rmt.buf[slot];
}

uint32_t nc_rmt_drv_resolution(void)
{
    return s_rmt.resolution_hz;
}

bool nc_rmt_drv_dma(void)
{
    return s_rmt.with_dma;
}

static bool symbol_ok(const rmt_symbol_word_t *s)
{
    // duration 0 會被 RMT 當成「傳輸結束」，唔係「0 秒」——所以兩個都一定要 > 0。
    return s != NULL && s->duration0 > 0 && s->duration1 > 0;
}

esp_err_t nc_rmt_drv_set_bits(const rmt_symbol_word_t *bit0,
                              const rmt_symbol_word_t *bit1, bool msb_first)
{
    if (!s_rmt.ready || s_rmt.chan == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!symbol_ok(bit0) || !symbol_ok(bit1)) {
        return ESP_ERR_INVALID_ARG;
    }
    const rmt_bytes_encoder_config_t bc = {
        .bit0 = *bit0,
        .bit1 = *bit1,
        .flags = { .msb_first = msb_first },
    };
    if (s_rmt.enc_bytes == NULL) {
        return rmt_new_bytes_encoder(&bc, &s_rmt.enc_bytes);
    }
    // 換波形（例如 runtime 改 timing）唔使拆 channel。
    return rmt_bytes_encoder_update_config(s_rmt.enc_bytes, &bc);
}

static bool rmt_submit(int slot, const void *payload, size_t bytes, rmt_encoder_handle_t enc)
{
    rmt_drv_t *d = &s_rmt;
    if (!d->ready || !d->chan || enc == NULL || payload == NULL || bytes == 0 ||
        bytes > d->slot_bytes || slot < 0 || slot >= (int)d->slots) {
        return false;
    }
    if (d->busy[slot]) {
        return false;
    }
    // 先記帳再 transmit：完成回呼可能好快就到，唔可以等到 transmit 之後才記。
    // 只有 render 的 push 段會 submit（單一提交者），所以 tail 遞增冇競爭。
    portENTER_CRITICAL(&d->mux);
    if (d->fifo_n >= d->slots) {
        portEXIT_CRITICAL(&d->mux);
        d->fail++;
        return false;
    }
    const uint8_t tail = (uint8_t)((d->fifo_head + d->fifo_n) % d->slots);
    d->fifo[tail] = (uint8_t)slot;
    d->fifo_n++;
    d->busy[slot] = 1;
    d->done[slot] = 0;
    d->inflight++;
    portEXIT_CRITICAL(&d->mux);

    const rmt_transmit_config_t tc = {
        .loop_count = 0,
        .flags = {
            .eot_level = false,       // 送完拉低：WS2812 的 reset 就係 idle low
            .queue_nonblocking = true,
        },
    };
    const esp_err_t err = rmt_transmit(d->chan, enc, payload, bytes, &tc);
    if (err != ESP_OK) {
        // 回滾剛才那一筆（prev 的完成回呼只會彈 head，唔會彈到我們）
        portENTER_CRITICAL(&d->mux);
        d->fifo_n--;
        d->busy[slot] = 0;
        d->inflight--;
        portEXIT_CRITICAL(&d->mux);
        d->fail++;
        ESP_LOGW(TAG, "rmt_transmit 失敗（slot %d、%u B）：%s",
                 slot, (unsigned)bytes, esp_err_to_name(err));
        return false;
    }
    d->submitted++;
    return true;
}

bool nc_rmt_drv_submit_bytes(int slot, uint32_t nbytes)
{
    if (s_rmt.enc_bytes == NULL) {
        return false;               // 未 set_bits：明示失敗，唔好靜靜送錯波形
    }
    return rmt_submit(slot, s_rmt.buf[slot], nbytes, s_rmt.enc_bytes);
}

bool nc_rmt_drv_submit_symbols(int slot, uint32_t nsym)
{
    const size_t bytes = (size_t)nsym * sizeof(rmt_symbol_word_t);
    return rmt_submit(slot, s_rmt.buf[slot], bytes, s_rmt.enc_copy);
}

bool nc_rmt_drv_slot_done(int slot)
{
    if (!s_rmt.ready || slot < 0 || slot >= (int)s_rmt.slots) {
        return false;
    }
    if (!s_rmt.done[slot]) {
        return false;
    }
    s_rmt.done[slot] = 0;
    return true;
}

uint32_t nc_rmt_drv_submitted(void)  { return s_rmt.submitted; }
uint32_t nc_rmt_drv_done_count(void) { return s_rmt.done_count; }
uint32_t nc_rmt_drv_fail(void)       { return s_rmt.fail; }
uint32_t nc_rmt_drv_inflight(void)   { return s_rmt.inflight; }
