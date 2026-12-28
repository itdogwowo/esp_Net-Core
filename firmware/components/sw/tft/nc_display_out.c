// nc_display_out.c — display page ring（TFT 層）：
//   slot／queue／stats／hist／external frame／pause／page_take/page_done。
//
// 2026-12-28 分拆：以前成個 ring state 住 lvgl_task，令 TFT-only／player-without-LVGL
// 唔可能。而家 ring 由 tft 擁有，render backend boot 時 init；lvgl_task 只做 producer
// （open／claim／prepare／submit），player 亦經 external API 用同一個 ring。
// 本檔唔碰 LVGL；stage chain 用 tft 唯一嗰份 nc_disp_stage_chain。
#include "nc_display_out.h"

#include <stdio.h>
#include <string.h>

#include "sdkconfig.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nc_disp_stage.h"
#include "nc_disp_stage_chain.h"
#include "nc_tft.h"

static const char *TAG = "display";

#define DISP_PAGE_TIMEOUT_MS 200u   // 等 render 回執／等空 slot 的 deadline（ms）

// ── ring 狀態（single source of truth；多 producer 由各自上層協調，例如 lvgl paused）──
static uint8_t      *s_slot_buf[NC_DISP_PAGE_SLOTS];
static nc_disp_job_t s_job[NC_DISP_PAGE_SLOTS];
static volatile bool s_slot_busy[NC_DISP_PAGE_SLOTS];
static volatile uint32_t s_in_flight;
static QueueHandle_t      s_job_q;         // 傳 nc_disp_job_t*（slot descriptor）
static SemaphoreHandle_t  s_job_done;      // 完成通知（drain／FULL 等格／backpressure）
static nc_disp_job_t s_job_last;           // 最近一次完成（status 用）
static uint32_t      s_job_seq;
static volatile uint32_t s_prestaged;      // 經 producer stage 嘅頁數
static volatile uint32_t s_page_puts;      // 交頁次數（生產者）
static volatile uint32_t s_page_cons;      // 實際送出頁數（render 回報）
static volatile uint32_t s_page_drops;     // 冇空 slot／queue 滿／producer stage 失敗
static volatile uint32_t s_page_stage_us;
static volatile uint32_t s_page_out_us;
static volatile uint64_t s_stage_us_sum;
static volatile uint64_t s_out_us_sum;
static volatile uint64_t s_bytes_sum;
static volatile uint32_t s_pages_done;
static volatile uint32_t s_flush_fail;
static volatile uint32_t s_tick_gap_n;
static volatile uint32_t s_tick_gap_max_us;
static volatile uint64_t s_tick_gap_sum_us;
static uint32_t      s_out_frames;    // 這一秒輸出頁數（計 fps）
static uint32_t      s_fps_mark_ms;
static uint32_t      s_fps;
static char          s_stage_desc[96];
static volatile bool s_ring_ready;    // slots／queue 已配置
static volatile bool s_ring_open;     // producer 可交頁（TFT-only init 後即 true）
static volatile bool s_display_paused; // player session：lvgl display_loop 休息

// 頁大小直方圖（cumulative；status pages 回報；host 取兩次差額）。
// bucket：0 <1 KB、1 <4 KB、2 <16 KB、3 <48 KB、4 <96 KB、5 96–128 KB、6 >=128 KB。
#define NC_DISP_HIST_BUCKETS 7
static uint32_t s_hist_n[NC_DISP_HIST_BUCKETS];
static uint64_t s_hist_bytes[NC_DISP_HIST_BUCKETS];
static uint64_t s_hist_stage_us[NC_DISP_HIST_BUCKETS];
static uint64_t s_hist_out_us[NC_DISP_HIST_BUCKETS];
static portMUX_TYPE s_hist_mux = portMUX_INITIALIZER_UNLOCKED;

static uint32_t tick_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static int hist_bucket(uint32_t bytes)
{
    if (bytes < 1024u) return 0;
    if (bytes < 4096u) return 1;
    if (bytes < 16384u) return 2;
    if (bytes < 49152u) return 3;
    if (bytes < 98304u) return 4;
    if (bytes < 131072u) return 5;
    return 6;
}

