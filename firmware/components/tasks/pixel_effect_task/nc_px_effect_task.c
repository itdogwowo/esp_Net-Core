// nc_px_effect_task.c — 四層管線第一段 pixel_effect_task：只生產波形值（layout 版）。
//
// 2026-11-25 四層四任務：
//   **pixel_effect_task**（本檔）→ pixel_paint_task（抖動＋配對）→
//   pixel_encode_task（畫波）→ render_task（公用推送）。
//
// 唔讀 /data、唔碰 map／write／ring；plan（aprog 清單）由 pair 經
// nc_pipe_aprog_publish() 發佈，這裡 copy 一份再自己建 wave table。
//
// 值流按 **asset 去重**：500 個 group 共用 20 個效果 → 只有 20 條值流。
// 兩塊 pool 交替寫、pair 用 ack(seq) 交還，所以 pair 唔會讀到寫到一半的值流。
#include "sdkconfig.h"

#if CONFIG_NETCORE_CONTENT

#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_timer.h"

#include "nc_pipeline.h"
#include "nc_px_engine.h"   // nc_px_engine_tables_init（正弦／gamma 表）
#include "nc_pixel_effects.h"   // builtin_c program segments：nc_pixel_effects_register()
#include "nc_prio.h"
#include "nc_px_effect_hook.h"   // 效果插件 tick（ncm 載入器註冊）
#include "nc_px_nce.h"     // .nce 值流信箱
#include "nc_task.h"
#include "nc_mode_state.h" // mode schedule subscriber（2026-12-16）

static const char *TAG = "px_effect";

static SemaphoreHandle_t s_mtx;
static uint32_t s_gen;                     // 目前生效的 plan gen（0 = 未取過）

// aprog 副本（每份 cap × 536 B）**放 PSRAM**，唔佔 internal。
// 冇固定上限：按 naprog 配置／倍增；只有指標陣列留 internal。
static nc_pipe_aprog_set_t s_set;          // 目前生效的 aprog 副本（own arrays）

// 值流 pool（兩塊交替）；pool[slot] 長度 = Σ nv
static uint16_t *s_pool[2];
static uint32_t s_pool_n[2];
static uint32_t s_slot_len;                // 每塊 pool 的 uint16 數目
static volatile uint32_t s_slot_seq[2];    // 每個 slot 最新寫入的 seq
static volatile uint32_t s_slot_plan[2];   // 每個 slot 屬於邊個 plan（FIFO 取格要對得上 nv）
static volatile uint32_t s_slot_tpub[2];   // 每個 slot 完成時間（pair 算 latency）
static volatile uint32_t s_slot_naprog[2]; // 每個 slot 當時有幾多條值流
static volatile uint32_t s_ack;            // pair 已消化的 seq
static TaskHandle_t s_effect_task;         // 呢條 loop（ack 時叫醒它）
static uint8_t s_next_slot;
static uint32_t s_seq;
static uint32_t s_step;
static nc_mode_mirror_t s_mode_mirror;   // effect 自己的 mode state cache（自己數步）

static nc_pipe_effect_frame_t s_pub_frame;

// wave table（每條值流一塊；plan 變更時重建）
static uint16_t **s_wave;
static uint32_t *s_wave_len;
static uint32_t s_wave_cap;

// frame 的 view 陣列（effect 擁有；pair 只讀）
static uint16_t **s_frame_vals;
static uint32_t *s_frame_nv;
static uint32_t s_frame_cap;
// FIFO 取格（nc_pipe_effect_copy_next）：view 由「pool 起點 + 固定 offset」重建。
// offset 只由 plan 決定（同一 plan 兩格一樣），所以一份就夠；s_view 係回傳用的暫存。
static uint32_t *s_off;
static uint16_t **s_view;

// aprog 集：pair 是唯一寫者、effect 是唯一讀者。
// 雙緩衝＋一個 volatile 索引，publish 只係換索引（唔使鎖、唔會同效果 loop 爭）。
static nc_pipe_aprog_set_t s_sets[2];      // 2 份發佈緩衝（own arrays，PSRAM）
static volatile uint32_t   s_set_idx;
static volatile uint32_t   s_set_seq;        // 每次 publish +1
static uint32_t            s_set_seen;       // effect 已取到第幾個

