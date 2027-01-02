// nc_player_mix_task.c — player_mix_task：player display session ＋ 最終合成器
// （player compositor）。
//
// 分層（2027-01-02 用家定案）：
//   · LVGL 同 player 分開：LVGL 有自己合成器，合成好的 UI 頁先交呢個合成器；
//   · player video 由 player 自己交入呢個合成器；pixel 系列只管理 state／告知
//     player 要執行乜播放任務（係 player 用家），唔直接交 compositor resource；
//   · 所有最終合成（clip／z-order／alpha blend／direct push 決定）由本 task 的
//     nc_player_comp 做；render_task 仍然係最後 push 落面板的 owner。
//   · 資源以「輸入通道（channel）」為單位：client 要先申請 channel，再 set layer。
//     冇申請 UI channel ＝ 合成器見唔到 UI resource；例如 fullscreen video 時 LVGL
//     冇交 UI layer，合成器只有 VIDEO 一個 resource → DIRECT（直接推送 caller
//     buffer，零 copy／零 blend）。
//
// 舊 fullscreen flow（保持相容）：
//   - display／fullscreen 模式通常冇 LVGL；有 LVGL 就用通用 suspend hook 停用
//     （唔再固定等 200 ms；冇 LVGL／UI 未起就跳過）。
//   - player_task decode 出 RGB565_BE frame → VIDEO channel → compositor →
//     nc_display_external_* 交 tft 層 page ring → render_task 照舊 push。
//   - end：drain → 清 resources → resume UI（如有）→ nc_ui_request_reload()。
//   - 冇 LVGL 的 TFT+player build：lvgl_task 唔存在；weak stub 令 session end
//     唔會 link 失敗，亦冇 UI 要 reload。
//
// 合成器 output buffer（BLEND 用）係 PSRAM lazy alloc；DIRECT 唔會 allocate／copy。
#include "nc_player_mix.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "nc_display_out.h"
#include "nc_task.h"
#include "nc_tft.h"

static const char *TAG = "player_mix";

// lvgl_task 有 strong 定義時 override；TFT-only／player-only build 用呢個 no-op。
// （唔想 include LVGL header。）
__attribute__((weak)) void nc_ui_request_reload(void)
{
}

// display/UI 通用機制：display screen 模式通常冇 LVGL；lvgl_task 有 build 時提供
// suspend/resume（等 display_loop 真正停低，唔再固定等 200 ms）；冇 LVGL build／
// UI 未起 → weak NULL，player_mix 直接跳過，唔會白等。
__attribute__((weak)) bool nc_ui_display_suspend(uint32_t timeout_ms);
__attribute__((weak)) void nc_ui_display_resume(void);

#define MIX_REQ_BEGIN      1
#define MIX_REQ_FRAME      2
#define MIX_REQ_END        3
#define MIX_REQ_SUBMIT     4
#define MIX_REQ_WAIT       5
#define MIX_REQ_CH_REQ     6
#define MIX_REQ_CH_REL     7
#define MIX_REQ_CH_SET     8
#define MIX_REQ_CH_CLEAR   9
#define MIX_REQ_CH_COMMIT  10
#define MIX_REQ_PRESENT    11
#define MIX_REQ_STATS      12
#define MIX_REQ_INSPECT    13
#define MIX_REQ_UI_PAGE    14

#define MIX_DEF_TIMEOUT_MS 1000u
#define MIX_COMP_BG565     0x0000u   // BLEND 背景：黑（RGB565 raw）
#define MIX_QUEUE_DEPTH    4u        // 1 sync + 最多 2 個 LVGL page 喺飛
#define MIX_UI_Z           10u       // UI 疊喺 video（z=0）上面

typedef struct {
    uint8_t     cmd;
    uint8_t     kind;
    int16_t     ch;
    uint8_t     fmt;
    uint16_t    w, h;
    uint32_t    timeout_ms;
    uint32_t    req_id;
    const uint8_t *px;
    nc_comp_layer_t layer;
    nc_disp_job_t job;
    char        owner[NC_COMP_OWNER_MAX];
    TaskHandle_t waiter;
} mix_req_t;

typedef struct {
    uint32_t    id;
    bool        ok;
    int         i;                       // channel（CH_REQ）
    nc_player_mix_comp_stats_t stats;    // STATS
    nc_comp_snapshot_t snap;             // INSPECT
} mix_resp_t;

static QueueHandle_t s_q;
static SemaphoreHandle_t s_done;
static SemaphoreHandle_t s_api_mtx;
static uint32_t s_req_id;
static bool s_session;
static bool s_frame_pending;             // submit 咗、仲未 drain 完
static volatile bool s_ready;            // mix task on_start 完成（async UI 可入 queue）
static volatile bool s_begin_req;        // public begin 已送 BEGIN、等 mix task 接手
static mix_resp_t s_resp;

static nc_player_comp_t s_comp;
static int s_video_ch = -1;              // reserved VIDEO channel（external 唔可以碰）
static int s_ui_ch = -1;                 // LVGL UI channel（lazy；fullscreen begin 釋放）
static nc_comp_plan_t s_plan;            // 最近一次 plan（static，唔食 mix loop stack）
static uint8_t *s_out_buf;               // BLEND output（PSRAM；lazy alloc）
static uint32_t s_out_cap;
static nc_player_mix_comp_stats_t s_stats;
static char s_desc_buf[192];             // 最近一次 output 摘要（log／stats 用）
static char s_last_log[192];             // 上次已 log 的摘要（免每幀重覆）

static uint32_t norm_timeout(uint32_t t, uint32_t def)
{
    return (t != 0u) ? t : def;
}

