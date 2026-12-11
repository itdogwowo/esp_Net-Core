// nc_px_content.c — 模式／內容生命週期（效果層）。
//
// 語義照抄 2026-12-08 喺 pixel_paint_task 調好的版本（copy-move，唔重寫行為）：
//   · registry list 次序／單一 mode 佇列（mp `_apply_target` 語義）
//   · play_loop／play_count／play_interval／maxF（步數＝視覺幀）
//   · on_end：loop（預設）／next／stop（凍結最後一格、唔熄燈）
//   · 圈尾保持：registry.json 的 `hold_ms`（預設 0＝即轉；計時卡到 00:00／bar 0 就轉場）
//   · 步數 × frame_interval_ms = 時間（唔用 wall clock）
//
// 跨任務只用手勢旗標：apply request（content→paint）、apply done／step done／
// paint ready（paint→content）。狀態本體淨係 content 任務改。
#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "nc_cfg.h"
#include "nc_mode_catalog.h"
#include "nc_px_asset.h"
#include "nc_px_content.h"
#include "nc_px_layer.h"
#include "nc_px_layer_scan.h"
#include "nc_px_paint_hook.h"

static const char *TAG = "px_content";

// 圈尾保持：`/pixel/registry.json` 的 `hold_ms` 統一設定（預設 0＝一到 0 即轉場）。
// 2026-12-09 用家：600 ms 係理解錯要求；亦唔需要逐個 mode 動態改。
#define Q_APPEARS_MAX    32u

typedef struct {
    bool     ready;           // paint 已套用 mode（layout 建好）
    bool     paint_ready;     // ring／canvas 就緒
    bool     fallback;
    uint8_t  play_state;      // NC_CONTENT_*
    bool     holding;         // 圈尾保持
    uint32_t hold_start_ms;
    bool     end_done;        // 今圈「到 0」已經處理過（防止 apply 完成前每 tick 再推進佇列）
    uint16_t end_hold_ms;     // registry.json 的 hold_ms（0=即轉；統一設定，唔逐個 mode）
    uint16_t cur_id;          // paint 表 raw id；0=未播／熄燈
    uint32_t cur_start_ms;
    uint32_t steps_played;
    uint32_t steps_total;
    uint16_t frame_ms;
    uint32_t mode_frames;
    bool     auto_play;
    uint8_t  on_end;
    uint8_t  white;           // 目前 mode 的 white_mix（0..100）
    char     dir[64];

    // 播放佇列
    bool     q_registry;
    uint16_t q_single_id;
    uint32_t q_pass;
    uint32_t q_idx;
    uint32_t q_cur_slot;
    uint32_t q_repeat;
    struct { uint16_t id; uint16_t n; } appear[Q_APPEARS_MAX];
    uint8_t  nappear;
} content_t;

static content_t s_c;

// ── 跨任務旗標（單字／bool，volatile）────────────────────────────
static const nc_px_mode_t *volatile s_apply_req;   // content→paint：要套用的 mode
static const nc_px_mode_t *volatile s_applying;    // 套用中的 mode（apply_done 用）
static volatile uint16_t s_pending_mode = 0xFFFF;  // 排隊中的 mode（raw id）
static volatile uint32_t s_pending_start_ms;       // 幾時可以套（0x3105 start_delay_ms）
static volatile bool     s_pending_stop;
static volatile uint8_t  s_pending_stop_action;
static volatile bool     s_reload_req;

// ── 工具 ───────────────────────────────────────────────────────
static const nc_px_mode_t *mode_find_by_id(uint16_t id)
{
    const nc_px_mode_tbl_t *tbl = nc_px_mode_table();
    if (tbl == NULL) {
        return NULL;
    }
    for (uint32_t i = 0; i < tbl->n; i++) {
        if (tbl->item[i].id == id) {
            return &tbl->item[i];
        }
    }
    return NULL;
}