// 按需要配置／倍增一份 set 的 nv／aprog（PSRAM）。
static bool set_reserve(nc_pipe_aprog_set_t *t, uint32_t cap)
{
    if (cap == 0) {
        return false;
    }
    if (t->cap >= cap && t->nv != NULL && t->aprog != NULL) {
        return true;
    }
    uint32_t *nv = (uint32_t *)heap_caps_malloc((size_t)cap * sizeof(uint32_t),
                                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    nc_px_aprog_t *ap = (nc_px_aprog_t *)heap_caps_malloc((size_t)cap * sizeof(nc_px_aprog_t),
                                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (nv == NULL || ap == NULL) {
        heap_caps_free(nv);
        heap_caps_free(ap);
        return false;
    }
    if (t->nv != NULL) {
        heap_caps_free(t->nv);
    }
    if (t->aprog != NULL) {
        heap_caps_free(t->aprog);
    }
    t->nv = nv;
    t->aprog = ap;
    t->cap = cap;
    return true;
}

void nc_pipe_aprog_publish(const nc_px_aprog_t *aprog, uint32_t naprog, uint32_t gen)
{
    if (aprog == NULL || naprog == 0) {
        return;
    }
    const uint32_t slot = (s_set_idx == 0u) ? 1u : 0u;
    nc_pipe_aprog_set_t *dst = &s_sets[slot];
    if (!set_reserve(dst, naprog)) {
        ESP_LOGE(TAG, "aprog set 配置失敗（naprog=%u）", (unsigned)naprog);
        return;
    }
    dst->plan_gen = gen;
    dst->naprog = naprog;
    for (uint32_t i = 0; i < naprog; i++) {
        dst->aprog[i] = aprog[i];
        dst->nv[i] = aprog[i].nv;
    }
    s_set_idx = slot;
    s_set_seq++;
}

bool nc_pipe_aprog_snapshot(nc_pipe_aprog_set_t *out)
{
    if (out == NULL) {
        return false;
    }
    const uint32_t seq = s_set_seq;
    if (seq == 0 || seq == s_set_seen) {
        return false;
    }
    const nc_pipe_aprog_set_t *src = &s_sets[s_set_idx];
    if (!set_reserve(out, src->naprog)) {
        return false;
    }
    out->plan_gen = src->plan_gen;
    out->naprog = src->naprog;
    memcpy(out->nv, src->nv, (size_t)src->naprog * sizeof(uint32_t));
    memcpy(out->aprog, src->aprog, (size_t)src->naprog * sizeof(nc_px_aprog_t));
    s_set_seen = seq;
    return true;
}

static void waves_free(void)
{
    for (uint32_t i = 0; i < s_wave_cap; i++) {
        if (s_wave[i] != NULL) {
            heap_caps_free(s_wave[i]);
            s_wave[i] = NULL;
        }
        s_wave_len[i] = 0;
    }
}

// 指標陣列按 naprog 倍增（internal，細）
static bool wave_slots_reserve(uint32_t cap)
{
    if (cap <= s_wave_cap) {
        return true;
    }
    uint16_t **w = (uint16_t **)heap_caps_malloc((size_t)cap * sizeof(*w),
                                                 MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    uint32_t *l = (uint32_t *)heap_caps_malloc((size_t)cap * sizeof(*l),
                                               MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (w == NULL || l == NULL) {
        heap_caps_free(w);
        heap_caps_free(l);
        return false;
    }
    memset(w, 0, (size_t)cap * sizeof(*w));
    memset(l, 0, (size_t)cap * sizeof(*l));
    for (uint32_t i = 0; i < s_wave_cap; i++) {
        w[i] = s_wave[i];
        l[i] = s_wave_len[i];
    }
    heap_caps_free(s_wave);
    heap_caps_free(s_wave_len);
    s_wave = w;
    s_wave_len = l;
    s_wave_cap = cap;
    return true;
}

static bool waves_build(void)
{
    // ★ 正弦／gamma 表唔係「自動有」：nc_px_engine_sin_lin() 讀的 s_sin_lin[] 預設全 0，
    //   冇 init 就永遠回 2048 → 所有效果都係「中位平線」（燈唔動、phi／F 完全冇作用）。
    //   以前只有舊 8×8 引擎／bench／test_action 會 init，Show 的 content 路徑漏了。
    //   呢個 function 冪等（s_gam[1023] == 0 才建），每次 reload 呼叫都安全。
    nc_px_engine_tables_init();
    waves_free();
    if (!wave_slots_reserve(s_set.naprog)) {
        ESP_LOGW(TAG, "wave 指標陣列配置失敗（naprog=%u）", (unsigned)s_set.naprog);
        return false;
    }
    for (uint32_t i = 0; i < s_set.naprog; i++) {
        const uint32_t total = s_set.aprog[i].prog.total;
        if (total == 0 || total > 8192) {
            continue;
        }
        uint16_t *w = (uint16_t *)heap_caps_malloc(total * sizeof(uint16_t),
                                                   MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        if (w == NULL) {
            ESP_LOGW(TAG, "wave table OOM（aprog %u, total %u）→ fallback interpreter",
                     (unsigned)i, (unsigned)total);
            continue;
        }
        for (uint32_t p = 0; p < total; p++) {
            w[p] = nc_px_engine_program_value(&s_set.aprog[i].prog, p);
        }
        s_wave[i] = w;
        s_wave_len[i] = total;
    }
    return true;
}

static void pools_free(void)
{
    for (int i = 0; i < 2; i++) {
        if (s_pool[i] != NULL) {
            heap_caps_free(s_pool[i]);
            s_pool[i] = NULL;
        }
        s_pool_n[i] = 0;
        s_slot_seq[i] = 0;
        s_slot_plan[i] = 0;
        s_slot_tpub[i] = 0;
        s_slot_naprog[i] = 0;
    }
    s_slot_len = 0;
}

static bool pools_alloc(uint32_t total)
{
    pools_free();
    if (total == 0) {
        return false;
    }
    // 2026-12-21 用家定案：SRAM 太寶貴，效果值流 pool（兩塊 ping-pong）一律 PSRAM；
    // 唔再按 48 KB 門檻優先 internal。只有 PSRAM 真的要唔到（例如冇 PSRAM 嘅板／
    // heap 唔夠）才 fallback internal 保命，正常情況兩塊都會在 PSRAM。
    const size_t pool_bytes = (size_t)total * sizeof(uint16_t);
    bool all_psram = true;
    for (int i = 0; i < 2; i++) {
        s_pool[i] = (uint16_t *)heap_caps_malloc(pool_bytes,
                                                 MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_pool[i] == NULL) {
            all_psram = false;
            ESP_LOGW(TAG, "值流 pool[%d] PSRAM %u B 失敗 → fallback internal",
                     i, (unsigned)pool_bytes);
            s_pool[i] = (uint16_t *)heap_caps_malloc(pool_bytes,
                                                     MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        }
        if (s_pool[i] == NULL) {
            pools_free();
            return false;
        }
        s_pool_n[i] = total;
    }
    s_slot_len = total;
    s_next_slot = 0;
    s_slot_seq[0] = 0;
    s_slot_seq[1] = 0;
    s_ack = 0;
    ESP_LOGD(TAG, "值流 pool：%u B ×2（%s）", (unsigned)pool_bytes,
             all_psram ? "PSRAM" : "fallback internal");
    return true;
}

bool nc_pipe_effect_copy(nc_pipe_effect_frame_t *out)
{
    if (out == NULL || s_mtx == NULL) {
        return false;
    }
    if (xSemaphoreTake(s_mtx, portMAX_DELAY) != pdTRUE) {
        return false;
    }
    const bool ok = (s_seq != 0);
    if (ok) {
        *out = s_pub_frame;
    }
    xSemaphoreGive(s_mtx);
    return ok;
}

uint32_t nc_px_effect_frames(void)
{
    return s_seq;      // 單調遞增：effect 發佈咗幾多幀
}

// pair：按 seq 次序拿「最舊而未消化」的一幀（嚴格 FIFO）。
// 為什麼要另一支：copy() 永遠給最新——pair 慢一輪時，較舊那格會被下一次 ack
// 順手釋放（s_ack 單調遞增 → 兩格一齊變可寫），舊格永遠冇被畫過。
// 2026-12-01 用家定案：一格都唔可以跳，所以 pair 一定要逐個 seq 消化。
bool nc_pipe_effect_copy_next(nc_pipe_effect_frame_t *out, uint32_t after_seq)
{
    if (out == NULL || s_mtx == NULL) {
        return false;
    }
    if (xSemaphoreTake(s_mtx, portMAX_DELAY) != pdTRUE) {
        return false;
    }
    int      best     = -1;
    uint32_t best_seq = 0;
    for (int i = 0; i < 2; i++) {
        const uint32_t sq = s_slot_seq[i];
        if (sq == 0 || sq <= after_seq) {
            continue;
        }
        if ((uint32_t)s_slot_plan[i] != s_gen) {
            continue;                  // plan 已換：舊格唔可以交出去（nv 唔同）
        }
        if (best < 0 || sq < best_seq) {
            best = i;
            best_seq = sq;
        }
    }
    bool ok = false;
    if (best >= 0 && s_view != NULL && s_frame_nv != NULL) {
        const uint32_t n = s_slot_naprog[best];
        for (uint32_t i = 0; i < n && i < s_frame_cap; i++) {
            s_view[i] = s_pool[best] + s_off[i];
        }
        out->seq = best_seq;
        out->plan_gen = (uint32_t)s_slot_plan[best];
        out->t_pub_us = (uint32_t)s_slot_tpub[best];
        out->naprog = n;
        out->nv = s_frame_nv;
        out->vals = s_view;
        ok = true;
    }
    xSemaphoreGive(s_mtx);
    return ok;
}

void nc_pipe_effect_ack(uint32_t seq)
{
    if (seq > s_ack) {
        s_ack = seq;
        if (s_effect_task != NULL) {
            xTaskNotifyGive(s_effect_task);   // 有 slot 消化咗 → 生產者可以再產
        }
    }
}

// 等一個「pair 已消化」的 slot（pair 慢就等，唔會撕裂值流）
static bool wait_slot(uint8_t slot)
{
    if (s_slot_seq[slot] == 0 || s_slot_seq[slot] <= s_ack) {
        return true;
    }
    return false;
}

// 用預算好的 wave table 算一條值流（同 nc_px_aprog_vals 等價）
static uint32_t cached_vals(uint32_t i, uint32_t step, uint16_t *out, uint32_t cap)
{
    const nc_px_aprog_t *ap = &s_set.aprog[i];
    const nc_px_asset_t *a = ap->asset;
    if (a == NULL || out == NULL) {
        return 0;
    }
    uint32_t n = ap->nv;
    if (n > cap) {
        n = cap;
    }
    // `.nce`：值流唔係畫波，而係插件每 tick 填好的信箱（0–255 → <<4 入 12-bit）。
    // 未 publish（插件未開／未跑）→ 全 0（黑），唔會讀到亂數。
    if (a->kind == NC_PX_ASSET_NCE) {
        nc_px_nce_frame_t f;
        if (!nc_px_nce_latest(&f) || f.data == NULL) {
            memset(out, 0, (size_t)n * sizeof(uint16_t));
            return n;
        }
        const uint32_t k = nc_px_nce_to_vals(f.data, f.bytes, out, n);
        for (uint32_t j = k; j < n; j++) {
            out[j] = 0;
        }
        return n;
    }
    // 2026-12-21 prototype：JSON program 可以將 builtin_c wave 當作 segment
    // （type:"wave"，gain/breath_ms/wave_ms；end_Time 到就換下一段參數）。
    // 一個 wave segment 交 px×3 RGB values（8.8 renderer → >>4 入 12-bit pool）。
    const nc_px_prog_t *prog = &ap->prog;
    if (prog->n > 0 && prog->total > 0) {
        const uint32_t speed = (a->speed == 0) ? 1 : a->speed;
        uint32_t g = ((step / speed) * (uint32_t)a->step + (uint32_t)a->offset);
        g %= prog->total;
        const nc_px_prog_seg_t *sg = NULL;
        for (uint16_t si = 0; si < prog->n; si++) {
            if (g < prog->seg[si].end) {
                sg = &prog->seg[si];
                break;
            }
        }
        if (sg != NULL && sg->kind == NC_PX_SEG_WAVE) {
            // wave 係整幅 RGB buffer：nv 要 = px × 3（pixel_n=192 → 64 px）。
            if (n < 3u || (n % 3u) != 0) {
                memset(out, 0, (size_t)n * sizeof(uint16_t));
                return n;
            }
            const nc_px_engine_desc_t *d = nc_px_engine_find(NC_PX_EFF_WAVE);
            if (d == NULL || d->render == NULL) {
                memset(out, 0, (size_t)n * sizeof(uint16_t));
                return n;
            }
            const uint32_t px = n / 3u;
            nc_px_engine_params_t ep;
            memset(&ep, 0, sizeof(ep));
            ep.gain = sg->gain;
            ep.breath_ms = sg->breath_ms;
            ep.wave_ms = sg->wave_ms;
            nc_px_engine_in_t in;
            memset(&in, 0, sizeof(in));
            in.px = px;
            in.w = px;
            in.h = 1;
            in.zone = 0;
            // 每段由 0 計 local time（end_Time 換段 → 呼吸／波 phase 重新開始，變奏明顯）。
            in.now_us = (int64_t)(g - sg->start) * (int64_t)NC_PX_ENGINE_STEP_US;
            in.params = &ep;
            d->render(NULL, &in, out);
            for (uint32_t j = 0; j < n; j++) {
                out[j] = (uint16_t)(out[j] >> 4);      // 8.8 → 12-bit
            }
            if (a->reverse) {                       // 反向：反轉 px 次序（RGB 三值一組）
                for (uint32_t lo = 0, hi = px - 1u; lo < hi; lo++, hi--) {
                    for (uint32_t c = 0; c < 3u; c++) {
                        const uint16_t t = out[lo * 3u + c];
                        out[lo * 3u + c] = out[hi * 3u + c];
                        out[hi * 3u + c] = t;
                    }
                }
            }
            return n;
        }
    }
    if (s_wave[i] == NULL) {
        return nc_px_aprog_vals(ap, step, out, n);
    }
    const uint32_t speed = (a->speed == 0) ? 1 : a->speed;
    uint32_t ph = ((step / speed) * (uint32_t)a->step + (uint32_t)a->offset);
    const uint32_t total = s_wave_len[i];
    ph = total ? (ph % total) : 0;
    for (uint32_t k = 0; k < n; k++) {
        const uint32_t idx = a->reverse ? (n - 1u - k) : k;
        uint32_t p = ph + idx * (uint32_t)a->spacing;
        p = total ? (p % total) : 0;
        out[k] = s_wave[i][p];
    }
    return n;
}

static void effect_loop(void *arg)
{
    (void)arg;
    s_effect_task = xTaskGetCurrentTaskHandle();
    nc_mode_mirror_init(&s_mode_mirror);

    if (s_mtx == NULL) {
        s_mtx = xSemaphoreCreateMutex();
    }
    nc_pixel_effects_register();    // 冪等：令 builtin_c wave/solid/ramp descriptors 真係入 registry
    // 效果器叫 ncm 掃描／載入效果插件（一次性；ncm 之後只提供 API）。
    const nc_px_effect_load_fn_t load = nc_px_effect_load_hook();
    if (load != NULL) {
        load();
    }
    while (!nc_task_exit_requested()) {
        // 效果插件由效果器驅動：ncm 只係載入器，喺 on_start 註冊一個 tick 函數；
        // 喺呢度（effect 自己核心、自己迴圈）叫，publish nce 都喺同一個 core。
        const nc_px_effect_tick_fn_t tick = nc_px_effect_tick_hook();
        if (tick != NULL) {
            tick();
        }
        // Mode subscriber：讀 manager 發佈的 current/next + token + steps。
        // 唔收 completion、唔回報；effect 自己 count，每一步之前／之後對比。
        nc_mode_state_t ms;
        if (nc_mode_state_get(&ms)) {
            const uint32_t mev = nc_mode_mirror_sync(&s_mode_mirror, &ms);
            if ((mev & (NC_MODE_MIRROR_EV_INIT | NC_MODE_MIRROR_EV_RESYNC |
                        NC_MODE_MIRROR_EV_ADVANCE | NC_MODE_MIRROR_EV_STOP |
                        NC_MODE_MIRROR_EV_END)) != 0u) {
                ESP_LOGD(TAG, "mode mirror ev=0x%02x → token=%u mode=0x%04x step=%u/%u",
                         (unsigned)mev, (unsigned)s_mode_mirror.token,
                         (unsigned)s_mode_mirror.mode, (unsigned)s_mode_mirror.step,
                         (unsigned)s_mode_mirror.steps_total);
            }
            // 自己一步完而 manager 未追上（local 跑前一個 token）、暫停／熄燈、
            // 或者已經數完而未知 next：等 manager 發佈新 token／state。
            if (ms.seq != 0u && s_mode_mirror.initialized) {
                const bool blocked =
                    (ms.mode == 0u) ||
                    (s_mode_mirror.token != ms.token) ||
                    (s_mode_mirror.mode != ms.mode) ||
                    (s_mode_mirror.play_state != NC_MODE_PLAY_PLAYING) ||
                    (s_mode_mirror.steps_total > 0u &&
                     s_mode_mirror.step >= s_mode_mirror.steps_total);
                if (blocked) {
                    nc_task_beat();
                    vTaskDelay(pdMS_TO_TICKS(1));
                    continue;
                }
            }
        }
        // snapshot 直接寫入工作副本（PSRAM；唔喺棧上開 17 KB）
        if (nc_pipe_aprog_snapshot(&s_set)) {
            s_gen = s_set.plan_gen;
            s_step = 0;
            waves_build();
            uint32_t total = 0;
            for (uint32_t i = 0; i < s_set.naprog; i++) {
                total += s_set.nv[i];
            }
            if (!pools_alloc(total)) {
                ESP_LOGE(TAG, "值流 pool 配置失敗（%u 個 uint16）", (unsigned)total);
                vTaskDelay(pdMS_TO_TICKS(100));
                continue;
            }
            ESP_LOGD(TAG, "plan gen=%u：%u 條值流（%u 值、pool ×2）",
                     (unsigned)s_gen, (unsigned)s_set.naprog, (unsigned)total);
        } else if (s_gen == 0) {
            nc_task_beat();
            vTaskDelay(pdMS_TO_TICKS(10));      // pair 未發佈 aprog
            continue;
        }

        // 揀一個 pair 已消化的 slot（另一塊正在被讀）
        const uint8_t slot = s_next_slot;
        if (!wait_slot(slot)) {
            nc_task_beat();
            vTaskDelay(pdMS_TO_TICKS(1));
            continue;
        }

        const int64_t t0 = esp_timer_get_time();
        uint32_t off = 0;
        for (uint32_t i = 0; i < s_set.naprog; i++) {
            const uint32_t nv = s_set.nv[i];
            cached_vals(i, s_step, s_pool[slot] + off, nv);
            off += nv;
        }
        const int64_t t1 = esp_timer_get_time();
        nc_pipe_stats_effect((uint32_t)(t1 - t0));
        s_step++;

        if (xSemaphoreTake(s_mtx, portMAX_DELAY) == pdTRUE) {
            uint32_t o = 0;
            s_pub_frame.seq = ++s_seq;
            s_pub_frame.plan_gen = s_gen;
            s_pub_frame.t_pub_us = (uint32_t)t1;
            if (s_set.naprog > s_frame_cap) {
                uint32_t *nv = (uint32_t *)heap_caps_malloc(
                    (size_t)s_set.naprog * sizeof(uint32_t),
                    MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
                uint16_t **vv = (uint16_t **)heap_caps_malloc(
                    (size_t)s_set.naprog * sizeof(uint16_t *),
                    MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
                uint32_t *off = (uint32_t *)heap_caps_malloc(
                    (size_t)s_set.naprog * sizeof(uint32_t),
                    MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
                uint16_t **view = (uint16_t **)heap_caps_malloc(
                    (size_t)s_set.naprog * sizeof(uint16_t *),
                    MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
                if (nv != NULL && vv != NULL && off != NULL && view != NULL) {
                    heap_caps_free(s_frame_nv);
                    heap_caps_free(s_frame_vals);
                    heap_caps_free(s_off);
                    heap_caps_free(s_view);
                    s_frame_nv = nv;
                    s_frame_vals = vv;
                    s_off = off;
                    s_view = view;
                    s_frame_cap = s_set.naprog;
                } else {
                    heap_caps_free(nv);
                    heap_caps_free(vv);
                    heap_caps_free(off);
                    heap_caps_free(view);
                }
            }
            s_pub_frame.naprog = s_set.naprog;
            s_pub_frame.nv = s_frame_nv;
            s_pub_frame.vals = s_frame_vals;
            for (uint32_t i = 0; i < s_set.naprog && i < s_frame_cap; i++) {
                s_frame_nv[i] = s_set.nv[i];
                s_frame_vals[i] = s_pool[slot] + o;
                s_off[i] = o;
                o += s_set.nv[i];
            }
            s_slot_seq[slot] = s_pub_frame.seq;
            s_slot_plan[slot] = s_gen;
            s_slot_tpub[slot] = (uint32_t)t1;
            s_slot_naprog[slot] = s_set.naprog;
            s_next_slot = (uint8_t)(slot ^ 1u);
            xSemaphoreGive(s_mtx);
        }
        nc_task_beat();
        // 自己數一步（每個成功 publish 的視覺幀）；鏡像會喺到 total 時自己 advance
        // 去 cached next token，然後等 manager 真正追上（見上面 gate）。
        {
            const uint32_t step_ev = nc_mode_mirror_step(&s_mode_mirror, 1u);
            if ((step_ev & (NC_MODE_MIRROR_EV_ADVANCE | NC_MODE_MIRROR_EV_END)) != 0u) {
                ESP_LOGD(TAG, "mode self-step ev=0x%02x → token=%u mode=0x%04x step=%u/%u",
                         (unsigned)step_ev, (unsigned)s_mode_mirror.token,
                         (unsigned)s_mode_mirror.mode, (unsigned)s_mode_mirror.step,
                         (unsigned)s_mode_mirror.steps_total);
            }
        }
        if (nc_pipe_stats_burn_active()) {
            taskYIELD();
        } else if (!wait_slot(0) && !wait_slot(1)) {
            // 兩格都未消化 → 等 pair ack（緩衝驅動；冇 fps、冇 period）
            (void)ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(50));
        } else {
            taskYIELD();                  // 有空間：即刻再產下一格
        }
    }
    pools_free();
    waves_free();
}

static const nc_task_loop_t s_loops[] = {
    {
        .name = "effect",
        .fn = effect_loop,
        // 4 KB：effect loop 本身＋（有 .nce 時）ncm tick hook → WAMR。
        // 2026-11-30 真機量：8192 stack 下 hwm=5,400（hwm = 剩餘 free）→ peak 2,792 B；
        // 4 KB 仍有 ~1.3 KB 餘裕，唔需要長期霸 8 KB。舊 ncm loop 的 8 KB 係
        // tick + native（print/gpio）的預算；effect 插件多數純 wasm，manifest
        // 亦宣告 stack=4096。若將來有 native-heavy 模組，先量 hwm 再調。
        .stack = 4096,
        .prio = NC_PRIO_OTHERS_MAX - 1,
        // 核心交任務管理器：NORMAL task 由 tasks.json affinity 決定；
        // 冇 config 條目 = (0,0) = 唔跑（同 append_missing_to_cfg 的模板一致）。
        .core = NC_TASK_CORE_ANY,
        .layer = 5,
        .period_ms = 0,
    },
};

static const nc_task_t s_task = {
    .name = "pixel_effect_task",      // 2026-11-25 正名（tasks.json 舊名 effect 由 alias 讀）
    .is_task = true,
    .kind = NC_TASK_NORMAL,
    .level = 4,
    .order = 22,
    .on_start = NULL,
    .on_stop = NULL,
    .loops = s_loops,
    .nloops = 1,
};

NC_TASK_AUTO_REG(pixel_effect_task, &s_task);

#endif  // CONFIG_NETCORE_CONTENT