static void copy_str(char *dst, size_t cap, const char *src)
{
    if (dst == NULL || cap == 0u) {
        return;
    }
    if (src == NULL) {
        src = "";
    }
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1u;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

// ── status comp JSON 的小工具（唔用大 stack buffer；直接寫 caller 的 buf）──
static size_t json_append(char *buf, size_t cap, size_t off, const char *fmt, ...)
{
    if (buf == NULL || off >= cap) {
        return cap;
    }
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf + off, cap - off, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= cap - off) {
        if (cap > 0u) {
            buf[cap - 1u] = '\0';
        }
        return cap;
    }
    return off + (size_t)n;
}

static size_t json_put_escaped(char *buf, size_t cap, size_t off, const char *s)
{
    if (buf == NULL || off >= cap) {
        return cap;
    }
    if (off + 1u >= cap) {
        return cap;
    }
    buf[off++] = '"';
    if (s == NULL) {
        s = "";
    }
    for (; *s != '\0'; s++) {
        const unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') {
            if (off + 2u >= cap) {
                return cap;
            }
            buf[off++] = '\\';
            buf[off++] = (char)c;
        } else if (c < 0x20u) {
            const int n = (off < cap)
                              ? snprintf(buf + off, cap - off, "\\u%04x", (unsigned)c)
                              : 0;
            if (n < 0 || (size_t)n >= cap - off) {
                return cap;
            }
            off += (size_t)n;
        } else {
            if (off + 1u >= cap) {
                return cap;
            }
            buf[off++] = (char)c;
        }
    }
    if (off + 1u >= cap) {
        return cap;
    }
    buf[off++] = '"';
    buf[off] = '\0';
    return off;
}

static const char *mode_name(uint8_t mode)
{
    switch (mode) {
    case NC_COMP_MODE_DIRECT:
        return "DIRECT";
    case NC_COMP_MODE_BLEND:
        return "BLEND";
    default:
        return "NONE";
    }
}

