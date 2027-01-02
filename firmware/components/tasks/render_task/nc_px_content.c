// nc_px_content.c — 模式生命週期（render_task 內；2026-12-16 由效果層搬入）。
//
// 語義照抄 2026-12-08 喺 pixel_paint_task 調好的版本：
//   · registry list 次序／單一 mode 佇列（mp `_apply_target` 語義）
//   · play_loop／play_count／play_interval／maxF（步數＝視覺幀）
//   · on_end：loop（預設）／next／stop（凍結最後一格、唔熄燈）
//   · 圈尾保持：registry.json 的 `hold_ms`（預設 0＝即轉；計時卡到 00:00／bar 0 就轉場）
//   · 步數 × frame_interval_ms = 時間（唔用 wall clock）
//
// 跨任務只用手勢旗標：apply／restart／off request（manager→paint）、
// apply done／paint ready（paint→manager）、observed step（render→manager）。
// 步數權威＝paint 成功 commit 一個視覺幀；render 只由 ring metadata 觀察，唔另計。
//
// 2027-01-02：mode JSON media tracks 的控制權搬去 player_task（player_mode_loop）。
// 呢度唔再 call player／audio API，只喺 publish_schedule() 發佈 nc_mode_media_state
//（token／mode／step／play_state／video／audio tracks）；player 自己訂閱再控制。
// prepare barrier（同日）：apply／restart 成功後有 video／audio track 時用既有
// PAUSED state ＋ prep gate（prep_id／valid=0）等 player ack（首幀 decoded／
// audio armed）＋paint prebuf 才 release 時間軸；唔新增 playback state。
// timeout／fail closed。
#include "sdkconfig.h"

#if CONFIG_NETCORE_CONTENT

#include <stdio.h>
#include <string.h>

#include "esp_err.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "nc_cfg.h"
#include "nc_mode_catalog.h"
#include "nc_pixel_core.h"
#include "nc_px_asset.h"
#include "nc_px_content.h"
#include "nc_px_layer.h"
#include "nc_px_layer_scan.h"
#include "nc_mode_media_prep.h"
#include "nc_mode_media_state.h"
#include "nc_mode_state.h"

static const char *TAG = "px_content";

// 2027-01-02 prepare barrier：player_task 有 build 時才要求 video／audio 預備。
// weak：pixel-only build（Matrix）冇 player_task → NULL，唔會死等。
extern bool nc_player_mode_available(void) __attribute__((weak));

#define NC_MEDIA_PREP_TIMEOUT_MS 3000u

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
    uint16_t epoch;           // paint plan_gen（ring header gen）；分清同 mode 重播
    uint32_t token;           // playback instance token（subscriber 用；每次成功 apply/restart +1）
    uint32_t mode_frames;
    bool     auto_play;
    uint8_t  on_end;
    uint8_t  white;           // 目前 mode 的 white_mix（0..100）
    char     dir[64];

    // media prepare barrier（2027-01-02）：worker 未全部 ack OK 之前時間軸唔起步。
    bool     preparing;
    uint32_t prep_id;
    uint32_t prep_start_ms;
    uint8_t  prep_need;       // NC_MODE_PREP_*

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

static uint8_t media_need_mask(const nc_px_mode_t *m)
{
    uint8_t mask = 0;
    if (m != NULL) {
        if (m->nvideo_tracks > 0) {
            mask |= NC_MODE_PREP_VIDEO;
        }
        if (m->naudio_tracks > 0) {
            mask |= NC_MODE_PREP_AUDIO;
        }
    }
    return mask;
}

// ── 跨任務旗標（單字／bool，volatile）────────────────────────────
static const nc_px_mode_t *volatile s_apply_req;   // content→paint：要套用的 mode
static const nc_px_mode_t *volatile s_applying;    // 套用中的 mode（apply_done 用）
static volatile uint8_t  s_apply_kind;             // nc_content_req_kind_t
static volatile bool     s_applying_restart;       // 呢次 apply_done 係重播
static volatile uint16_t s_pending_mode = 0xFFFF;  // 排隊中的 mode（raw id）
static volatile uint32_t s_pending_start_ms;       // 幾時可以套（0x3105 start_delay_ms）
static volatile bool     s_pending_stop;
static volatile uint8_t  s_pending_stop_action;
static volatile bool     s_reload_req;