static void mode_request(uint16_t id, uint32_t delay_ms)
{
    // 先寫 start_ms，最後才寫 s_pending_mode：paint 見到 pending 時 start 一定已好。
    s_pending_start_ms = (uint32_t)(esp_timer_get_time() / 1000) + delay_ms;
    s_pending_mode = id;
}

// 目前播放中的 mode 已變：0x3103／UI 綠點／計時卡都讀呢個。
static void note_mode(const nc_px_mode_t *mode)
{
    s_c.cur_id = (mode != NULL) ? mode->id : 0;
    s_c.cur_start_ms = (uint32_t)(esp_timer_get_time() / 1000);
}

// ── 佇列（mp 語義）────────────────────────────────────────────
static uint32_t q_len(void)
{
    const nc_px_show_t *reg = nc_px_show();
    if (s_c.q_registry) {
        return (reg != NULL) ? reg->nlist : 0u;
    }
    return (s_c.q_single_id != 0) ? 1u : 0u;
}

static const nc_px_mode_t *q_mode_at(uint32_t i)
{
    if (s_c.q_registry) {
        const nc_px_show_t *reg = nc_px_show();
        if (reg == NULL || i >= reg->nlist) {
            return NULL;
        }
        return nc_px_mode_find_id(reg->list_ids[i]);
    }
    return mode_find_by_id(s_c.q_single_id);
}

static uint32_t q_appear_get(uint16_t id)
{
    for (uint32_t i = 0; i < s_c.nappear; i++) {
        if (s_c.appear[i].id == id) {
            return s_c.appear[i].n;
        }
    }
    return 0;
}

static void q_appear_bump(uint16_t id)
{
    for (uint32_t i = 0; i < s_c.nappear; i++) {
        if (s_c.appear[i].id == id) {
            s_c.appear[i].n++;
            return;
        }
    }
    if (s_c.nappear < Q_APPEARS_MAX) {
        s_c.appear[s_c.nappear].id = id;
        s_c.appear[s_c.nappear].n = 1;
        s_c.nappear++;
    }
}

static bool q_should(const nc_px_mode_t *m, uint32_t pass)
{
    if (m == NULL) {
        return false;
    }
    if (m->play_loop == 0) {
        return false;
    }
    const uint32_t iv = (uint32_t)m->play_interval + 1u;
    if (iv != 0u && ((pass - 1u) % iv) != 0u) {
        return false;
    }
    if (m->play_loop > 0 && q_appear_get(m->id) >= (uint32_t)m->play_loop) {
        return false;
    }
    return true;
}

static const nc_px_mode_t *q_scan(bool mutate, uint32_t *slot_out)
{
    const uint32_t n = q_len();
    if (n == 0) {
        return NULL;
    }
    uint32_t idx = s_c.q_idx;
    uint32_t pass = s_c.q_pass;
    for (uint32_t k = 0; k < n; k++) {
        const uint32_t slot = idx;
        idx = slot + 1u;
        if (idx >= n) {
            idx = 0;
            pass++;
        }
        const nc_px_mode_t *m = q_mode_at(slot);
        if (!q_should(m, pass)) {
            continue;
        }
        if (mutate) {
            s_c.q_idx = idx;
            s_c.q_pass = pass;
            s_c.q_cur_slot = slot;
            q_appear_bump(m->id);
        } else if (slot_out != NULL) {
            *slot_out = slot;
        }
        return m;
    }
    return NULL;
}

static void play_start_single(const nc_px_mode_t *mode)
{
    s_c.q_registry = false;
    s_c.q_single_id = (mode != NULL) ? mode->id : 0;
    s_c.q_pass = 1;
    s_c.q_idx = 0;
    s_c.q_cur_slot = 0;
    s_c.q_repeat = 1;
    s_c.nappear = 0;
    if (mode != NULL) {
        q_appear_bump(mode->id);
    }
}