static void ring_release_slot_internal(int slot)
{
    if (slot < 0 || slot >= (int)NC_DISP_PAGE_SLOTS) {
        return;
    }
    s_slot_busy[slot] = false;
    if (s_in_flight > 0) {
        s_in_flight--;
    }
}

static void ring_reset_counters(void)
{
    for (int i = 0; i < (int)NC_DISP_PAGE_SLOTS; i++) {
        s_slot_busy[i] = false;
        memset(&s_job[i], 0, sizeof(s_job[i]));
    }
    s_in_flight = 0;
    memset(&s_job_last, 0, sizeof(s_job_last));
    s_page_puts = s_page_cons = s_page_drops = 0;
    s_prestaged = 0;
    s_page_stage_us = s_page_out_us = 0;
    s_stage_us_sum = s_out_us_sum = s_bytes_sum = 0;
    s_pages_done = 0;
    portENTER_CRITICAL(&s_hist_mux);
    memset(s_hist_n, 0, sizeof(s_hist_n));
    memset(s_hist_bytes, 0, sizeof(s_hist_bytes));
    memset(s_hist_stage_us, 0, sizeof(s_hist_stage_us));
    memset(s_hist_out_us, 0, sizeof(s_hist_out_us));
    portEXIT_CRITICAL(&s_hist_mux);
    s_out_frames = 0;
    s_fps = 0;
    s_fps_mark_ms = tick_ms();
}