// BLEND output buffer：只喺真正要 blend 時 lazy 配置（DIRECT 零 alloc／零 copy）。
static bool out_buf_ensure(uint32_t bytes)
{
    if (bytes == 0u) {
        return false;
    }
    if (s_out_buf != NULL && s_out_cap >= bytes) {
        return true;
    }
    uint8_t *nb = (uint8_t *)heap_caps_malloc(bytes,
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (nb == NULL) {
        ESP_LOGE(TAG, "合成 output buffer 配置失敗（%u B，PSRAM）", (unsigned)bytes);
        return false;
    }
    if (s_out_buf != NULL) {
        heap_caps_free(s_out_buf);
    }
    s_out_buf = nb;
    s_out_cap = bytes;
    ESP_LOGI(TAG, "合成 output buffer：%u B（PSRAM，lazy）", (unsigned)bytes);
    return true;
}

static void video_layer_clear(void)
{
    if (s_video_ch >= 0) {
        (void)nc_player_comp_channel_clear(&s_comp, s_video_ch);
    }
}

static bool video_layer_set(const uint8_t *px, uint16_t w, uint16_t h, uint8_t fmt)
{
    nc_comp_layer_t l;
    memset(&l, 0, sizeof(l));
    l.px = px;
    l.w = w;
    l.h = h;
    l.stride = 0;          // = w*2（緊湊）
    l.x = 0;
    l.y = 0;
    l.fmt = fmt;
    l.alpha = 255;
    l.z = 0;               // 最低層；UI／pixel／extra 用 z 疊上去
    return nc_player_comp_channel_set(&s_comp, s_video_ch, &l);
}

static void comp_build_desc(const nc_comp_plan_t *p, char *buf, size_t cap)
{
    if (buf == NULL || cap == 0u) {
        return;
    }
    int n = snprintf(buf, cap,
                     "%s ch=%u res=%u vis=%u hid=%u fmt=%s out=%d,%d,%ux%u",
                     mode_name(p->mode), (unsigned)p->n_channels,
                     (unsigned)p->n_resources, (unsigned)p->n_visible,
                     (unsigned)p->n_hidden,
                     (p->out_fmt == NC_COMP_FMT_RGB565_BE) ? "BE" : "LE",
                     (int)p->out_x, (int)p->out_y, (unsigned)p->out_w,
                     (unsigned)p->out_h);
    size_t used = (n > 0 && (size_t)n < cap) ? (size_t)n : (cap - 1u);
    for (uint8_t i = 0; i < p->n_layers && used + 16u < cap; i++) {
        const nc_comp_layer_t *l = &p->layers[i];
        int m = snprintf(buf + used, cap - used,
                         "%s%s %ux%u@%d,%d a=%u z=%u",
                         (i == 0u) ? " | " : " ; ",
                         nc_player_comp_kind_name(l->kind),
                         (unsigned)l->w, (unsigned)l->h,
                         (int)l->x, (int)l->y,
                         (unsigned)l->alpha, (unsigned)l->z);
        if (m < 0) {
            break;
        }
        if ((size_t)m >= cap - used) {
            used = cap - 1u;
            break;
        }
        used += (size_t)m;
    }
    buf[cap - 1u] = '\0';
}

// 用現時所有 channel／resource 做一次 plan（s_plan）＋更新 stats／log。
// 回 false = canvas 無效／plan 失敗（已計 fails）。唔會輸出任何像素。
static bool comp_plan_current(void)
{
    const uint16_t cw = nc_tft_view_width();
    const uint16_t ch = nc_tft_view_height();

    s_stats.builds++;
    s_stats.session = s_session ? 1u : 0u;
    if (cw == 0u || ch == 0u ||
        !nc_player_comp_plan(&s_comp, cw, ch, &s_plan)) {
        s_stats.fails++;
        ESP_LOGW(TAG, "comp plan 失敗（canvas=%ux%u）", (unsigned)cw, (unsigned)ch);
        return false;
    }

    // 更新最近一次決策資訊（即使之後 submit 失敗，診斷都見到 attempt）。
    s_stats.last_mode = s_plan.mode;
    s_stats.last_channels = s_plan.n_channels;
    s_stats.last_resources = s_plan.n_resources;
    s_stats.last_visible = s_plan.n_visible;
    s_stats.last_hidden = s_plan.n_hidden;
    s_stats.last_fmt = s_plan.out_fmt;
    s_stats.last_x = (uint16_t)(s_plan.out_x < 0 ? 0 : s_plan.out_x);
    s_stats.last_y = (uint16_t)(s_plan.out_y < 0 ? 0 : s_plan.out_y);
    s_stats.last_w = s_plan.out_w;
    s_stats.last_h = s_plan.out_h;
    uint32_t max_seq = 0;
    for (uint8_t i = 0; i < s_plan.n_layers; i++) {
        if (s_plan.layers[i].seq > max_seq) {
            max_seq = s_plan.layers[i].seq;
        }
    }
    s_stats.last_seq = max_seq;
    s_stats.last_blend_us = 0;

    comp_build_desc(&s_plan, s_desc_buf, sizeof(s_desc_buf));
    copy_str(s_stats.last_desc, sizeof(s_stats.last_desc), s_desc_buf);
    if (strcmp(s_last_log, s_desc_buf) != 0) {
        ESP_LOGI(TAG, "comp：%s", s_desc_buf);
        copy_str(s_last_log, sizeof(s_last_log), s_desc_buf);
    }
    return true;
}

// 用已 plan 好的 s_plan 做（需要時）blend＋external push＋stats。
// async=true：只 submit，唔 drain（video submit／wait 用）；false：submit 後即 drain。
// 回 false = NONE／buffer 配置失敗／submit 失敗／drain 失敗。NONE 唔計 fails
// （只計 none）；其餘失敗計 fails。
static bool comp_emit_plan(bool async, uint32_t timeout_ms)
{
    if (s_plan.mode == NC_COMP_MODE_NONE) {
        s_stats.none++;
        return false;
    }

    if (s_plan.mode == NC_COMP_MODE_BLEND) {
        const int64_t b0 = esp_timer_get_time();
        const bool rendered = out_buf_ensure(s_plan.out_bytes) &&
                              nc_player_comp_render_plan(&s_plan, s_out_buf,
                                                         s_out_cap,
                                                         (uint16_t)MIX_COMP_BG565);
        const uint32_t us = (uint32_t)(esp_timer_get_time() - b0);
        s_stats.last_blend_us = us;
        if (us > s_stats.max_blend_us) {
            s_stats.max_blend_us = us;
        }
        if (!rendered) {
            s_stats.fails++;
            ESP_LOGE(TAG, "comp BLEND 失敗（out=%u B、cap=%u B）",
                     (unsigned)s_plan.out_bytes, (unsigned)s_out_cap);
            return false;
        }
    }

    if (s_plan.out_px == NULL || s_plan.out_w == 0u || s_plan.out_h == 0u ||
        s_plan.out_x < 0 || s_plan.out_y < 0) {
        s_stats.fails++;
        ESP_LOGE(TAG, "comp output 無效（px=%p rect=%d,%d,%ux%u）",
                 (const void *)s_plan.out_px, (int)s_plan.out_x, (int)s_plan.out_y,
                 (unsigned)s_plan.out_w, (unsigned)s_plan.out_h);
        return false;
    }

    const bool submitted = nc_display_external_submit(
        s_plan.out_px, (uint16_t)s_plan.out_x, (uint16_t)s_plan.out_y,
        s_plan.out_w, s_plan.out_h, s_plan.out_fmt, timeout_ms);
    if (!submitted) {
        s_stats.fails++;
        ESP_LOGW(TAG, "comp submit 失敗（%s %ux%u fmt=%u）",
                 mode_name(s_plan.mode), (unsigned)s_plan.out_w,
                 (unsigned)s_plan.out_h, (unsigned)s_plan.out_fmt);
        return false;
    }
    if (s_plan.mode == NC_COMP_MODE_DIRECT && s_plan.n_layers == 1u) {
        // DIRECT 直接交 caller buffer 畀 display stage；非 pixel build 的 stage chain
        // 會原地改 buffer（fmt／brightness 等），所以成功交出去之後唔可以再保留
        // 呢個 descriptor 指向同一 buffer（下次 composite 會讀到已改／重用內容）。
        // VIDEO layer 由 player 的 submit／wait lifecycle 管理；其餘 layer 喺 direct
        // 成功後清走，caller 下次要重新 set（BLEND 唔受影響，layers 保留）。
        const uint8_t win_ch = s_plan.layers[0].channel;
        if ((int)win_ch != s_video_ch) {
            (void)nc_player_comp_channel_clear(&s_comp, (int)win_ch);
        }
    }
    if (s_plan.mode == NC_COMP_MODE_DIRECT) {
        s_stats.direct++;
    } else {
        s_stats.blend++;
    }

    if (!async) {
        if (!nc_display_external_drain(timeout_ms)) {
            s_stats.fails++;
            ESP_LOGW(TAG, "comp drain timeout（%s）", mode_name(s_plan.mode));
            return false;
        }
    }
    return true;
}

static bool comp_try_output(bool async, uint32_t timeout_ms)
{
    if (!comp_plan_current()) {
        return false;
    }
    return comp_emit_plan(async, timeout_ms);
}

static bool ui_job_has_osd(const nc_disp_job_t *job)
{
    return job != NULL && job->ov_src != NULL && job->ov_w > 0u &&
           job->ov_h > 0u && job->ov_alpha > 0u;
}

// LVGL page 交入（async request handler；job->slot 所有權已由 LVGL 交過嚟）。
// 熱路徑：單一 UI resource → DIRECT，直接用原本 ring job（保留 slot 同 OSD 欄位）
// 交 nc_display_ring_submit_slot → stage chain → render。零 copy、零額外 slot。
// 其他（有其他 layer／UI 被遮／clip 等）→ comp_emit_plan 走合成 output；之後
// UI slot 已用完，還格＋清 UI layer。OSD page 喺非 direct 情況回退舊 ring path
// （明示 warning，唔會靜默漏 OSD）。
static bool ui_page_impl(const nc_disp_job_t *job)
{
    if (job == NULL) {
        return false;
    }
    if (job->slot >= NC_DISP_PAGE_SLOTS || job->px == NULL ||
        job->w == 0u || job->h == 0u || !nc_display_ring_started()) {
        if (job->slot < NC_DISP_PAGE_SLOTS) {
            nc_display_ring_release_slot(job->slot);
        }
        return false;
    }
    if (s_session) {
        // fullscreen session：UI 應該已 suspend；遲到 page 直接還格、唔輸出。
        nc_display_ring_release_slot(job->slot);
        return false;
    }
    if (s_ui_ch < 0) {
        s_ui_ch = nc_player_comp_channel_request(&s_comp, NC_COMP_KIND_UI, "lvgl");
        if (s_ui_ch < 0) {
            ESP_LOGW(TAG, "UI channel 申請失敗 → 舊 ring 路徑");
            return nc_display_ring_submit_slot((nc_disp_job_t *)job);
        }
    }
    nc_comp_layer_t ui;
    memset(&ui, 0, sizeof(ui));
    ui.px = job->px;
    ui.w = job->w;
    ui.h = job->h;
    ui.stride = 0;
    ui.x = (int16_t)job->x;
    ui.y = (int16_t)job->y;
    ui.fmt = job->fmt;
    ui.alpha = 255;
    ui.z = (uint8_t)MIX_UI_Z;
    if (!nc_player_comp_channel_set(&s_comp, s_ui_ch, &ui)) {
        nc_display_ring_release_slot(job->slot);
        return false;
    }
    if (!comp_plan_current()) {
        nc_display_ring_release_slot(job->slot);
        (void)nc_player_comp_channel_clear(&s_comp, s_ui_ch);
        return false;
    }
    const bool ui_direct = (s_plan.mode == NC_COMP_MODE_DIRECT &&
                            s_plan.n_layers == 1u &&
                            s_plan.layers[0].channel == (uint8_t)s_ui_ch);
    if (ui_direct) {
        const bool submitted = nc_display_ring_submit_slot((nc_disp_job_t *)job);
        if (submitted) {
            s_stats.direct++;
        } else {
            s_stats.fails++;
            ESP_LOGW(TAG, "comp UI direct ring submit 失敗（slot=%u）",
                     (unsigned)job->slot);
        }
        // 非 pixel build 的 stage chain 會原地改 buffer（同 DIRECT 清理原因）；
        // 呢個 descriptor 唔可以留低，下一頁會重新 set。
        (void)nc_player_comp_channel_clear(&s_comp, s_ui_ch);
        return submitted;
    }
    if (ui_job_has_osd(job)) {
        ESP_LOGW(TAG, "UI page 有 OSD 但需要合成 → fallback 舊 ring 路徑（唔同其它 layer 合成）");
        const bool submitted = nc_display_ring_submit_slot((nc_disp_job_t *)job);
        (void)nc_player_comp_channel_clear(&s_comp, s_ui_ch);
        if (submitted) {
            s_stats.direct++;
        } else {
            s_stats.fails++;
        }
        return submitted;
    }
    // 少數情況：UI layer 同其他 layer 一齊合成（BLEND）或 UI 被高層遮住。
    // comp_emit_plan sync drain 完，output 已唔再讀 UI slot → 可以還格＋清 UI layer。
    const bool emitted = comp_emit_plan(false, 2000u);
    nc_display_ring_release_slot(job->slot);
    (void)nc_player_comp_channel_clear(&s_comp, s_ui_ch);
    return emitted;
}

// BEGIN 已入 queue 之後，LVGL 仍可能交咗 UI page 排喺 BEGIN 後面；如果唔清走，
// 佢將 ring slot 標咗 in-flight，begin 的 drain 會等一個 mix task 未處理的 page →
// timeout。喺 suspend ack（LVGL 已停）之後、drain 之前，將 queue 頭嘅 UI page
// 逐個取出＋還格。其他 command 留返正常流程（唔會郁）。
static void drop_queued_ui_pages(void)
{
    for (;;) {
        if (s_q == NULL) {
            break;
        }
        mix_req_t peek;
        if (xQueuePeek(s_q, &peek, 0) != pdTRUE || peek.cmd != MIX_REQ_UI_PAGE) {
            break;
        }
        mix_req_t r;
        if (xQueueReceive(s_q, &r, 0) != pdTRUE) {
            break;
        }
        if (r.job.slot < NC_DISP_PAGE_SLOTS) {
            nc_display_ring_release_slot(r.job.slot);
        }
    }
}

static bool mix_begin_impl(void)
{
    if (s_session) {
        s_begin_req = false;
        return true;
    }
    // display screen／fullscreen player：UI（LVGL）通常在呢個模式係關閉嘅。
    // 有 LVGL 就用通用 suspend hook 等佢真停低（ack，通常 < 10 ms）；冇 LVGL
    // build／UI 未 start 就跳過，唔再固定 vTaskDelay(200)。
    bool ui_suspended = false;
    if (nc_ui_display_suspend != NULL) {
        ui_suspended = nc_ui_display_suspend(200);
    }
    // LVGL 已停（或 UI 未起）；清走排喺 BEGIN 後面嘅 UI page，令佢哋唔會令 drain 等。
    drop_queued_ui_pages();
    // drain 已交的 UI page（冇 UI page 時即時回 true）。
    if (!nc_display_external_drain(2000)) {
        ESP_LOGW(TAG, "drain UI page timeout → 恢復 UI");
        if (nc_ui_display_resume != NULL) {
            nc_ui_display_resume();
        } else {
            nc_display_pause(false);
        }
        s_begin_req = false;
        return false;
    }
    // 新 session 由乾淨 resources 開始；external channel 的申請保留，但之前 set 的
    // layer 已可能指向舊 buffer → 一律清走（要 overlay 就 session begin 後再 set）。
    nc_player_comp_clear_layers(&s_comp);
    // fullscreen session 釋放 UI channel：合成器唔會見到 UI channel／resource；
    // resume 後第一頁 UI 交入時再 lazy 申請。呢個就係「LV 冇申請輸入通道」。
    if (s_ui_ch >= 0) {
        (void)nc_player_comp_channel_release(&s_comp, s_ui_ch);
        s_ui_ch = -1;
    }
    s_last_log[0] = '\0';
    s_stats.last_desc[0] = '\0';
    s_session = true;
    s_frame_pending = false;
    s_stats.session = 1;
    s_begin_req = false;
    ESP_LOGI(TAG, "session begin（UI=%s、comp channels=%u）",
             ui_suspended ? "suspended" : "off/absent",
             (unsigned)nc_player_comp_channel_count(&s_comp));
    return true;
}

static bool mix_end_impl(void)
{
    if (!s_session) {
        return true;
    }
    const bool drain_ok = nc_display_external_drain(2000);
    s_frame_pending = false;
    // 清資源（channel 申請保留；video channel 亦只係清 layer，channel 本身保留）。
    nc_player_comp_clear_layers(&s_comp);
    if (s_ui_ch >= 0) {
        (void)nc_player_comp_channel_release(&s_comp, s_ui_ch);
        s_ui_ch = -1;
    }
    s_begin_req = false;
    s_stats.session = 0;
    if (nc_ui_display_resume != NULL) {
        nc_ui_display_resume();
    } else {
        nc_display_pause(false);
    }
    nc_ui_request_reload();
    s_session = false;
    ESP_LOGI(TAG, "session end（UI resumed%s）", drain_ok ? "" : "，drain timeout");
    return drain_ok;
}

static bool ext_ch_valid(int ch)
{
    return (ch >= 0) && (ch < (int)NC_COMP_MAX_CHANNELS) &&
           (ch != s_video_ch) && (ch != s_ui_ch);
}

static void mix_loop(void *arg)
{
    (void)arg;
    while (!nc_task_exit_requested()) {
        mix_req_t req;
        if (xQueueReceive(s_q, &req, pdMS_TO_TICKS(200)) != pdTRUE) {
            continue;
        }
        bool ok = false;
        if (req.req_id != 0u) {
            // 只 reset sync response；async UI page（req_id=0）唔可以掂 s_resp，
            // 否則可能喺上一個 sync caller 未讀完之前清走佢嘅 ok／i。
            s_resp.ok = false;
            s_resp.i = -1;
        }
        switch (req.cmd) {
        case MIX_REQ_BEGIN:
            ok = mix_begin_impl();
            break;
        case MIX_REQ_FRAME:
            if (s_session && !s_frame_pending && req.px != NULL &&
                req.w > 0u && req.h > 0u &&
                video_layer_set(req.px, req.w, req.h, req.fmt)) {
                ok = comp_try_output(false, req.timeout_ms);
                video_layer_clear();
            }
            break;
        case MIX_REQ_SUBMIT:
            if (s_session && !s_frame_pending && req.px != NULL &&
                req.w > 0u && req.h > 0u &&
                video_layer_set(req.px, req.w, req.h, req.fmt)) {
                ok = comp_try_output(true, req.timeout_ms);
                if (ok) {
                    s_frame_pending = true;
                } else {
                    video_layer_clear();
                }
            }
            break;
        case MIX_REQ_WAIT:
            if (s_session) {
                if (s_frame_pending) {
                    ok = nc_display_external_drain(req.timeout_ms);
                    if (!ok) {
                        s_stats.fails++;
                        ESP_LOGW(TAG, "comp video wait drain timeout");
                    }
                    s_frame_pending = false;
                    video_layer_clear();
                } else {
                    ok = true;
                }
            }
            break;
        case MIX_REQ_END:
            ok = mix_end_impl();
            break;
        case MIX_REQ_UI_PAGE:
            // async：LVGL 已交 slot 所有權；結果唔使回覆。
            (void)ui_page_impl(&req.job);
            ok = true;
            break;
        case MIX_REQ_CH_REQ:
            if (req.kind != NC_COMP_KIND_NONE &&
                req.kind != NC_COMP_KIND_VIDEO &&
                req.kind != NC_COMP_KIND_PIXEL &&
                req.kind < NC_COMP_KIND_MAX) {
                const int ch = nc_player_comp_channel_request(&s_comp, req.kind,
                                                              req.owner);
                if (ch >= 0) {
                    s_resp.i = ch;
                    ok = true;
                }
            }
            break;
        case MIX_REQ_CH_REL:
            if (ext_ch_valid(req.ch)) {
                ok = nc_player_comp_channel_release(&s_comp, req.ch);
            }
            break;
        case MIX_REQ_CH_SET:
            if (ext_ch_valid(req.ch)) {
                ok = nc_player_comp_channel_set(&s_comp, req.ch, &req.layer);
            }
            break;
        case MIX_REQ_CH_CLEAR:
            if (ext_ch_valid(req.ch)) {
                ok = nc_player_comp_channel_clear(&s_comp, req.ch);
            }
            break;
        case MIX_REQ_CH_COMMIT:
            if (ext_ch_valid(req.ch) && !s_frame_pending &&
                req.layer.px != NULL &&
                nc_player_comp_channel_set(&s_comp, req.ch, &req.layer)) {
                ok = comp_try_output(false, req.timeout_ms);
            }
            break;
        case MIX_REQ_PRESENT:
            if (!s_frame_pending) {
                ok = comp_try_output(false, req.timeout_ms);
            }
            break;
        case MIX_REQ_STATS:
            s_stats.session = s_session ? 1u : 0u;
            s_resp.stats = s_stats;
            ok = true;
            break;
        case MIX_REQ_INSPECT:
            nc_player_comp_snapshot(&s_comp, nc_tft_view_width(),
                                    nc_tft_view_height(), &s_resp.snap);
            ok = true;
            break;
        default:
            break;
        }
        if (req.req_id != 0u) {
            s_resp.ok = ok;
            s_resp.id = req.req_id;
            if (s_done != NULL) {
                xSemaphoreGive(s_done);
            }
        }
        nc_task_beat();
    }
    if (s_session) {
        (void)mix_end_impl();
    }
}

static esp_err_t mix_start(const nc_task_res_view_t *res, int nres)
{
    (void)res;
    (void)nres;
    if (s_q == NULL) {
        s_q = xQueueCreate((UBaseType_t)MIX_QUEUE_DEPTH, sizeof(mix_req_t));
    }
    if (s_done == NULL) {
        s_done = xSemaphoreCreateBinary();
    }
    if (s_api_mtx == NULL) {
        s_api_mtx = xSemaphoreCreateMutex();
    }
    if (s_q == NULL || s_done == NULL || s_api_mtx == NULL) {
        return ESP_ERR_NO_MEM;
    }
    xQueueReset(s_q);
    s_session = false;
    s_frame_pending = false;
    s_ready = false;
    s_begin_req = false;
    s_ui_ch = -1;
    s_video_ch = -1;
    s_last_log[0] = '\0';
    s_desc_buf[0] = '\0';
    memset(&s_stats, 0, sizeof(s_stats));
    memset(&s_resp, 0, sizeof(s_resp));
    nc_player_comp_init(&s_comp);
    // 預留 VIDEO 輸入通道：player 永遠係 VIDEO producer；external 只可以申請
    // UI／EXTRA（VIDEO／PIXEL 係 player 內部保留；release／set 亦會擋 VIDEO）。
    s_video_ch = nc_player_comp_channel_request(&s_comp, NC_COMP_KIND_VIDEO,
                                                "player");
    if (s_video_ch < 0) {
        ESP_LOGE(TAG, "VIDEO channel 申請失敗");
        return ESP_ERR_NO_MEM;
    }
    s_ready = true;
    return ESP_OK;
}

static void mix_stop(void)
{
    s_ready = false;
    // queue／output buffer 留返（唔 delete）：task manager 會停 loop；buffer 重啟重用。
}

static const nc_task_loop_t s_loops[] = {
    {
        .name = "player_mix_loop",
        .fn = mix_loop,
        .stack = 3072,
        .stack_in_ext = true,      // PSRAM stack，唔搶 internal
        .prio = 5,
        .core = NC_TASK_CORE_ANY,
        .layer = 6,
        .period_ms = 0,
        .watchdog = false,
    },
};

static const nc_task_t s_task = {
    .name = "player_mix_task",
    .is_task = true,
    .kind = NC_TASK_NORMAL,
    .level = 4,
    .order = 26,
    .on_start = mix_start,
    .on_stop = mix_stop,
    .loops = s_loops,
    .nloops = 1,
};

NC_TASK_AUTO_REG(player_mix, &s_task);

// ── queue API（全部經 s_api_mtx 序列化；req_id 令 timeout 後殘留 request 唔會
//    被下一個 caller 當成自己的回覆）─────────────────────────────────────
static bool mix_call(mix_req_t *r, mix_resp_t *out)
{
    if (r == NULL || s_q == NULL || s_done == NULL || s_api_mtx == NULL) {
        return false;
    }
    if (r->timeout_ms == 0u) {
        r->timeout_ms = MIX_DEF_TIMEOUT_MS;
    }
    if (xSemaphoreTake(s_api_mtx, portMAX_DELAY) != pdTRUE) {
        return false;
    }
    (void)xSemaphoreTake(s_done, 0);   // 清舊 completion
    r->req_id = ++s_req_id;
    if (r->req_id == 0u) {
        r->req_id = ++s_req_id;
    }
    bool ok = false;
    if (xQueueSend(s_q, r, pdMS_TO_TICKS(r->timeout_ms)) != pdTRUE) {
        xSemaphoreGive(s_api_mtx);
        return false;
    }
    const TickType_t budget = (pdMS_TO_TICKS(r->timeout_ms) > 0)
                                  ? pdMS_TO_TICKS(r->timeout_ms) : 1;
    const TickType_t t0 = xTaskGetTickCount();
    for (;;) {
        const TickType_t elapsed = xTaskGetTickCount() - t0;
        if (elapsed >= budget) {
            break;
        }
        if (xSemaphoreTake(s_done, budget - elapsed) != pdTRUE) {
            break;
        }
        if (s_resp.id == r->req_id) {
            if (out != NULL) {
                *out = s_resp;
            }
            ok = s_resp.ok;
            break;
        }
        // 舊 request（timeout 後殘留）的 completion → 繼續等自己嗰個。
    }
    xSemaphoreGive(s_api_mtx);
    return ok;
}

static bool mix_simple(uint8_t cmd, const uint8_t *px, uint16_t w, uint16_t h,
                       uint8_t fmt, uint32_t timeout_ms)
{
    mix_req_t r;
    memset(&r, 0, sizeof(r));
    r.cmd = cmd;
    r.ch = -1;
    r.px = px;
    r.w = w;
    r.h = h;
    r.fmt = fmt;
    r.timeout_ms = timeout_ms;
    return mix_call(&r, NULL);
}

static bool mix_layer_req(uint8_t cmd, int ch, const nc_comp_layer_t *layer,
                          uint32_t timeout_ms)
{
    mix_req_t r;
    memset(&r, 0, sizeof(r));
    r.cmd = cmd;
    r.ch = (int16_t)ch;
    r.timeout_ms = timeout_ms;
    if (layer != NULL) {
        r.layer = *layer;
    }
    return mix_call(&r, NULL);
}

bool nc_player_mix_begin(void)
{
    // 由送 BEGIN 到 mix task 接手期間，UI page 暫時行舊 ring 路徑（唔好入 queue
    // 排喺 BEGIN 後面）；mix_begin_impl 會喺 suspend ack 後清走任何殘留 UI page。
    if (!s_session) {
        s_begin_req = true;
    }
    const bool ok = mix_simple(MIX_REQ_BEGIN, NULL, 0, 0, 0, 3000);
    s_begin_req = false;
    return ok;
}

bool nc_player_mix_frame(const uint8_t *pixels, uint16_t w, uint16_t h,
                         uint8_t fmt, uint32_t timeout_ms)
{
    return mix_simple(MIX_REQ_FRAME, pixels, w, h, fmt,
                      norm_timeout(timeout_ms, 2000u));
}

bool nc_player_mix_submit(const uint8_t *pixels, uint16_t w, uint16_t h,
                          uint8_t fmt, uint32_t timeout_ms)
{
    return mix_simple(MIX_REQ_SUBMIT, pixels, w, h, fmt,
                      norm_timeout(timeout_ms, 2000u));
}

bool nc_player_mix_wait(uint32_t timeout_ms)
{
    return mix_simple(MIX_REQ_WAIT, NULL, 0, 0, 0,
                      norm_timeout(timeout_ms, 3000u));
}

bool nc_player_mix_end(void)
{
    return mix_simple(MIX_REQ_END, NULL, 0, 0, 0, 3000);
}

bool nc_player_mix_ui_page(const nc_disp_job_t *job)
{
    if (job == NULL || job->slot >= NC_DISP_PAGE_SLOTS || !s_ready || s_q == NULL) {
        return false;
    }
    if (job->px == NULL || job->w == 0u || job->h == 0u) {
        return false;
    }
    if (!s_session && s_begin_req) {
        return false;   // 交 caller fallback 舊 ring（session transition／queue 未 ready）
    }
    mix_req_t r;
    memset(&r, 0, sizeof(r));
    r.cmd = MIX_REQ_UI_PAGE;
    r.ch = -1;
    r.job = *job;
    r.req_id = 0u;      // async：唔使 mix task 回覆
    if (xQueueSend(s_q, &r, 0) == pdTRUE) {
        return true;
    }
    if (s_session) {
        // session 中 queue 滿（極少數）：caller 已交所有權；直接還格，唔好 fallback
        // ring（否則 UI 會疊上 video）。mix task handler 正常會喺自己 context 還格。
        nc_display_ring_release_slot(job->slot);
        return true;
    }
    return false;
}

int nc_player_mix_channel_request(uint8_t kind, const char *owner,
                                  uint32_t timeout_ms)
{
    mix_req_t r;
    memset(&r, 0, sizeof(r));
    r.cmd = MIX_REQ_CH_REQ;
    r.ch = -1;
    r.kind = kind;
    r.timeout_ms = norm_timeout(timeout_ms, MIX_DEF_TIMEOUT_MS);
    copy_str(r.owner, sizeof(r.owner), (owner != NULL) ? owner : "?");
    mix_resp_t resp;
    memset(&resp, 0, sizeof(resp));
    resp.i = -1;
    const bool ok = mix_call(&r, &resp);
    return (ok && resp.i >= 0) ? resp.i : -1;
}

bool nc_player_mix_channel_release(int ch, uint32_t timeout_ms)
{
    return mix_layer_req(MIX_REQ_CH_REL, ch, NULL,
                         norm_timeout(timeout_ms, MIX_DEF_TIMEOUT_MS));
}

bool nc_player_mix_channel_set(int ch, const nc_comp_layer_t *layer,
                               uint32_t timeout_ms)
{
    if (layer == NULL) {
        return false;
    }
    return mix_layer_req(MIX_REQ_CH_SET, ch, layer,
                         norm_timeout(timeout_ms, MIX_DEF_TIMEOUT_MS));
}

bool nc_player_mix_channel_clear(int ch, uint32_t timeout_ms)
{
    return mix_layer_req(MIX_REQ_CH_CLEAR, ch, NULL,
                         norm_timeout(timeout_ms, MIX_DEF_TIMEOUT_MS));
}

bool nc_player_mix_channel_commit(int ch, const nc_comp_layer_t *layer,
                                  uint32_t timeout_ms)
{
    if (layer == NULL) {
        return false;
    }
    return mix_layer_req(MIX_REQ_CH_COMMIT, ch, layer,
                         norm_timeout(timeout_ms, MIX_DEF_TIMEOUT_MS));
}

bool nc_player_mix_present(uint32_t timeout_ms)
{
    return mix_simple(MIX_REQ_PRESENT, NULL, 0, 0, 0,
                      norm_timeout(timeout_ms, MIX_DEF_TIMEOUT_MS));
}

bool nc_player_mix_comp_stats(nc_player_mix_comp_stats_t *out,
                              uint32_t timeout_ms)
{
    if (out == NULL) {
        return false;
    }
    mix_req_t r;
    memset(&r, 0, sizeof(r));
    r.cmd = MIX_REQ_STATS;
    r.ch = -1;
    r.timeout_ms = norm_timeout(timeout_ms, MIX_DEF_TIMEOUT_MS);
    mix_resp_t resp;
    memset(&resp, 0, sizeof(resp));
    if (!mix_call(&r, &resp)) {
        return false;
    }
    *out = resp.stats;
    return true;
}

bool nc_player_mix_comp_inspect(nc_comp_snapshot_t *out, uint32_t timeout_ms)
{
    if (out == NULL) {
        return false;
    }
    mix_req_t r;
    memset(&r, 0, sizeof(r));
    r.cmd = MIX_REQ_INSPECT;
    r.ch = -1;
    r.timeout_ms = norm_timeout(timeout_ms, MIX_DEF_TIMEOUT_MS);
    mix_resp_t resp;
    memset(&resp, 0, sizeof(resp));
    if (!mix_call(&r, &resp)) {
        return false;
    }
    *out = resp.snap;
    return true;
}

// `status comp` 區塊：stats＋現時 channels 的 inspect。timeout 短（300 ms），
// 費事 player 忙／task 停咗拖死 status；查唔到回 en=0（唔會半截 JSON）。
size_t nc_player_mix_comp_json(char *buf, size_t cap)
{
    if (buf == NULL || cap == 0u) {
        return 0u;
    }
    buf[0] = '\0';
    size_t off = 0u;

    {
        nc_player_mix_comp_stats_t st;
        memset(&st, 0, sizeof(st));
        if (!nc_player_mix_comp_stats(&st, 300u)) {
            const int n = snprintf(buf, cap, "\"comp\":{\"en\":0}");
            return (n > 0 && (size_t)n < cap) ? (size_t)n : 0u;
        }
        const char *fmtname = (st.last_fmt == (uint8_t)NC_COMP_FMT_RGB565_BE)
                                  ? "BE" : "LE";
        off = json_append(
            buf, cap, off,
            "\"comp\":{\"en\":1,\"session\":%u,\"builds\":%u,\"direct\":%u,"
            "\"blend\":%u,\"none\":%u,\"fails\":%u,\"last\":{\"mode\":\"%s\","
            "\"channels\":%u,\"resources\":%u,\"visible\":%u,\"hidden\":%u,"
            "\"fmt\":\"%s\",\"rect\":[%u,%u,%u,%u],\"seq\":%u,\"blend_us\":%u,"
            "\"max_blend_us\":%u,\"desc\":",
            (unsigned)st.session, (unsigned)st.builds, (unsigned)st.direct,
            (unsigned)st.blend, (unsigned)st.none, (unsigned)st.fails,
            mode_name(st.last_mode), (unsigned)st.last_channels,
            (unsigned)st.last_resources, (unsigned)st.last_visible,
            (unsigned)st.last_hidden, fmtname, (unsigned)st.last_x,
            (unsigned)st.last_y, (unsigned)st.last_w, (unsigned)st.last_h,
            (unsigned)st.last_seq, (unsigned)st.last_blend_us,
            (unsigned)st.max_blend_us);
        off = json_put_escaped(buf, cap, off, st.last_desc);
        off = json_append(buf, cap, off, "},\"channels\":[");
    }

    {
        nc_comp_snapshot_t sn;
        memset(&sn, 0, sizeof(sn));
        const bool have = nc_player_mix_comp_inspect(&sn, 300u);
        if (have) {
            const uint8_t n = (sn.n_channels > NC_COMP_MAX_CHANNELS)
                                  ? (uint8_t)NC_COMP_MAX_CHANNELS : sn.n_channels;
            for (uint8_t i = 0u; i < n; i++) {
                const nc_comp_input_t *in = &sn.inputs[i];
                const char *kind = nc_player_comp_kind_name(in->kind);
                const char *fmt = (in->fmt == (uint8_t)NC_COMP_FMT_RGB565_BE)
                                      ? "BE" : "LE";
                off = json_append(buf, cap, off,
                                  "%s{\"ch\":%u,\"kind\":\"%s\",\"owner\":",
                                  (i == 0u) ? "" : ",",
                                  (unsigned)in->channel, kind);
                off = json_put_escaped(buf, cap, off, in->owner);
                off = json_append(
                    buf, cap, off,
                    ",\"flags\":%u,\"x\":%d,\"y\":%d,\"w\":%u,\"h\":%u,"
                    "\"fmt\":\"%s\",\"alpha\":%u,\"z\":%u,\"seq\":%u}",
                    (unsigned)in->flags, (int)in->x, (int)in->y,
                    (unsigned)in->w, (unsigned)in->h, fmt,
                    (unsigned)in->alpha, (unsigned)in->z,
                    (unsigned)in->seq);
            }
        }
        off = json_append(buf, cap, off, "]}");
    }

    if (off >= cap) {
        const int n = snprintf(buf, cap, "\"comp\":{\"en\":1,\"truncated\":1}");
        return (n > 0 && (size_t)n < cap) ? (size_t)n : 0u;
    }
    return off;
}