static void play_start_registry(const nc_px_mode_t *start)
{
    const nc_px_show_t *reg = nc_px_show();
    if (reg == NULL || reg->nlist == 0) {
        play_start_single(start);
        return;
    }
    s_c.q_registry = true;
    s_c.q_single_id = 0;
    s_c.q_pass = 1;
    s_c.q_repeat = 1;
    s_c.nappear = 0;
    uint32_t slot = 0;
    bool found = (start == NULL);
    if (start != NULL) {
        for (uint32_t i = 0; i < reg->nlist; i++) {
            if (reg->list_ids[i] == start->name_id) {
                slot = i;
                found = true;
                break;
            }
        }
    }
    if (!found) {
        play_start_single(start);
        return;
    }
    if (start != NULL) {
        q_appear_bump(start->id);
    }
    s_c.q_cur_slot = slot;
    s_c.q_idx = slot + 1u;
    if (s_c.q_idx >= reg->nlist) {
        s_c.q_idx = 0;
        s_c.q_pass++;
    }
}

// ── 計時（步數 → 時間）──────────────────────────────────────────
static void refresh_timing(const nc_px_mode_t *mode)
{
    s_c.steps_played = 0;
    s_c.steps_total = nc_px_mode_steps(mode);
    s_c.q_repeat = 1;
    s_c.mode_frames = 0;
    s_c.play_state = NC_CONTENT_PLAYING;
    s_c.holding = false;
    s_c.end_done = false;
    const nc_system_cfg_t *sys = nc_cfg_system();
    s_c.frame_ms = ((sys != NULL) && (sys->frame_interval_ms > 0))
                       ? sys->frame_interval_ms : 20u;
    ESP_LOGI(TAG, "mode 步數：total=%u 步 × %u ms = %u ms（maxF=%u）",
             (unsigned)s_c.steps_total, (unsigned)s_c.frame_ms,
             (unsigned)((uint64_t)s_c.steps_total * s_c.frame_ms),
             (unsigned)((mode != NULL) ? mode->maxF : 0u));
}

// 重播目前 mode：步數歸零＋效果相位重啟（paint 負責 bump plan gen）。
static void restart_current(const nc_px_mode_t *mode)
{
    s_c.steps_played = 0;
    s_c.mode_frames = 0;
    s_c.play_state = NC_CONTENT_PLAYING;
    s_c.holding = false;
    s_c.end_done = false;
    nc_px_paint_restart_plan();
    ESP_LOGI(TAG, "重播 mode：%s（第 %u 次、pass %u%s）",
             (mode != NULL) ? nc_px_name_dict_global_str(mode->name_id) : "?",
             (unsigned)s_c.q_repeat, (unsigned)s_c.q_pass,
             ((mode != NULL) && mode->play_count < 0) ? "、無限連播" : "");
}

static void stop_playback(const char *why)
{
    // 「停」＝真停、唔熄燈：凍結最後一格、保留 mode／步數（狀態可查／可再 set）。
    s_c.q_registry = false;
    s_c.q_single_id = 0;
    s_c.q_repeat = 1;
    s_c.mode_frames = 0;
    s_c.play_state = NC_CONTENT_STOPPED;
    s_c.holding = false;
    ESP_LOGI(TAG, "播放結束（%s）→ 停（保持最後一格、mode %u 狀態保留）",
             why, (unsigned)s_c.cur_id);
}

// NEXT：由「單一 mode 佇列」轉返 registry 次序，由目前 mode 之後開始。
static void play_promote_after(const nc_px_mode_t *cur)
{
    const nc_px_show_t *reg = nc_px_show();
    if (reg == NULL || reg->nlist == 0) {
        return;
    }
    uint32_t slot = 0;
    bool found = false;
    for (uint32_t i = 0; i < reg->nlist; i++) {
        if (cur != NULL && reg->list_ids[i] == cur->name_id) {
            slot = i;
            found = true;
            break;
        }
    }
    s_c.q_registry = true;
    s_c.q_single_id = 0;
    s_c.q_pass = 1;
    s_c.nappear = 0;
    s_c.q_cur_slot = slot;
    s_c.q_idx = found ? (slot + 1u) : 0u;
    if (s_c.q_idx >= reg->nlist) {
        s_c.q_idx = 0;
        s_c.q_pass++;
    }
    if (cur != NULL) {
        q_appear_bump(cur->id);
    }
    ESP_LOGI(TAG, "on_end=next：由 %s 之後接返 registry 次序（slot %u、pass %u）",
             (cur != NULL) ? nc_px_name_dict_global_str(cur->name_id) : "?",
             (unsigned)s_c.q_cur_slot, (unsigned)s_c.q_pass);
}