static uint16_t mode_proto_tag(uint16_t raw_id)
{
    return (raw_id != 0) ? (uint16_t)(0x0100u | (raw_id & 0xFFu)) : 0u;
}

// Manager→paint request：先寫 mode／restart flag，最後才寫 kind（publish flag）。
static void request_mode(const nc_px_mode_t *mode, nc_content_req_kind_t kind)
{
    s_applying = mode;
    s_applying_restart = (kind == NC_CONTENT_REQ_RESTART);
    s_apply_req = mode;
    s_apply_kind = (uint8_t)kind;
}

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

// ── next preview（唔改 queue；subscriber schedule 用）────────────
// 同 handle_mode_end 的 play_count／on_end／q_scan 規則對齊，但用副本運算，
// 唔改 q_idx／q_pass／appear。Subscriber 自己 advance 時靠呢個 next token/mode。
typedef struct {
    bool     registry;
    uint16_t single_id;
    uint32_t pass;
    uint32_t idx;
    uint32_t cur_slot;
    struct { uint16_t id; uint16_t n; } appear[Q_APPEARS_MAX];
    uint8_t  nappear;
} qview_t;

static uint32_t qview_len(const qview_t *v)
{
    const nc_px_show_t *reg = nc_px_show();
    if (v->registry) {
        return (reg != NULL) ? reg->nlist : 0u;
    }
    return (v->single_id != 0) ? 1u : 0u;
}

static const nc_px_mode_t *qview_mode_at(const qview_t *v, uint32_t i)
{
    if (v->registry) {
        const nc_px_show_t *reg = nc_px_show();
        if (reg == NULL || i >= reg->nlist) {
            return NULL;
        }
        return nc_px_mode_find_id(reg->list_ids[i]);
    }
    return mode_find_by_id(v->single_id);
}

static uint32_t qview_appear_get(const qview_t *v, uint16_t id)
{
    for (uint32_t i = 0; i < v->nappear; i++) {
        if (v->appear[i].id == id) {
            return v->appear[i].n;
        }
    }
    return 0;
}

static void qview_appear_bump(qview_t *v, uint16_t id)
{
    for (uint32_t i = 0; i < v->nappear; i++) {
        if (v->appear[i].id == id) {
            v->appear[i].n++;
            return;
        }
    }
    if (v->nappear < Q_APPEARS_MAX) {
        v->appear[v->nappear].id = id;
        v->appear[v->nappear].n = 1;
        v->nappear++;
    }
}

static bool qview_should(const qview_t *v, const nc_px_mode_t *m, uint32_t pass)
{
    if (m == NULL || m->play_loop == 0) {
        return false;
    }
    const uint32_t iv = (uint32_t)m->play_interval + 1u;
    if (iv != 0u && ((pass - 1u) % iv) != 0u) {
        return false;
    }
    if (m->play_loop > 0 && qview_appear_get(v, m->id) >= (uint32_t)m->play_loop) {
        return false;
    }
    return true;
}

static const nc_px_mode_t *qview_scan(const qview_t *v)
{
    const uint32_t n = qview_len(v);
    if (n == 0) {
        return NULL;
    }
    uint32_t idx = v->idx;
    uint32_t pass = v->pass;
    for (uint32_t k = 0; k < n; k++) {
        const uint32_t slot = idx;
        idx = slot + 1u;
        if (idx >= n) {
            idx = 0;
            pass++;
        }
        const nc_px_mode_t *m = qview_mode_at(v, slot);
        if (qview_should(v, m, pass)) {
            return m;
        }
    }
    return NULL;
}