// ── ring 生命週期 ─────────────────────────────────────────────────────────
bool nc_display_ring_init(void)
{
    if (s_ring_ready) {
        return true;
    }
    if (s_job_q == NULL) {
        s_job_q = xQueueCreate(NC_DISP_PAGE_SLOTS, sizeof(nc_disp_job_t *));
    }
    if (s_job_done == NULL) {
        s_job_done = xSemaphoreCreateBinary();
    }
    if (s_job_q == NULL || s_job_done == NULL) {
        ESP_LOGE(TAG, "頁 queue／回執 semaphore 建立失敗");
        return false;
    }
    const uint16_t w = nc_tft_view_width();
    const uint16_t h = nc_tft_view_height();
    if (w == 0 || h == 0) {
        ESP_LOGE(TAG, "頁 ring init 時 panel view 0×0（tft 未 install／init？）");
        return false;
    }
    const size_t page_bytes = (size_t)w * (size_t)h * 2u;
    for (int i = 0; i < (int)NC_DISP_PAGE_SLOTS; i++) {
        if (s_slot_buf[i] == NULL) {
            s_slot_buf[i] = heap_caps_malloc(page_bytes,
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        }
        if (s_slot_buf[i] == NULL) {
            ESP_LOGE(TAG, "頁 slot %d 配置失敗（%u B，PSRAM）", i,
                     (unsigned)page_bytes);
            for (int k = 0; k < (int)NC_DISP_PAGE_SLOTS; k++) {
                if (s_slot_buf[k] != NULL) {
                    heap_caps_free(s_slot_buf[k]);
                    s_slot_buf[k] = NULL;
                }
            }
            return false;
        }
    }
    for (int i = 0; i < (int)NC_DISP_PAGE_SLOTS; i++) {
        memset(s_slot_buf[i], 0, page_bytes);
    }
    ring_reset_counters();
    s_ring_ready = true;
    s_ring_open = true;
    return true;
}

bool nc_display_ring_open(void)
{
    if (!nc_display_ring_init()) {
        return false;
    }
    // 舊 display_start 行為：等 in-flight 完成、清 queue、重設統計；
    // 唔 free slot buffer（buffer 屬 tft／render，跨 lvgl_task 重啟重用）。
    (void)nc_display_ring_drain(DISP_PAGE_TIMEOUT_MS);
    xQueueReset(s_job_q);
    ring_reset_counters();
    s_ring_open = true;
    return true;
}

void nc_display_ring_close(void)
{
    s_ring_open = false;
}

bool nc_display_ring_started(void)
{
    return s_ring_ready && s_ring_open;
}

// ── producer API ──────────────────────────────────────────────────────────
int nc_display_ring_claim_slot(void)
{
    for (int i = 0; i < (int)NC_DISP_PAGE_SLOTS; i++) {
        if (!s_slot_busy[i]) {
            s_slot_busy[i] = true;
            s_in_flight++;
            return i;
        }
    }
    return -1;
}

int nc_display_ring_claim_slot_wait(uint32_t timeout_ms)
{
    const uint32_t t0 = tick_ms();
    for (;;) {
        const int si = nc_display_ring_claim_slot();
        if (si >= 0) {
            return si;
        }
        const uint32_t el = tick_ms() - t0;
        if (el >= timeout_ms || s_job_done == NULL) {
            return -1;
        }
        (void)xSemaphoreTake(s_job_done, pdMS_TO_TICKS(timeout_ms - el));
    }
}

uint8_t *nc_display_ring_slot_buf(int slot)
{
    if (slot < 0 || slot >= (int)NC_DISP_PAGE_SLOTS) {
        return NULL;
    }
    return s_slot_buf[slot];
}

bool nc_display_ring_prepare_job(nc_disp_job_t *job, int slot,
                                 uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
    if (job == NULL || slot < 0 || slot >= (int)NC_DISP_PAGE_SLOTS ||
        s_slot_buf[slot] == NULL) {
        return false;
    }
    memset(job, 0, sizeof(*job));
    job->slot = (uint8_t)slot;
    job->px = s_slot_buf[slot];
    job->x = x;
    job->y = y;
    job->w = w;
    job->h = h;
    job->bytes = (uint32_t)w * (uint32_t)h * 2u;
    job->fmt = NC_DISP_FMT_RGB565_LE;
    return true;
}

bool nc_display_ring_submit_slot(nc_disp_job_t *job)
{
    if (job == NULL || job->slot >= NC_DISP_PAGE_SLOTS) {
        return false;
    }
    const int slot = (int)job->slot;
    if (!s_ring_ready || !s_ring_open || s_job_q == NULL) {
        ring_release_slot_internal(slot);
        return false;
    }
    nc_disp_job_t *j = &s_job[slot];
    if (job->seq == 0) {
        job->seq = ++s_job_seq;
    }
    *j = *job;
#if !CONFIG_NETCORE_PIXEL
    // 2026-12-27：唯一 stage engine 喺 tft/nc_disp_stage_chain（pixel lcd_encode 共用）。
    // Display-only 嘅頁喺 producer 做 stage；render 只 validate＋push。
    if (!nc_disp_stage_chain_ready()) {
        ESP_LOGE(TAG, "stage chain 未 ready（seq=%u）", (unsigned)j->seq);
        ring_release_slot_internal(slot);
        s_page_drops++;
        return false;
    }
    {
        const int64_t st0 = esp_timer_get_time();
        nc_disp_frame_t bf = {
            .x = j->x, .y = j->y, .w = j->w, .h = j->h,
            .stride = (uint16_t)(j->w * 2u),
            .fmt = j->fmt, .bytes = j->bytes, .seq = j->seq,
        };
        const bool sok = nc_disp_stage_chain_apply(&bf, j->px,
                                                    j->ov_src, j->ov_w, j->ov_h,
                                                    j->ov_x, j->ov_y,
                                                    j->ov_fmt, j->ov_alpha);
        j->prep_us += (uint32_t)(esp_timer_get_time() - st0);
        if (sok) {
            j->fmt = bf.fmt;
            s_prestaged++;
        } else {
            ESP_LOGE(TAG, "producer stage 失敗（seq=%u %ux%u fmt=%u）",
                     (unsigned)j->seq, (unsigned)j->w, (unsigned)j->h,
                     (unsigned)j->fmt);
            ring_release_slot_internal(slot);
            s_page_drops++;
            return false;
        }
    }
#endif
    if (xQueueSend(s_job_q, &j, 0) != pdTRUE) {
        // queue 深度 = slot 數，正常唔會滿；滿 = 生產者／render 同步出錯，明示。
        ESP_LOGE(TAG, "頁 queue 滿（seq=%u）→ drop", (unsigned)j->seq);
        ring_release_slot_internal(slot);
        s_page_drops++;
        return false;
    }
    s_page_puts++;
    return true;
}

void nc_display_ring_release_slot(int slot)
{
    ring_release_slot_internal(slot);
}

void nc_display_ring_note_drop(void)
{
    s_page_drops++;
}

bool nc_display_ring_drain(uint32_t timeout_ms)
{
    const uint32_t t0 = tick_ms();
    while (s_in_flight > 0) {
        const uint32_t el = tick_ms() - t0;
        if (el >= timeout_ms || s_job_done == NULL) {
            return false;
        }
        (void)xSemaphoreTake(s_job_done, pdMS_TO_TICKS(timeout_ms - el));
    }
    return true;
}

void nc_display_ring_stats(nc_display_ring_stats_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->puts = s_page_puts;
    out->cons = s_page_cons;
    out->pages_done = s_pages_done;
    out->drops = s_page_drops;
    out->in_flight = s_in_flight;
    out->stage_us = s_page_stage_us;
    out->out_us = s_page_out_us;
    out->stage_us_sum = s_stage_us_sum;
    out->out_us_sum = s_out_us_sum;
    out->bytes_sum = s_bytes_sum;
    out->flush_fail = s_flush_fail;
    out->prestaged = s_prestaged;
    out->tick_gap_n = s_tick_gap_n;
    out->tick_gap_max_us = s_tick_gap_max_us;
    out->tick_gap_sum_us = s_tick_gap_sum_us;
    out->fps = s_fps;
    out->last_job = s_job_last;
    snprintf(out->stage_desc, sizeof(out->stage_desc), "%s", s_stage_desc);
}

// ── render（display backend）呼叫 ─────────────────────────────────────────
bool nc_display_page_take(nc_disp_job_t *out, uint32_t wait_ms)
{
    if (out == NULL || !s_ring_ready || !s_ring_open || s_job_q == NULL) {
        // 未開／已停：唔好令 render 的 lcd_out loop 空轉（佢每圈就叫一次）。
        vTaskDelay(pdMS_TO_TICKS(wait_ms > 0 ? wait_ms : 1));
        return false;
    }
    nc_disp_job_t *p = NULL;
    if (xQueueReceive(s_job_q, &p, pdMS_TO_TICKS(wait_ms)) != pdTRUE || p == NULL) {
        return false;
    }
    *out = *p;
    return true;
}

void nc_display_page_done(const nc_disp_job_t *job, bool ok,
                          uint32_t stage_us, uint32_t out_us)
{
    if (job == NULL || job->slot >= NC_DISP_PAGE_SLOTS) {
        return;
    }
    s_page_stage_us = stage_us;
    s_page_out_us = out_us;
    s_stage_us_sum += stage_us;
    s_out_us_sum += out_us;
    s_bytes_sum += job->bytes;
    s_pages_done++;
    {
        const int b = hist_bucket(job->bytes);
        portENTER_CRITICAL(&s_hist_mux);
        s_hist_n[b]++;
        s_hist_bytes[b] += job->bytes;
        s_hist_stage_us[b] += stage_us;
        s_hist_out_us[b] += out_us;
        portEXIT_CRITICAL(&s_hist_mux);
    }
    s_job_last = *job;
    if (ok) {
        s_page_cons++;
        s_out_frames++;
    } else {
        s_flush_fail++;
        if (s_flush_fail == 1u || (s_flush_fail % 100u) == 0u) {
            ESP_LOGE(TAG, "頁輸出失敗（fail=%u、seq=%u）", (unsigned)s_flush_fail,
                     (unsigned)job->seq);
        }
    }
    s_slot_busy[job->slot] = false;
    if (s_in_flight > 0) {
        s_in_flight--;
    }
    const uint32_t now = tick_ms();
    if ((now - s_fps_mark_ms) >= 1000u) {
        s_fps = (s_out_frames * 1000u) / (now - s_fps_mark_ms);
        s_out_frames = 0;
        s_fps_mark_ms = now;
    }
    if (s_job_done != NULL) {
        xSemaphoreGive(s_job_done);
    }
}

void nc_display_note_tick_gap(uint32_t gap_us)
{
    s_tick_gap_n++;
    s_tick_gap_sum_us += gap_us;
    if (gap_us > s_tick_gap_max_us) {
        s_tick_gap_max_us = gap_us;
    }
}

void nc_display_note_stages(const char *desc)
{
    if (desc == NULL) {
        desc = "";
    }
    snprintf(s_stage_desc, sizeof(s_stage_desc), "%s", desc);
}

// ── 外部（player）frame：共用 page ring／queue，但 px 由 caller 持有（no copy）──
bool nc_display_external_submit(const uint8_t *px, uint16_t x, uint16_t y,
                                uint16_t w, uint16_t h, uint8_t fmt,
                                uint32_t timeout_ms)
{
    if (!s_ring_ready && !nc_display_ring_init()) {
        return false;
    }
    if (!s_ring_open || s_job_q == NULL || px == NULL || w == 0 || h == 0) {
        return false;
    }
    if ((uint32_t)x + w > nc_tft_view_width() || (uint32_t)y + h > nc_tft_view_height()) {
        return false;
    }
    const uint32_t t0 = tick_ms();
    int si = -1;
    for (;;) {
        si = nc_display_ring_claim_slot();
        if (si >= 0) break;
        const uint32_t el = tick_ms() - t0;
        if (el >= timeout_ms || s_job_done == NULL) {
            return false;
        }
        (void)xSemaphoreTake(s_job_done, pdMS_TO_TICKS(timeout_ms - el));
    }
    nc_disp_job_t job;
    memset(&job, 0, sizeof(job));
    job.slot = (uint8_t)si;
    job.px = (uint8_t *)px;
    job.x = x;
    job.y = y;
    job.w = w;
    job.h = h;
    job.bytes = (uint32_t)w * (uint32_t)h * 2u;
    job.fmt = fmt;
    if (!nc_display_ring_submit_slot(&job)) {
        return false;
    }
    return true;
}

bool nc_display_external_drain(uint32_t timeout_ms)
{
    return nc_display_ring_drain(timeout_ms);
}

void nc_display_pause(bool on)
{
    s_display_paused = on;
}

bool nc_display_paused(void)
{
    return s_display_paused;
}

// ── status：頁大小直方圖（cumulative）──────────────────────────────────────
// `status pages`：host 取兩次差額＝該窗口的每種大小的頁數／bytes／stage／out 平均值。
size_t nc_display_pages_json(char *buf, size_t cap)
{
    if (buf == NULL || cap == 0) {
        return 0;
    }
    static const char *const names[NC_DISP_HIST_BUCKETS] = {
        "lt1k", "lt4k", "lt16k", "lt48k", "lt96k", "lt128k", "ge128k",
    };
    uint32_t n[NC_DISP_HIST_BUCKETS];
    uint64_t bytes[NC_DISP_HIST_BUCKETS];
    uint64_t stage[NC_DISP_HIST_BUCKETS];
    uint64_t out[NC_DISP_HIST_BUCKETS];
    portENTER_CRITICAL(&s_hist_mux);
    memcpy(n, s_hist_n, sizeof(n));
    memcpy(bytes, s_hist_bytes, sizeof(bytes));
    memcpy(stage, s_hist_stage_us, sizeof(stage));
    memcpy(out, s_hist_out_us, sizeof(out));
    portEXIT_CRITICAL(&s_hist_mux);
    int w = snprintf(buf, cap, "\"pages\":{");
    for (int i = 0; i < NC_DISP_HIST_BUCKETS; i++) {
        if (w < 0 || (size_t)w >= cap) {
            return 0;
        }
        const int k = snprintf(buf + w, cap - (size_t)w,
                               "%s\"%s\":[%lu,%llu,%llu,%llu]",
                               (i > 0) ? "," : "", names[i],
                               (unsigned long)n[i],
                               (unsigned long long)bytes[i],
                               (unsigned long long)stage[i],
                               (unsigned long long)out[i]);
        if (k < 0 || (size_t)k >= cap - (size_t)w) {
            return 0;
        }
        w += k;
    }
    if (w < 0 || (size_t)w >= cap) {
        return 0;
    }
    const int k = snprintf(buf + w, cap - (size_t)w, "}");
    return (k > 0 && (size_t)k < cap - (size_t)w) ? (size_t)(w + k) : 0;
}