// 一個 mode 播完（steps 到 steps_total）：按 **registry.json 的 `hold_ms`**（全局設定，
// 預設 0 = 即轉）決定凍結最後一格幾耐，然後才按 play_count／on_end 決定。
// 2026-12-09 用家：600 ms 係理解錯要求（真正要修嘅係進度條節奏同轉場停頓），
// 而且唔需要逐個 mode 動態設定——統一喺 registry 改，0xF06F reload 即生效。
static void handle_mode_end(void)
{
    const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
    const nc_px_mode_t *cur = mode_find_by_id(s_c.cur_id);
    const uint32_t hold = s_c.end_hold_ms;
    if (hold > 0) {
        if (!s_c.holding) {
            s_c.holding = true;
            s_c.hold_start_ms = now_ms;
            ESP_LOGI(TAG, "播放完一圈：保持 00:00／bar 0 %u ms 先再處理", (unsigned)hold);
            return;
        }
        if ((uint32_t)(now_ms - s_c.hold_start_ms) < hold) {
            return;
        }
    }
    // 到 0 只處理一次：換場要等 paint apply 完（refresh_timing 會清 end_done）。
    // 舊版靠 600 ms hold 遮住「apply 完成前每 tick 再入嚟」——hold 一改 0，
    // 每個 tick 都會再推進佇列（實測同一毫秒連出兩條 auto_play，然後重播舊 mode）。
    s_c.end_done = true;
    s_c.holding = false;
    const int16_t pc = (cur != NULL) ? cur->play_count : 1;
    if (cur != NULL && (pc < 0 || s_c.q_repeat < (uint32_t)pc)) {
        s_c.q_repeat++;
        restart_current(cur);
        return;
    }
    if (!s_c.q_registry && s_c.on_end == NC_PX_ON_END_STOP) {
        stop_playback("on_end=stop");
        return;
    }
    if (!s_c.q_registry && s_c.on_end == NC_PX_ON_END_NEXT) {
        play_promote_after(cur);
    }
    const nc_px_mode_t *next = q_scan(true, NULL);
    if (next == NULL) {
        if (s_c.on_end == NC_PX_ON_END_STOP) {
            stop_playback("on_end=stop（冇下一個）");
            return;
        }
        ESP_LOGD(TAG, "auto_play：今個循環冇 mode 啱播 → 原地重播");
        if (cur != NULL) {
            s_c.q_repeat = 1;
            restart_current(cur);
        }
        return;
    }
    if (cur != NULL && next->id == cur->id) {
        // 下一個就係同一隻（單一佇列 LOOP／list 連續重複）→ 只歸零重播。
        s_c.q_repeat = 1;
        restart_current(next);
        return;
    }
    // 換場：佇列已經由 q_scan(true) 推進；交 apply request 俾 paint 建 layout，
    // 成功之後 apply_done() 會重置計時（唔喺呢度改佇列，否則次序會走樣）。
    s_c.q_repeat = 1;
    s_applying = next;
    s_apply_req = next;
    ESP_LOGI(TAG, "auto_play：%s → %s（pass %u、slot %u、loop=%d count=%d int=%u）",
             nc_px_name_dict_global_str(cur != NULL ? cur->name_id : 0),
             nc_px_name_dict_global_str(next->name_id),
             (unsigned)s_c.q_pass, (unsigned)s_c.q_cur_slot,
             (int)next->play_loop, (int)next->play_count, (unsigned)next->play_interval);
}