static void qview_promote_after(qview_t *v, const nc_px_mode_t *cur)
{
    const nc_px_show_t *reg = nc_px_show();
    if (reg == NULL || reg->nlist == 0) {
        return;
    }
    uint32_t slot = 0;
    bool found = false;
    if (cur != NULL) {
        for (uint32_t i = 0; i < reg->nlist; i++) {
            if (reg->list_ids[i] == cur->name_id) {
                slot = i;
                found = true;
                break;
            }
        }
    }
    v->registry = true;
    v->single_id = 0;
    v->pass = 1;
    v->nappear = 0;
    v->cur_slot = slot;
    v->idx = found ? (slot + 1u) : 0u;
    if (v->idx >= reg->nlist) {
        v->idx = 0;
        v->pass++;
    }
    if (cur != NULL) {
        qview_appear_bump(v, cur->id);
    }
}

static const nc_px_mode_t *peek_next_mode(const nc_px_mode_t *cur, bool *replay)
{
    if (replay != NULL) {
        *replay = false;
    }
    if (!s_c.ready || s_c.fallback || s_c.cur_id == 0 || cur == NULL) {
        return NULL;
    }
    const int16_t pc = cur->play_count;
    if (pc < 0 || s_c.q_repeat < (uint32_t)pc) {
        if (replay != NULL) {
            *replay = true;
        }
        return cur;
    }
    if (!s_c.q_registry && s_c.on_end == NC_PX_ON_END_STOP) {
        return NULL;
    }
    qview_t v;
    memset(&v, 0, sizeof v);
    v.registry = s_c.q_registry;
    v.single_id = s_c.q_single_id;
    v.pass = s_c.q_pass;
    v.idx = s_c.q_idx;
    v.cur_slot = s_c.q_cur_slot;
    v.nappear = s_c.nappear;
    memcpy(v.appear, s_c.appear, sizeof v.appear);
    if (!s_c.q_registry && s_c.on_end == NC_PX_ON_END_NEXT) {
        qview_promote_after(&v, cur);
    }
    const nc_px_mode_t *next = qview_scan(&v);
    if (next == NULL) {
        if (s_c.on_end == NC_PX_ON_END_STOP) {
            return NULL;
        }
        if (replay != NULL) {
            *replay = true;
        }
        return cur;
    }
    if (next->id == cur->id && replay != NULL) {
        *replay = true;
    }
    return next;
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
static void refresh_timing(const nc_px_mode_t *mode, uint32_t steps_total, bool reset_repeat)
{
    s_c.steps_played = 0;
    s_c.steps_total = steps_total;
    if (reset_repeat) {
        s_c.q_repeat = 1;
    }
    s_c.mode_frames = 0;
    s_c.play_state = NC_CONTENT_PLAYING;
    s_c.holding = false;
    s_c.end_done = false;
    const nc_system_cfg_t *sys = nc_cfg_system();
    s_c.frame_ms = ((sys != NULL) && (sys->frame_interval_ms > 0))
                       ? sys->frame_interval_ms : 20u;
    ESP_LOGD(TAG, "mode 步數：total=%u 步 × %u ms = %u ms（maxF=%u）",
             (unsigned)s_c.steps_total, (unsigned)s_c.frame_ms,
             (unsigned)((uint64_t)s_c.steps_total * s_c.frame_ms),
             (unsigned)((mode != NULL) ? mode->maxF : 0u));
}

// 重播目前 mode：交 restart request 俾 paint（bump plan gen、步數歸零）；manager
// 等 apply_done 收到新 epoch 才 reset observed step／play_state。
static void restart_current(const nc_px_mode_t *mode)
{
    request_mode(mode, NC_CONTENT_REQ_RESTART);
    ESP_LOGD(TAG, "重播 mode：%s（第 %u 次、pass %u%s）",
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
    s_c.preparing = false;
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
    request_mode(next, NC_CONTENT_REQ_APPLY);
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

// 發佈 subscriber 用的唯讀 schedule（current/next + token + steps）。
// 唔係 callback、唔等 completion；subscribers 自己 cache／compare／數步。
static void publish_schedule(void)
{
    nc_mode_state_t st;
    memset(&st, 0, sizeof st);
    st.token = s_c.token;
    st.mode = (s_c.cur_id != 0) ? mode_proto_tag(s_c.cur_id) : 0u;
    st.frame_ms = s_c.frame_ms;
    st.step = s_c.steps_played;
    st.steps_total = s_c.steps_total;
    st.play_state = s_c.play_state;
    st.on_end = s_c.on_end;
    if (s_c.ready && !s_c.fallback && s_c.cur_id != 0 &&
        s_c.play_state != NC_CONTENT_STOPPED) {
        const nc_px_mode_t *cur = mode_find_by_id(s_c.cur_id);
        // 有 request 仲未 apply_done 時，q_scan() 通常已經推咗 queue／q_repeat
        // 亦可能已被快照時改咗；呢段窗口嘅「下一個 instance」一定要係即將
        // apply 嘅 mode（s_applying），唔可以係佢之後再下一格。否則 subscriber
        // 可能提前 advance 去錯 mode，apply 完又要 RESYNC（違反 token 一次過
        // 對比嘅設計）。token 仍然係 current+1，apply_done 成功時先實現。
        const nc_px_mode_t *next = (s_applying != NULL)
                                       ? s_applying
                                       : peek_next_mode(cur, NULL);
        if (next != NULL) {
            st.flags |= NC_MODE_STATE_NEXT_VALID;
            st.next_mode = mode_proto_tag(next->id);
            st.next_steps_total = nc_px_mode_steps(next);
            st.next_token = s_c.token + 1u;
        }
    }
    nc_mode_state_publish(&st);

    // 只發佈 media 播放意圖；player_task 自己訂閱呢份 state 再 start／stop
    // video／audio。render／pixel 唔再直接叫 player 或 audio API。
    // static：struct 有 track array；唔好食 px_push_loop 3 KB stack。
    static nc_mode_media_state_t mst;
    memset(&mst, 0, sizeof mst);
    mst.token = s_c.token;
    mst.mode = st.mode;
    mst.frame_ms = s_c.frame_ms;
    mst.step = s_c.steps_played;
    mst.steps_total = s_c.steps_total;
    mst.play_state = s_c.play_state;
    // 2027-01-02 prepare barrier（prep gate，唔新增 playback state）：
    // preparing 期間 tracks 照發俾 player／audio 去預備，但 valid=0（未可以播）、
    // play_state=PAUSED（subscriber 唔 advance）；全部 ack 齊、content release
    // 之後才 PLAYING＋valid=1。
    const bool tracks_ok = s_c.paint_ready && s_c.ready && !s_c.fallback &&
                           s_applying == NULL && s_c.cur_id != 0 &&
                           !(s_c.steps_total > 0 && s_c.steps_played >= s_c.steps_total);
    const bool preparing = tracks_ok && s_c.preparing;
    const bool running = tracks_ok && !s_c.preparing &&
                         s_c.play_state == NC_CONTENT_PLAYING;
    mst.prep_id = 0;
    // reload／applying 期間 mode table 可能重建；tracks_ok 已包 paint_ready／
    // ready／!fallback／s_applying==NULL，先至好 dereference mode pointer。
    const nc_px_mode_t *cur =
        (tracks_ok && s_c.cur_id != 0) ? mode_find_by_id(s_c.cur_id) : NULL;
    if (tracks_ok && cur != NULL) {
        if (cur->nvideo_tracks > 0) {
            const nc_px_media_track_t *v = &cur->video_tracks[0];
            mst.n_video = 1;
            memcpy(mst.video_tracks[0].file, v->file,
                   sizeof(mst.video_tracks[0].file));
            mst.video_tracks[0].file[sizeof(mst.video_tracks[0].file) - 1] = '\0';
            mst.video_tracks[0].start_frame = v->start_frame;
            mst.video_tracks[0].delay_frames = v->delay_frames;
            mst.video_tracks[0].frames = v->frames;
        }
        uint8_t na = cur->naudio_tracks;
        if (na > NC_MODE_MEDIA_AUDIO_MAX) {
            na = NC_MODE_MEDIA_AUDIO_MAX;
        }
        for (uint8_t i = 0; i < na; i++) {
            const nc_px_audio_track_t *a = &cur->audio_tracks[i];
            mst.audio_tracks[i].base.start_frame = a->base.start_frame;
            mst.audio_tracks[i].base.delay_frames = a->base.delay_frames;
            mst.audio_tracks[i].base.frames = a->base.frames;
            mst.audio_tracks[i].volume = a->volume;
            memcpy(mst.audio_tracks[i].base.file, a->base.file,
                   sizeof(mst.audio_tracks[i].base.file));
            mst.audio_tracks[i].base.file[sizeof(mst.audio_tracks[i].base.file) - 1] = '\0';
        }
        mst.n_audio = na;
        mst.audio_limit = cur->audio_limit;
        mst.valid = (running && (mst.n_video > 0 || mst.n_audio > 0)) ? 1u : 0u;
        // prep gate：preparing（valid=0）或 RUN 有 media tracks 時帶 prep_id；
        // pause／stop／pixel-only／冇 tracks 則 0，player 見到會收舊 session。
        if (preparing ||
            (running && (mst.n_video > 0 || mst.n_audio > 0))) {
            mst.prep_id = s_c.prep_id;
        }
    }
    nc_mode_media_state_publish(&mst);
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
    request_mode(mode, NC_CONTENT_REQ_APPLY);
    return ESP_OK;
}

void nc_content_tick(void)
{
    if (!s_c.paint_ready) {
        // reload／paint 未 ready：publish_schedule 會發 media invalid → player 停。
        s_c.preparing = false;
        publish_schedule();
        return;
    }
    // 0x3106：暫停／熄燈
    if (s_pending_stop) {
        s_c.preparing = false;
        s_pending_stop = false;
        s_pending_mode = 0xFFFF;
        if (s_pending_stop_action == 1u) {
            s_c.play_state = NC_CONTENT_STOPPED;
            s_c.cur_id = 0;
            s_c.steps_played = 0;
            s_c.steps_total = 0;
            s_c.end_done = false;
            s_c.holding = false;
            request_mode(NULL, NC_CONTENT_REQ_OFF);
        } else if (s_c.ready && !s_c.fallback) {
            s_c.play_state = NC_CONTENT_PAUSED;
            ESP_LOGI(TAG, "MODE_STOP action=0 → 暫停（保持最後一格、mode %u）",
                     (unsigned)s_c.cur_id);
        }
    }
    // 新 apply／restart 進行中：舊 prepare 作廢（player 見到 phase=IDLE 會收）；
    // 新 apply_done 會再開新 prep_id。
    if (s_c.preparing && s_applying != NULL) {
        s_c.preparing = false;
        ESP_LOGI(TAG, "media prepare 取消（有新 apply／restart）");
    }
    // prepare barrier：等 player_task 真正 video 首幀 decoded／audio armed。
    if (s_c.preparing) {
        uint8_t fail_mask = 0;
        const uint8_t ready_mask =
            nc_mode_media_prep_poll(s_c.prep_id, s_c.prep_need, &fail_mask);
        const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
        if (fail_mask != 0u) {
            ESP_LOGE(TAG, "media prepare 失敗（prep_id=%u fail=0x%02x）→ 唔開始時間軸",
                     (unsigned)s_c.prep_id, (unsigned)fail_mask);
            s_c.preparing = false;
            s_c.ready = false;
            s_c.fallback = true;
            s_c.play_state = NC_CONTENT_STOPPED;
        } else if ((ready_mask & s_c.prep_need) == s_c.prep_need) {
            s_c.preparing = false;
            s_c.play_state = NC_CONTENT_PLAYING;
            s_c.steps_played = 0;
            s_c.end_done = false;
            s_c.holding = false;
            ESP_LOGI(TAG, "media prepare 完成（prep_id=%u need=0x%02x）→ 開始時間軸",
                     (unsigned)s_c.prep_id, (unsigned)s_c.prep_need);
        } else if ((uint32_t)(now_ms - s_c.prep_start_ms) >= NC_MEDIA_PREP_TIMEOUT_MS) {
            ESP_LOGE(TAG, "media prepare timeout（prep_id=%u need=0x%02x ready=0x%02x）"
                          " → 唔開始時間軸",
                     (unsigned)s_c.prep_id, (unsigned)s_c.prep_need,
                     (unsigned)ready_mask);
            s_c.preparing = false;
            s_c.ready = false;
            s_c.fallback = true;
            s_c.play_state = NC_CONTENT_STOPPED;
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
                request_mode(next, NC_CONTENT_REQ_APPLY);
            }
        }
    }
    // 圈尾保持 → 換場／重播
    if (s_c.ready && !s_c.fallback && s_c.play_state == NC_CONTENT_PLAYING &&
        s_c.steps_total > 0 && s_c.steps_played >= s_c.steps_total &&
        !s_c.end_done) {
        // mode 時間軸到盡：publish_schedule 會令 media invalid → player 收。
        handle_mode_end();
    }
    publish_schedule();
}

// ── paint ↔ content ────────────────────────────────────────────
bool nc_content_take_request(nc_content_req_t *out)
{
    const uint8_t kind = s_apply_kind;
    if (kind == NC_CONTENT_REQ_NONE) {
        return false;
    }
    const nc_px_mode_t *m = s_apply_req;
    s_apply_kind = NC_CONTENT_REQ_NONE;
    s_apply_req = NULL;
    if (out != NULL) {
        out->kind = (nc_content_req_kind_t)kind;
        out->mode = m;
    }
    return true;
}

void nc_content_apply_done(bool ok, uint16_t epoch, uint32_t steps_total)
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
        s_c.preparing = false;
        s_applying = NULL;
        s_applying_restart = false;
        return;
    }
    const nc_px_mode_t *m = s_applying;
    const bool restart = s_applying_restart;
    s_applying = NULL;
    s_applying_restart = false;
    s_c.ready = true;
    s_c.fallback = false;
    s_c.white = (m != NULL && m->white <= 100) ? m->white : 0;
    s_c.epoch = epoch;
    s_c.token++;
    note_mode(m);
    refresh_timing(m, steps_total, !restart);
    const nc_px_mode_t *cur = (s_c.cur_id != 0) ? mode_find_by_id(s_c.cur_id) : NULL;
    const uint8_t need = media_need_mask(cur);
    const bool player_built = (nc_player_mode_available != NULL);
    s_c.preparing = false;
    s_c.prep_need = 0;
    if (need != 0u && player_built) {
        s_c.preparing = true;
        s_c.prep_id++;
        s_c.prep_need = need;
        s_c.prep_start_ms = (uint32_t)(esp_timer_get_time() / 1000);
        // 用現有 PAUSED state 做 prepare gate；唔新增 playback state。
        s_c.play_state = NC_CONTENT_PAUSED;
        nc_mode_media_prep_begin(s_c.prep_id, need);
        ESP_LOGI(TAG, "media prepare 開始（prep_id=%u need=0x%02x mode=%s）",
                 (unsigned)s_c.prep_id, (unsigned)need,
                 nc_px_name_dict_global_str(cur != NULL ? cur->name_id : 0));
    } else if (need != 0u) {
        ESP_LOGW(TAG, "player_task 未 build → media prepare 略過（video／audio 唔會播）");
    }
}

void nc_content_observe(uint16_t mode, uint16_t epoch, uint16_t step)
{
    if (!s_c.ready || s_c.fallback) {
        return;
    }
    if (s_c.cur_id == 0 || s_c.epoch != epoch) {
        return;                        // 未 apply／舊 epoch 的 frame：唔計
    }
    if (mode != mode_proto_tag(s_c.cur_id)) {
        return;                        // 舊 mode／中性 frame：唔屬於目前 mode 進度
    }
    if (step == NC_PX_STEP_NONE || (uint32_t)step <= s_c.steps_played) {
        return;
    }
    s_c.steps_played = step;
}

void nc_content_note_paint_ready(bool ready)
{
    s_c.paint_ready = ready;
    if (!ready) {
        s_c.preparing = false;
    }
}

void nc_content_note_fallback(void)
{
    s_c.ready = false;
    s_c.fallback = true;
    s_c.cur_id = 0;
    s_c.epoch = 0;
    s_c.steps_played = 0;
    s_c.steps_total = 0;
    s_c.end_done = false;
    s_c.holding = false;
    s_c.preparing = false;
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

#endif  // CONFIG_NETCORE_CONTENT