// ── 目錄 feed（掃描完由 paint 叫）────────────────────────────────
static void modecat_feed_local(void)
{
    static nc_mode_ent_t list[NC_MODE_CAT_MAX];
    const nc_px_mode_tbl_t *tbl = nc_px_mode_table();
    uint32_t n = 0;
    if (tbl != NULL) {
        for (uint32_t i = 0; i < tbl->n && n < NC_MODE_CAT_MAX; i++) {
            list[n].id = (uint16_t)(0x0100u | (tbl->item[i].id & 0xFFu));
            list[n].maxF = tbl->item[i].maxF;
            list[n].steps = nc_px_mode_steps(&tbl->item[i]);
            snprintf(list[n].name, sizeof(list[n].name), "%s",
                     tbl->item[i].name ? tbl->item[i].name : "");
            n++;
        }
    }
    (void)nc_mode_catalog_set_local(list, n);
    ESP_LOGI(TAG, "模式目錄 ← local：%u 筆", (unsigned)n);
}

static void refresh_registry(void)
{
    const nc_px_show_t *reg = nc_px_show();
    s_c.auto_play = (reg != NULL) ? reg->auto_play : false;
    s_c.on_end = (reg != NULL && reg->on_end >= 0)
                     ? (uint8_t)reg->on_end : (uint8_t)NC_PX_ON_END_LOOP;
    // 圈尾保持：registry.json 統一設定（預設 0＝一到 0 即轉場）。
    s_c.end_hold_ms = (reg != NULL) ? reg->hold_ms : 0u;
}

// ── 生命週期 ───────────────────────────────────────────────────
esp_err_t nc_content_boot_after_scan(const char *dir)
{
    if (dir != NULL) {
        snprintf(s_c.dir, sizeof(s_c.dir), "%s", dir);
    }
    modecat_feed_local();
    refresh_registry();
    return ESP_OK;
}

esp_err_t nc_content_start_mode(const nc_px_mode_t *mode, bool registry)
{
    if (mode == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (registry) {
        play_start_registry(mode);
    } else {
        play_start_single(mode);
    }
    s_applying = mode;
    s_apply_req = mode;
    return ESP_OK;
}

// 顯示屏專用假播放：paint 未 ready（例如只做顯示、冇真正輸出位置）時，
// 仍然按 mode 的步數推進，令 control panel 的「模式＋剩餘時間」有實際進度。
// 不會寫任何 pixel 環／輸出；真 paint ready 後會自動走正常路徑。
static bool     s_fake_play;
static uint32_t s_fake_next_ms;
static uint32_t s_fake_start_ms;

void nc_content_tick(void)
{
    if (!s_c.paint_ready) {
        const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000u);
        if (s_pending_mode != 0xFFFF) {
            const uint16_t pending = s_pending_mode;
            if ((int32_t)(now_ms - s_pending_start_ms) >= 0) {
                s_pending_mode = 0xFFFF;
                const nc_px_mode_t *next = mode_find_by_id(pending);
                if (next != NULL) {
                    const nc_mode_ent_t *ce =
                        nc_mode_catalog_find((uint16_t)(0x0100u | (next->id & 0xFFu)));
                    s_c.cur_id = next->id;
                    s_c.steps_total = (ce != NULL && ce->steps > 0)
                                          ? ce->steps : nc_px_mode_steps(next);
                    s_c.steps_played = 0;
                    s_c.play_state = NC_CONTENT_PLAYING;
                    s_c.ready = true;
                    s_c.fallback = false;
                    s_fake_play = true;
                    s_fake_next_ms = now_ms;
                    s_fake_start_ms = now_ms;
                    if (s_c.frame_ms == 0) {
                        s_c.frame_ms = 20;       // 顯示層預設節拍
                    }
                    ESP_LOGI(TAG, "假播放：mode=%s（%u 步；paint 未 ready，只供顯示；step_ms=%u）",
                             next->name ? next->name : "?",
                             (unsigned)s_c.steps_total,
                             (unsigned)nc_content_interval_ms());
                }
            }
        }
        if (s_fake_play && s_c.steps_total > 0) {
            const uint16_t fms = nc_content_interval_ms();
            const uint32_t step_ms = (fms > 0) ? fms : 20u;
            // 用 wall clock 直接算步數，不用累加：無論 effect loop 幾時叫，
            // 步數都同真實時間一致（之前用 while 累加會受 tick 頻率影響）。
            const uint32_t elapsed_ms = now_ms - s_fake_start_ms;
            s_c.steps_played = (elapsed_ms / step_ms) % s_c.steps_total;
            s_fake_next_ms = now_ms;
        }
        return;
    }
    // 0x3106：暫停／熄燈
    if (s_pending_stop) {
        s_pending_stop = false;
        s_pending_mode = 0xFFFF;
        if (s_pending_stop_action == 1u) {
            s_c.play_state = NC_CONTENT_STOPPED;
            s_c.cur_id = 0;
            s_c.steps_played = 0;
            s_c.steps_total = 0;
            s_c.end_done = false;
            s_c.holding = false;
            nc_px_paint_fallback("MODE_STOP action=1（熄燈）");
        } else if (s_c.ready && !s_c.fallback) {
            s_c.play_state = NC_CONTENT_PAUSED;
            ESP_LOGI(TAG, "MODE_STOP action=0 → 暫停（保持最後一格、mode %u）",
                     (unsigned)s_c.cur_id);
        }
    }
    // 0xF06D／0x3105 排隊：等到 start_delay 到期才交 apply
    const uint16_t pending = s_pending_mode;
    if (pending != 0xFFFF) {
        const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
        if ((int32_t)(now_ms - s_pending_start_ms) >= 0) {
            s_pending_mode = 0xFFFF;
            const nc_px_mode_t *next = mode_find_by_id(pending);
            if (next != NULL) {
                play_start_single(next);    // 手動選 mode＝單一佇列（mp _apply_target）
                s_applying = next;
                s_apply_req = next;
            }
        }
    }
    // 圈尾保持 → 換場／重播
    if (s_c.ready && !s_c.fallback && s_c.play_state == NC_CONTENT_PLAYING &&
        s_c.steps_total > 0 && s_c.steps_played >= s_c.steps_total &&
        !s_c.end_done) {
        handle_mode_end();
    }
}

// ── paint ↔ content ────────────────────────────────────────────
const nc_px_mode_t *nc_content_take_apply(void)
{
    const nc_px_mode_t *m = s_apply_req;
    if (m != NULL) {
        s_apply_req = NULL;
    }
    return m;
}

void nc_content_apply_done(bool ok)
{
    if (!ok) {
        s_c.ready = false;
        s_c.fallback = true;
        s_c.play_state = NC_CONTENT_STOPPED;
        s_c.steps_played = 0;
        s_c.steps_total = 0;
        s_c.end_done = false;
        s_c.cur_id = 0;
        s_c.holding = false;
        s_applying = NULL;
        return;
    }
    const nc_px_mode_t *m = s_applying;
    s_applying = NULL;
    s_c.ready = true;
    s_c.fallback = false;
    s_c.white = (m != NULL && m->white <= 100) ? m->white : 0;
    note_mode(m);
    refresh_timing(m);
}

void nc_content_step_done(void)
{
    if (!s_c.ready || s_c.fallback) {
        return;
    }
    // paint 未 ready 時，進度由「假播放」用 wall clock 計；paint 的 fallback
    // frame 仍然會叫 step_done，如果兩邊都加就會 2 倍速（320 步 3.2s）。
    // 真 paint ready 後才由 paint 做唯一 step 來源。
    if (!s_c.paint_ready) {
        return;
    }
    if (s_c.play_state != NC_CONTENT_PLAYING || s_c.holding) {
        return;
    }
    s_c.steps_played++;
    s_c.mode_frames++;
}

void nc_content_note_paint_ready(bool ready)
{
    s_c.paint_ready = ready;
}

bool nc_content_paint_ready(void)
{
    return s_c.paint_ready;
}

static int s_reload_err;
void nc_content_note_reload_err(int err) { s_reload_err = err; }
int  nc_content_reload_err(void) { return s_reload_err; }

void nc_content_note_fallback(void)
{
    s_c.ready = false;
    s_c.fallback = true;
    s_c.cur_id = 0;
    s_c.steps_played = 0;
    s_c.steps_total = 0;
    s_c.end_done = false;
    s_c.holding = false;
}

bool nc_content_should_paint(void)
{
    if (!s_c.ready || s_c.fallback) {
        return false;
    }
    if (s_c.play_state != NC_CONTENT_PLAYING || s_c.holding) {
        return false;
    }
    if (s_c.steps_total > 0 && s_c.steps_played >= s_c.steps_total) {
        return false;                  // 圈尾：等 tick 保持／換場
    }
    return true;
}

bool nc_content_hold(void)
{
    return s_c.holding;
}

bool nc_content_playing(void)
{
    return s_c.ready && !s_c.fallback && s_c.play_state == NC_CONTENT_PLAYING &&
           !s_c.holding;
}

const nc_px_mode_t *nc_content_next_preview(void)
{
    const nc_px_mode_t *m = q_scan(false, NULL);
    if (m == NULL || m->id == s_c.cur_id) {
        return NULL;                   // 同一隻（重播）唔使預建
    }
    return m;
}

bool nc_content_take_reload(void)
{
    if (!s_reload_req) {
        return false;
    }
    s_reload_req = false;
    return true;
}

void nc_content_on_scan_done(bool ok)
{
    if (!ok) {
        nc_content_note_fallback();
        return;
    }
    modecat_feed_local();
    refresh_registry();
}

// ── UI／指令入口 ───────────────────────────────────────────────
esp_err_t nc_content_request_mode(uint16_t id, uint16_t delay_ms)
{
    const nc_px_mode_tbl_t *tbl = nc_px_mode_table();
    if (tbl == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    const uint16_t raw = (uint16_t)(id & 0xFFu);
    for (uint32_t i = 0; i < tbl->n; i++) {
        if (tbl->item[i].id == raw || tbl->item[i].id == id) {
            s_pending_stop = false;
            mode_request(raw, delay_ms);
            ESP_LOGI(TAG, "請求 mode=%u（raw %u）delay=%u ms",
                     (unsigned)id, (unsigned)raw, (unsigned)delay_ms);
            return ESP_OK;
        }
    }
    ESP_LOGW(TAG, "請求 mode=%u：表入面冇（現有 %u 個）", (unsigned)id, (unsigned)tbl->n);
    return ESP_ERR_NOT_FOUND;
}

void nc_content_stop(uint8_t action)
{
    s_pending_stop_action = (action == 1) ? 1u : 0u;
    s_pending_stop = true;
}

void nc_content_reload(void)
{
    s_reload_req = true;
}

uint16_t nc_content_current_mode(void)
{
    return (s_c.cur_id != 0) ? (uint16_t)(0x0100u | (s_c.cur_id & 0xFFu)) : 0;
}

uint16_t nc_content_pending_mode(void)
{
    const uint16_t p = s_pending_mode;
    return (p != 0xFFFF) ? (uint16_t)(0x0100u | (p & 0xFFu)) : 0xFFFF;
}

int32_t nc_content_pending_ms(void)
{
    const uint16_t p = s_pending_mode;
    if (p == 0xFFFF) {
        return -1;
    }
    const uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    return (int32_t)(s_pending_start_ms - now);
}

uint32_t nc_content_steps_played(void)
{
    return s_c.steps_played;
}

uint32_t nc_content_steps_total(void)
{
    return s_c.steps_total;
}

uint16_t nc_content_interval_ms(void)
{
    return s_c.frame_ms;
}

uint8_t nc_content_play_state(void)
{
    return s_c.play_state;
}

uint8_t nc_content_on_end(void)
{
    return s_c.on_end;
}

uint8_t nc_content_white(void)
{
    return s_c.white;
}

void nc_content_set_on_end(uint8_t v)
{
    if (v <= 2) {
        s_c.on_end = v;
    }
}
