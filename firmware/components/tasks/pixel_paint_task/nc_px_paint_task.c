// nc_px_paint_task.c — 四層管線第二段 pixel_paint_task（抖動＋配對＋上色；
// 2026-12-16 起亦係步數權威／ring header mode+step writer）。
//
// 2026-11-25 四層四任務：
//   pixel_effect_task（值流）→ **pixel_paint_task**（本檔）→ pixel_encode_task（編碼）→
//   render_task（公用推送）。
//
// 本檔只做：
//   · /data/pixel 四層 → 建 plan／layout；
//   · 每幀拿 effect 最新值流 → 按 group/range/write 配對（抖動在內圈：apply_dither／apply4）
//     → white mix → 寫 prd 環（hdr mode／step／epoch）；計每 mode 的 steps_done／
//     steps_total，到頂就停；0xF06B 快照。
// 唔 encode、唔 submit、唔碰硬件；環由 render_task（公用輸出層）建立／登記。
//
// 為什麼獨立 component：四層資料係「用戶內容」（Web UI 上傳、可改、可換 mode），
// 生命週期同內建效果唔同；用 CONFIG_NETCORE_CONTENT 開關，release 映像可以有、
// 其他 project 完全唔編（同 effect_bench 一樣）。
//
// 資料流（每幀，零拷貝；舊的 canvas＋memset 路徑已退役）：
//   nc_px_ring_begin_ex() 拿環格 payload（4 B/px，R,G,B,W）
//   → nc_px_layout_apply*() 按 layout 逐 run 直接寫該格（r/g/b/w 只寫自己通道，
//     多個 run 疊在同一顆燈上就係「三個色通道分開寫」）
//   → white mix（mode 的 "white" 0..100，out=(out*(100-w)+255*w)/100）→ commit → step++
// 注意：layout 只寫它覆蓋到的通道，所以一個 mode 最好寫齊 R/G/B（或用 rgb 一次寫），
// 否則切 mode 之後冇被寫的通道會留住上一個 mode 的值。
// 環係 render_task 建立／登記的；這裡只負責寫。
//
// 失敗策略（唔好令 boot loop）：
//   /data 未掛載、/data/pixel 缺失、effects／mode／map 解析失敗、plan 冇 job、canvas
//   配置失敗 → log 清楚原因，進入 fallback：loop 仍然每幀填黑（輸出層會顯示黑），
//   唔會 crash、唔會卡住、唔會阻止開機。之後修好檔案重開機就會用真 plan。
//
// 0xF06B SHOWFRAME（回 0xF06C）：把最近一幀以 hex 交主機（Web UI poll）。
//   回覆 JSON：{"px":N,"seq":M,"hex":"<N*4 bytes 的 hex>"}；64 px = 512 hex 字元。
//   上限：px > 512 → {"err":"big"}（4 B/px 的 hex 太長）。
//   decode task 的棧很細（5 KB），所以 hex 直接寫入 decoder 的回覆幀緩衝，
//   唔喺棧上開大 buffer。
#include "sdkconfig.h"

#if CONFIG_NETCORE_CONTENT

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <limits.h>
#include <dirent.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "ff.h"                 // f_getfree：cache 預算要知 FAT 真正剩幾多（IDF 冇 statvfs）
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "nc4.h"
#include "nc_action.h"
#include "nc_cfg.h"              // frame_interval_ms：步數 → 實際時間（2026-12-08）
#include "nc_i80_drv.h"          // 0xF083：量真 DMA 槽（slot_buf／slot_bytes）
#include "nc_pixel_core.h"
#include "nc_prio.h"
#include "nc_px_asset.h"
#include "nc_px_effect_hook.h"   // mode params → 效果（2026-12-03）
#include "nc_px_nce.h"          // .nce 值流信箱大小（ncm 載入後 0→N 要重掃 layout）
#include "nc_px_layer.h"
#include "nc_px_layer_scan.h"
#include "nc_px_registry.h"
#include "nc_cache_tbl.h"    // 統一快取狀態表（Phase A：只登記 PX_ASSETS）
#include "nc_cache_dict.h"   // 統一 cache key 字典（Option A：.ncst ID-addressed）
#include "nc_mode_catalog.h"   // 模式目錄：local 掃描嘅結果餵返唯一一本
#include "nc_px_paint_api.h"
#include "nc_px_content.h"   // render_task 的 mode manager（request／observed step）
#include "nc_px_layout.h"
#include "nc_px_show.h"
#include "nc_render.h"
#include "nc_pipeline.h"
#include "nc_state_db.h"       // 開機恢復：NCSTORE 的上次選擇（last_mode）
#include "nc_store.h"
#include "nc_task.h"

static const char *TAG = "px_paint";

// 寫掃描後 registry（types／generators 類型 schema＋已掃描 runtime assets）。
// 用 cache subsystem 的 NCRED buffer 格式（.ncst）：32 B header＋JSON payload。
// （以前嘅 runtime asset snapshot /cache/effects.json 已退役，唔再寫。）
static void effect_registry_write(void)
{
    const char *base = nc_store_fs_base();
    if (base == NULL || base[0] == '\0') {
        return;
    }
    char rpath[96];
    const int rn = snprintf(rpath, sizeof(rpath), "%s/cache/effect_registry.ncst", base);
    if (rn > 0 && (size_t)rn < sizeof(rpath)) {
        // paint 掃完四層之後寫；如果 NCM 已註冊 lookup，今次 reload 已經有 .nce schema。
        if (nc_px_registry_write_scan(rpath, nc_px_effect_registry_lookup_hook()) == ESP_OK) {
            nc_cache_tbl_note_file("/cache/effect_registry.ncst");
        } else {
            ESP_LOGW(TAG, "effect registry 寫入失敗：%s", rpath);
        }
    }
    // 退役檔清走 + manifest forget：
    //   /cache/effect_registry.json = v1 raw JSON registry
    //   /cache/effects.json = 之前 runtime asset snapshot（已由靜態 registry 取代）
    char old[96];
    const int o1 = snprintf(old, sizeof(old), "%s/cache/effect_registry.json", base);
    if (o1 > 0 && (size_t)o1 < sizeof(old)) {
        (void)remove(old);
    }
    nc_cache_tbl_forget_file("/cache/effect_registry.json");
    const int o2 = snprintf(old, sizeof(old), "%s/cache/effects.json", base);
    if (o2 > 0 && (size_t)o2 < sizeof(old)) {
        (void)remove(old);
    }
    nc_cache_tbl_forget_file("/cache/effects.json");
}

// ── 統一狀態管理器：pixel 樹指紋（自動失效保險線）＋ layout 內容 key/keyed-set ──
static uint32_t s_px_tree_fp;
static bool     s_px_tree_fp_ok;
static uint32_t s_px_fp_check_ms;
// ncm 效果器（effect loop）會喺開機 scan 之後才 nc_px_nce_init()：信箱 0→N B
// 代表 layout 的 nv 由 skip_prog 變有值 → paint 要自動 reload 重建 plan。
static uint32_t s_nce_bytes_seen;

static uint32_t px_fnv_str(uint32_t h, const char *s)
{
    for (const unsigned char *p = (const unsigned char *)s; p != NULL && *p; p++) {
        h ^= *p;
        h *= 16777619u;
    }
    return h;
}

// 上傳期間 file_action 會先寫 `<name>.part`，確認後才 rename 成正式檔。
// `.part`／`.tmp`／`.bak` 唔係來源內容；如果計入 fingerprint，寫入開始就會
// 觸發無謂 reload（同 decode 上傳／FAT 寫入重疊，曾令 FILE_CHUNK ACK timeout）。
static bool px_tree_name_ignored(const char *n)
{
    if (n == NULL || n[0] == '.') {
        return true;
    }
    const size_t l = strlen(n);
    return (l >= 5 && strcmp(n + l - 5, ".part") == 0) ||
           (l >= 4 && (strcmp(n + l - 4, ".tmp") == 0 ||
                       strcmp(n + l - 4, ".bak") == 0));
}

static uint32_t px_tree_fp(const char *base)
{
    if (base == NULL || base[0] == '\0') {
        return 0;
    }
    uint32_t h = 2166136261u;
    static const char *const dirs[] = { "effects", "map", "modes" };
    for (size_t di = 0; di < sizeof(dirs) / sizeof(dirs[0]); di++) {
        char path[128];
        const int n = snprintf(path, sizeof(path), "%s/%s", base, dirs[di]);
        if (n <= 0 || (size_t)n >= sizeof(path)) {
            continue;
        }
        h = px_fnv_str(h, dirs[di]);
        DIR *d = opendir(path);
        if (d == NULL) {
            continue;
        }
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (px_tree_name_ignored(de->d_name)) {
                continue;
            }
            char fp[256];
            const int fn = snprintf(fp, sizeof(fp), "%s/%s", path, de->d_name);
            if (fn <= 0 || (size_t)fn >= sizeof(fp)) {
                continue;
            }
            struct stat st;
            if (stat(fp, &st) != 0) {
                continue;
            }
            h = px_fnv_str(h, de->d_name);
            h ^= (uint32_t)st.st_size;
            h *= 16777619u;
            h ^= (uint32_t)st.st_mtime;
            h *= 16777619u;
        }
        closedir(d);
    }
    char reg[128];
    const int rn = snprintf(reg, sizeof(reg), "%s/registry.json", base);
    if (rn > 0 && (size_t)rn < sizeof(reg)) {
        struct stat st;
        if (stat(reg, &st) == 0) {
            h = px_fnv_str(h, "registry.json");
            h ^= (uint32_t)st.st_size;
            h *= 16777619u;
            h ^= (uint32_t)st.st_mtime;
            h *= 16777619u;
        }
    }
    return h ? h : 1u;
}

// ── 0xF06B／0xF06C：最近一幀 ──
#define NC4_CMD_SHOWFRAME     0xF06B
#define NC4_CMD_SHOWFRAME_RSP 0xF06C

// 快照上限：2026-12-22 由 512 加到 4096（全 64×64 畫面；16 KB PSRAM）。
// 整帧 hex 一定超回覆上限 → 用 0xF06B 的 slice payload [start:u16,len:u16] 逐段讀；
// 非 slice 路徑仍有 NC4_REPLY_JSON_MAX 預算檢查（>315 px → err big）。
#define SHOWFRAME_PX_MAX 4096

// ═══════════════════════ 狀態 ═══════════════════════
// plan（~4.4 KB）、asset 表（~8.4 KB）都放 static：唔可以放棧（on_start 由任務管理器
// 的 boot 路徑呼叫）。canvas 按環的 px 用 heap 配（8×8 = 256 B）。
// 模式生命週期喺 render_task 的 nc_px_content；paint 負責 layout／配對／抖動／
// ring commit，亦係步數權威＋ ring header mode／step 的 writer。

typedef struct {
    bool           ready;       // plan 建好、可以逐幀合成
    bool           fallback;    // 載入／plan 失敗 → 每幀填黑
    char           fallback_why[56];  // 0xF06B 用：點解 fallback（維運用）
    nc_pixel_q_t  *q;           // render 建立的 prd 環（NULL = render 未起）
    uint32_t       px;          // 環的 px（= inventory 的 px）
    uint8_t       *canvas;      // px × 4（固定 PSRAM）；fallback/未 ready 時可為 NULL
    uint32_t       step;        // 逐幀遞增的全域步數（動畫時間；舊路徑未再使用）
    uint16_t       mode_tag;    // 實際 layout 的協議 mode id（ring metadata）
    uint32_t       steps_done;  // 本視覺幀已 commit 幾步（ring step＝steps_done+1）
    uint32_t       steps_total; // 本 mode 一輪幾步（0 = 未知／不限）
    uint8_t        white;       // 0..100；mode JSON 的 white／white_mix
    uint32_t       commits;     // 成功提交的幀數（= 0xF06B 的 seq）
    uint32_t       busy;        // 環滿而跳過的次數（自報 drops）

    nc_px_layout_t    layout;   // 排版編譯結果（dst 順序 runs；由 nc_px_layout 擁有）
    nc_px_asset_tbl_t *assets;  // PSRAM：只收 mode 引用到的 asset（~8.4 KB，唔佔 internal）

    // 下一張（playlist 預測）：layout＋flat 預建好，切換時 swap（0 ms）
    nc_px_layout_t     next_layout;
    nc_px_asset_tbl_t *next_assets;
    uint32_t           next_mode_name_id;
    uint32_t           next_map_name_id;
    char               next_mode_name[NC_PX_LAYER_NAME_MAX];
    char               next_map_name[NC_PX_LAYER_NAME_MAX];
    bool               next_ready;
    uint32_t           next_us;
    uint8_t            next_why;      // 診斷：0=未試、1=ok、2=冇下一個、3=asset、4=map、5=build、6=no_ready、7=media 模式（冇 layout）
    uint32_t           next_key;      // 下一個 layout 的 content key（swap 時 publish）
    uint32_t          mode_name_id;
    uint32_t          map_name_id;
    char              mode_name[NC_PX_LAYER_NAME_MAX];
    char              map_name[NC_PX_LAYER_NAME_MAX];
    char              pixel_dir[64];      // /data/pixel（重掃用；模式狀態喺 content）

    // ── 靜態媒體輸出（2026-12-31）：pixel.tracks raw .bin＋media-only 黑格 ──
    // media_mode=true = 目前 mode 唔行 layout／effect 路徑（pixel track 或 video/audio-only）。
    // 每幀照樣寫環＋mode/step/epoch tag，content 先 observe 到步數、準時開 video／收 mode。
    bool                 media_mode;
    bool                 media_has_pixel;   // pixel track 已開檔（media_fp 有效）
    FILE                *media_fp;          // pixel track raw .bin（NULL = 冇）
    bool                 media_read_err;    // fseek／fread 失敗只 warn 一次
    uint32_t             media_frame_bytes; // = px × 4
    uint32_t             media_file_frames; // 檔內總幀數
    uint32_t             media_avail_frames;// start_frame 起可用幀數（0 = 越界）
    nc_px_media_track_t  media_track;       // pixel track 的 file／start／delay／frames
    // media 模式自行節拍：map 模式由 effect frame／ring 節奏帶動；media 路徑唔食
    // effect frame，所以要按 System.frame_interval_ms 排 deadline（見 content_frame_media）。
    int64_t              media_next_us;     // 下一格 media frame 的 deadline（esp_timer µs）
    uint32_t             media_period_us;   // 一格 = frame_interval_ms × 1000
    // prepare barrier（2027-01-02）：apply 時已讀定第一格內容（delay 之後那格），
    // 時間軸 release 後直接用 prebuf，唔使等 FAT read。
    uint8_t             *media_prebuf;      // PSRAM：px × 4
    bool                 media_prebuf_valid;

    // 0xF06B 快照：最近一次 commit 的 4 B/px 畫面（最多 SHOWFRAME_PX_MAX 顆）。
    // 由 paint loop 寫、nc4 decode task 讀 → 用 spinlock 護住。
    portMUX_TYPE  lock;
    uint8_t      *last;         // PSRAM：0xF06B 快照（SHOWFRAME_PX_MAX × 4 B）
    uint32_t      last_px;
    uint32_t      last_seq;
    bool          last_valid;
} show_state_t;

static show_state_t s_content = {
    .lock = portMUX_INITIALIZER_UNLOCKED,
    .mode_name_id = NC_PX_NAME_DICT_BAD_ID,
    .map_name_id = NC_PX_NAME_DICT_BAD_ID,
    .next_mode_name_id = NC_PX_NAME_DICT_BAD_ID,
    .next_map_name_id = NC_PX_NAME_DICT_BAD_ID,
};

// 2026-12-08 任務邊界：模式狀態（pending／目前 mode／步數／on_end／play_state）
// 搬去 nc_px_content（render_task）。paint 唔再存一份；下面係舊 API 的相容層。
static uint32_t s_last_apply_us;

uint16_t nc_px_paint_current_mode(void)
{
    return nc_content_current_mode();
}

esp_err_t nc_px_paint_stop(void)
{
    nc_content_stop(0);                 // 同 0x3106 action=0（暫停、保持最後一格）
    return ESP_OK;
}

esp_err_t nc_px_paint_request_mode(uint16_t id, uint16_t delay_ms)
{
    return nc_content_request_mode(id, delay_ms);
}

uint16_t nc_px_paint_pending_mode(void)
{
    return nc_content_pending_mode();
}

int32_t nc_px_paint_pending_ms(void)
{
    return nc_content_pending_ms();
}

// ── 效果步數／時間（2026-12-08；狀態喺 content）────────────────
uint32_t nc_px_paint_steps_played(void)
{
    return nc_content_steps_played();
}

uint32_t nc_px_paint_steps_total(void)
{
    return nc_content_steps_total();
}

uint16_t nc_px_paint_interval_ms(void)
{
    const uint16_t v = nc_content_interval_ms();
    return (v != 0) ? v : 20u;
}

uint8_t nc_px_paint_on_end(void)
{
    return nc_content_on_end();
}

uint8_t nc_px_paint_play_state(void)
{
    return nc_content_play_state();
}

uint8_t nc_px_paint_white(void)
{
    return s_content.white;
}

// ═══════════════════════ 播放佇列（mp 語義 2026-12-08）═══════════════════════
// mode JSON 三個參數（單位係「循環／次」，唔係時間；同舊專案 pixel_task.py 一致）：
//   play_loop     -1=每循環都播（預設）、0=唔播、N=最多出現 N 次
//   play_count    同一次出現連播幾次（-1=無限、預設 1）
//   play_interval 每隔幾個循環播一次（0=每循環）
// registry list 次序＝播放次序。auto_play=true 開機就由 list 行；手動選 mode 就
// 變成單一 mode 嘅佇列（mp `_apply_target` 換 show_list 語義），照樣會循環。
#define Q_APPEARS_MAX 32u

// pair 擁有的 layout；effect 只經 nc_pipe_aprog_publish()／snapshot 拿 aprog 副本。
static SemaphoreHandle_t s_plan_mtx;
static volatile uint32_t s_plan_gen;
// 每格環「上次清係邊個 plan_gen」。清格唔再每幀做（見 §7.548）：
// excl layout 完全唔使清（每次都寫齊 4 通道）；有重疊（rainbow）就換 layout 清一次。
static uint32_t s_cleared_gen[NC_PX_MAX_SLOTS];
static uint32_t s_last_eff_seq;
// 多子幀：同一個視覺幀可能交到一半就環滿。記住交到邊個子幀，下一輪由嗰度續，
// 否則重試會由 sf=0 再交一次（同一個子幀重覆入環，抖動相位就亂）。
static uint32_t s_sf_seq;                  // s_sf_done 屬於邊個 effect seq
static uint32_t s_sf_done;                 // 已經 commit 咗幾個子幀
static nc_pipe_effect_frame_t s_eff_frame;

// 找回「效果用」的環：先問 render 實際綁到邊條（i80 後端起唔到時會係 mock.prd），
// 問唔到才退回「名入面有 prd」的舊規則。
static nc_pixel_q_t *find_prd_ring(void)
{
    const char *want = nc_render_first_ring();
    if (want != NULL) {
        for (int i = 0; i < nc_px_ring_count(); i++) {
            nc_pixel_q_t *q = nc_px_ring_at(i);
            const char *nm = nc_px_ring_name(q);
            if (nm != NULL && strcmp(nm, want) == 0) {
                return q;
            }
        }
    }
    for (int i = 0; i < nc_px_ring_count(); i++) {
        nc_pixel_q_t *q = nc_px_ring_at(i);
        const char *nm = nc_px_ring_name(q);
        if (nm != NULL && strstr(nm, "prd") != NULL) {
            return q;
        }
    }
    return NULL;
}

// ═══════════════════════ 逐幀 ═══════════════════════

// white mix：四個通道都做（R,G,B,W），整數除法。
// w=0 → 完全唔混（走快路）；w=100 → 四通道全 255。
static void white_mix(uint8_t *canvas, uint32_t px, uint8_t w)
{
    if (w == 0 || canvas == NULL) {
        return;
    }
    const uint32_t a = 100u - (uint32_t)w;
    const uint32_t n = px * NC_PX_BPP;
    for (uint32_t i = 0; i < n; i++) {
        canvas[i] = (uint8_t)(((uint32_t)canvas[i] * a + 255u * (uint32_t)w) / 100u);
    }
}

// 最新一幀的快照：paint loop 寫、0xF06B handler 讀。
// rgbw = NULL 代表「黑幀」（fallback 時用），會把快照內的有效像素清 0。
static struct {
    uint32_t present, built, too_big, failed, ms;
    // failed 的三個來源分開記：冇 map／build 失敗／寫 cache 失敗。
    // 之前只有一個 failed，查唔到係邊個 mode、卡在哪一步（0xF079 只見到「失敗 3」）。
    uint32_t f_map, f_build, f_save;
} s_prebuild;
static uint32_t s_last_swap_us;
static void cache_prebuild_missing(void);

// ── NCLAYOUT 快取預算／LRU ──
// 純快取，刪咗只係下次切 mode 重建；用 mtime 揀最舊，避免 mode／map 多時食滿 FAT。
#define LAYOUT_CACHE_OLD    NC_PX_CACHE_OLD_LAYOUT
#define LAYOUT_CACHE_FILE_OVERHEAD 128u
// FAT 一定要留返咁多：config（4 個 json 約 7 KB）＋ state＋ pixel assets（14 KB）＋
// OTA 過程中可能出現的臨時檔。食光就會連 put 都寫唔入（實測 err_write_fail）。
#define PIXEL_CACHE_RESERVE (96u * 1024u)

static size_t layout_cache_file_max(void)
{
#if defined(CONFIG_NETCORE_PIXEL_LAYOUT_CACHE_FILE_KB) && CONFIG_NETCORE_PIXEL_LAYOUT_CACHE_FILE_KB > 0
    return (size_t)CONFIG_NETCORE_PIXEL_LAYOUT_CACHE_FILE_KB * 1024u;
#else
    // ★ 2026-12-02 用家定案：**唔再設每檔上限**（原本 32 KB）。
    //   理由：超過上限的 mode 每次循環都要重建（實測 40–267 ms，而且卡在 paint loop），
    //   比「cache 食 FAT」更難接受；FAT 食滿有 SD 卡等後備，重建的時間冇替代品。
    //   真正的護欄只剩下面的動態總預算（FAT 剩餘 − 96 KB 保留量），
    //   而 96 KB 已經夠放 4 個 config（≈7 KB）＋ state ＋ OTA 暫存。
    //   Kconfig 想硬限就照樣寫 CONFIG_NETCORE_PIXEL_LAYOUT_CACHE_FILE_KB。
    return 8u * 1024u * 1024u;      // 8 MB：實務上等於不限（最大 layout 460 KB）
#endif
}

// 快取可以食幾多 FAT：0 = 動態（FAT 剩餘 − 保留量）。
static uint32_t layout_cache_budget(void)
{
#if defined(CONFIG_NETCORE_PIXEL_LAYOUT_CACHE_KB) && CONFIG_NETCORE_PIXEL_LAYOUT_CACHE_KB > 0
    return (uint32_t)CONFIG_NETCORE_PIXEL_LAYOUT_CACHE_KB * 1024u;
#else
    return 0u;                                  // 0 = 動態（見 layout_cache_trim）
#endif
}

// FAT 剩餘 bytes（唔用 Kconfig 的「不限」：磁碟唔係 RAM，食光就寫唔到 config）。
static uint32_t layout_cache_fat_free(void)
{
    const char *drv = nc_store_fs_drive();
    if (drv == NULL) {
        return 0;
    }
    FATFS *fs = NULL;
    DWORD nclst = 0;
    if (f_getfree(drv, &nclst, &fs) != FR_OK || fs == NULL) {
        return 0;
    }
    return (uint32_t)nclst * (uint32_t)fs->csize * (uint32_t)fs->ssize;
}

static bool cache_join(char *out, size_t cap, const char *dir, const char *name)
{
    const size_t a = strlen(dir);
    const size_t b = strlen(name);
    if (a + 1u + b + 1u > cap) {
        return false;
    }
    memcpy(out, dir, a);
    out[a] = '/';
    memcpy(out + a + 1u, name, b + 1u);
    return true;
}

// 掃 cache 目錄：files／bytes（只計 layout_<mode_id:04x>.ncst 本體）；oldest 回最舊檔名。
// 其他 .ncst（cfg／state／store／modes／names／schedule／manifest）／*.tmp／*.bak
// 一律唔計、唔碰。
static void layout_cache_scan(uint32_t *files, uint32_t *bytes,
                              char *oldest, size_t oldest_cap, const char *skip)
{
    if (files != NULL) *files = 0;
    if (bytes != NULL) *bytes = 0;
    if (oldest != NULL && oldest_cap > 0) oldest[0] = '\0';
    time_t oldest_t = 0;
    char cdir[96];
    (void)snprintf(cdir, sizeof(cdir), "%s", NC_CACHE_ROOT);
    DIR *d = opendir(cdir);
    if (d == NULL) {
        return;
    }
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        const char *fn = de->d_name;
        char path[192];
        if (!cache_join(path, sizeof(path), cdir, fn)) {
            continue;
        }
        if (!nc_px_layout_cache_payload_mode(fn, NULL)) {
            continue;
        }
        struct stat st;
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
            continue;
        }
        if (files != NULL) (*files)++;
        if (bytes != NULL) *bytes += (uint32_t)st.st_size;
        if (oldest != NULL && (oldest[0] == '\0' || st.st_mtime < oldest_t) &&
            (skip == NULL || strcmp(path, skip) != 0)) {
            oldest_t = st.st_mtime;
            const size_t pl = strlen(path);
            if (pl + 1u <= oldest_cap) {
                memcpy(oldest, path, pl + 1u);
            }
        }
    }
    closedir(d);
}

static uint32_t s_cache_trimmed;

// 確保再加 need bytes 之後唔超預算；超就刪最舊（skip=剛要寫的那個檔）。
static bool layout_cache_trim(size_t need, const char *skip)
{
    uint32_t budget = layout_cache_budget();
    uint32_t files = 0, bytes = 0;
    layout_cache_scan(&files, &bytes, NULL, 0, NULL);
    if (budget == 0u) {
        // 動態預算 = FAT 剩餘 ＋ 現有 cache − 保留量。
        // 「現有 cache 可以留」所以只需要限制新增；每刪一個檔 FAT 剩餘就升，
        // 預算跟住升，最後一定會停。
        const uint32_t fat_free = layout_cache_fat_free();
        const uint32_t avail = fat_free + bytes;
        budget = (avail > PIXEL_CACHE_RESERVE) ? (avail - PIXEL_CACHE_RESERVE) : 0u;
        if (budget == 0u) {
            ESP_LOGW(TAG, "cache 唔存：FAT 只剩 %u B（要留 %u B 給 config／state／assets）",
                     (unsigned)fat_free, (unsigned)PIXEL_CACHE_RESERVE);
            return false;
        }
    }
    for (;;) {
        layout_cache_scan(&files, &bytes, NULL, 0, NULL);
        if ((size_t)bytes + need <= (size_t)budget) {
            return true;
        }
        char oldest[192];
        layout_cache_scan(NULL, NULL, oldest, sizeof(oldest), skip);
        if (oldest[0] == '\0') {
            return false;                       // 得返自己／冇檔可刪
        }
        if (unlink(oldest) == 0) {
            s_cache_trimmed++;
            nc_cache_tbl_forget_file(oldest);   // manifest DEL（唔留 ghost entry）
            const char *bn = strrchr(oldest, '/');
            uint32_t mid = 0;
            if (nc_px_layout_cache_payload_mode((bn != NULL) ? bn + 1 : oldest, &mid) &&
                nc_cache_dict_ready()) {
                (void)nc_cache_dict_remove(NC_CACHE_KIND_LAYOUT, mid, false);
            }
            ESP_LOGI(TAG, "快取超預算（%u + %u > %u）→ 刪最舊 %s",
                     (unsigned)bytes, (unsigned)need, (unsigned)budget, oldest);
        } else {
            ESP_LOGW(TAG, "快取超預算但刪唔到 %s（errno %d）", oldest, errno);
            return false;
        }
    }
}

static esp_err_t layout_cache_save(const nc_px_layout_t *l, const char *path, uint32_t key,
                                   size_t payload_bytes)
{
    const size_t need = payload_bytes + LAYOUT_CACHE_FILE_OVERHEAD;
    if (!layout_cache_trim(need, path)) {
        ESP_LOGW(TAG, "layout 快取 %u B 超出預算 → 唔存（下次重建）", (unsigned)need);
        return ESP_ERR_NO_MEM;
    }
    char cdir[96];
    (void)snprintf(cdir, sizeof(cdir), "%s", NC_CACHE_ROOT);
    (void)mkdir(cdir, 0777);                    // EEXIST 當成功
    struct stat st;
    const bool existed = (stat(path, &st) == 0);
    const esp_err_t se = nc_px_layout_save(l, path, key);   // atomic：tmp → rename（失敗清 tmp）
    if (se == ESP_OK) {
        nc_cache_tbl_note_file(path);           // 成功先 note：/data/cache/layout_<id:04x>.ncst → /cache/...
    } else if (existed && stat(path, &st) != 0) {
        // remove 舊檔之後 rename 失敗：舊檔已冇，manifest 唔好留 ghost entry。
        nc_cache_tbl_forget_file(path);
    }
    return se;
}

// ── 熱／冷分層：只有「當前 mode 的 flat 表」值得放 internal ──
// 每幀 apply 係短板；其他資料只喺換場／build 用，一律留 PSRAM（flexibility 優先）。
// 預算 = min(Kconfig, free_internal - reserve)；唔夠就 fallback PSRAM，唔會失敗。
#define PIXEL_INTERNAL_RESERVE (48u * 1024u)

static bool hot_flat_place(nc_px_layout_t *l)
{
    if (l == NULL || l->nflat == 0 || l->flat == NULL) {
        return false;
    }
#if defined(CONFIG_NETCORE_PIXEL_HOT_SRAM_KB) && CONFIG_NETCORE_PIXEL_HOT_SRAM_KB > 0
    const uint32_t cfg_budget = (uint32_t)CONFIG_NETCORE_PIXEL_HOT_SRAM_KB * 1024u;
    const uint32_t free_int = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    if (free_int <= PIXEL_INTERNAL_RESERVE) {
        return false;
    }
    uint32_t budget = free_int - PIXEL_INTERNAL_RESERVE;
    if (budget > cfg_budget) {
        budget = cfg_budget;
    }
    const size_t bytes = (size_t)l->nflat * sizeof(nc_px_flat6_t);
    if (bytes > budget) {
        return false;
    }
    if (nc_px_layout_flatify_place(l, false) == ESP_OK && !l->flat_psram) {
        return true;
    }
    // internal 失敗：明示 fallback PSRAM，唔好留低「冇 flat」狀態
    if (nc_px_layout_flatify_place(l, true) != ESP_OK) {
        ESP_LOGW(TAG, "hot flat：internal／PSRAM 都失敗（px=%u）", (unsigned)l->px);
    }
    return false;
#else
    (void)l;
    return false;
#endif
}


#if CONFIG_NETCORE_PIXEL_APPLY_PIPE
#define PIPE_CHUNK_KB 16u
#define PIPE_BUFS     3u
typedef struct {
    const nc_px_layout_t *l;
    uint32_t nflat;
    uint32_t epc;
    uint32_t bytes;
    uint8_t *buf[PIPE_BUFS];
    SemaphoreHandle_t kick;
    SemaphoreHandle_t full[PIPE_BUFS];
    SemaphoreHandle_t free_s[PIPE_BUFS];
    volatile bool stop;
    bool ready;
} pipe_ctx_t;
static pipe_ctx_t s_pipe;
static volatile uint32_t s_pipe_ok, s_pipe_fail;
static bool px_pipe_apply(uint8_t *dst);
static void pipe_stop(void);
#endif

static volatile bool s_snap_wanted;   // 0xF06B 要求預覽時才由環複製一份

static void snapshot_publish(const uint8_t *rgbw, uint32_t px, uint32_t seq)
{
    const uint32_t n = (px > SHOWFRAME_PX_MAX) ? SHOWFRAME_PX_MAX : px;
    taskENTER_CRITICAL(&s_content.lock);
    if (n > 0 && s_content.last != NULL) {
        if (rgbw != NULL) {
            memcpy(s_content.last, rgbw, (size_t)n * NC_PX_BPP);
        } else {
            memset(s_content.last, 0, (size_t)n * NC_PX_BPP);
        }
    }
    s_content.last_px = px;
    s_content.last_seq = seq;
    s_content.last_valid = true;
    taskEXIT_CRITICAL(&s_content.lock);
}

// 把 canvas 交入環。回 false = 環滿（renderer 未還格）。
// 表頭：src = BUILTIN（畫面由韌體算，唔係主機 push）、ts = 算完的時間、
// drops = 自己因為環滿跳過的幀數（環的帳面會顯示）。
// 交棒：槽內容已經寫好，只補表頭＋commit（零拷貝）。
static bool ring_commit_slot(nc_px_hdr_t *hdr, uint16_t mode, uint16_t step, uint16_t epoch)
{
    if (s_content.q == NULL) {
        return false;
    }
    if (hdr != NULL) {
        hdr->ts_us = (uint32_t)esp_timer_get_time();
        hdr->gen = epoch;
        hdr->src = NC_PX_SRC_BUILTIN;
        hdr->flags = 0;
        hdr->drops = s_content.busy;
        hdr->mode = mode;
        hdr->step = step;
    }
    nc_px_ring_commit(s_content.q);
    s_content.commits++;
    return true;
}

// ── 靜態媒體輸出（2026-12-31）──────────────────────────────────
// pixel.tracks raw .bin（RGBW、4 B/px、無 header）或 video／audio-only 黑格。
// 每幀照樣寫環＋mode／step／epoch tag：content 靠 observe step 計時（video delay、
// 圈尾）；delay／EOF／track 已完 → 黑格（唔 crash、唔停時間軸）。
// raw .bin 唔做 white mix（檔已係最終輸出）；mode.white 只作用 map／effect。
// 節拍：map 模式由 effect frame→ring 節奏帶動；media 路徑唔食 effect frame，所以
// 自己按 System.frame_interval_ms 排 deadline（video delay／audio 牆鐘才對得齊）。
static uint32_t media_period_us_from_cfg(void)
{
    // 同 content 的 refresh_timing／nc_content_interval_ms() 同一個來源
    // （System.frame_interval_ms，預設 20 ms）。apply 時 content 的 s_c.frame_ms 仲係
    // 上一隻 mode 的值（apply_done 後才 refresh），所以呢度直接讀 config。
    const nc_system_cfg_t *sys = nc_cfg_system();
    const uint32_t ms = ((sys != NULL) && (sys->frame_interval_ms > 0))
                            ? (uint32_t)sys->frame_interval_ms : 20u;
    return ms * 1000u;
}

static void media_close(void)
{
    if (s_content.media_fp != NULL) {
        (void)fclose(s_content.media_fp);
        s_content.media_fp = NULL;
    }
    s_content.media_mode = false;
    s_content.media_has_pixel = false;
    s_content.media_frame_bytes = 0;
    s_content.media_file_frames = 0;
    s_content.media_avail_frames = 0;
    s_content.media_read_err = false;
    s_content.media_next_us = 0;
    s_content.media_period_us = 0;
    s_content.media_prebuf_valid = false;
    memset(&s_content.media_track, 0, sizeof(s_content.media_track));
}

// media 模式一幀：pixel track 讀到就 commit raw；delay／EOF／讀取失敗／冇 pixel → 黑格。
static bool content_frame_media(void)
{
    if (s_content.q == NULL || s_content.px == 0 || !s_content.media_mode) {
        return false;
    }
    // 未到下一格 deadline：唔 commit（由 content_loop 1 ms 後再試，期間照收
    // apply／restart／pause／stop／reload；唔會 catch-up 爆追）。
    if (s_content.media_period_us > 0 && s_content.media_next_us != 0 &&
        esp_timer_get_time() < s_content.media_next_us) {
        return false;
    }
    const uint16_t tag_mode = (s_content.mode_tag != 0)
                                  ? s_content.mode_tag : NC_PX_MODE_NONE;
    const uint16_t tag_step = (uint16_t)(s_content.steps_done + 1u);
    const uint16_t tag_epoch = (uint16_t)s_plan_gen;
    nc_px_hdr_t *hdr = NULL;
    uint8_t *p = nc_px_ring_begin_ex(s_content.q, &hdr);
    if (p == NULL) {
        s_content.busy++;
        return false;
    }
    bool have = false;
    if (s_content.media_has_pixel && s_content.media_fp != NULL) {
        uint32_t file_frame = 0;
        if (nc_px_pixel_track_frame_at(&s_content.media_track, s_content.media_avail_frames,
                                       s_content.steps_done, &file_frame)) {
            if (s_content.media_prebuf_valid && s_content.media_prebuf != NULL &&
                file_frame == s_content.media_track.start_frame) {
                memcpy(p, s_content.media_prebuf,
                       (size_t)s_content.media_frame_bytes);
                have = true;
            } else {
                const uint64_t off = (uint64_t)file_frame *
                                     (uint64_t)s_content.media_frame_bytes;
                if (off <= (uint64_t)LONG_MAX &&
                    fseek(s_content.media_fp, (long)off, SEEK_SET) == 0 &&
                    fread(p, 1, (size_t)s_content.media_frame_bytes, s_content.media_fp) ==
                        (size_t)s_content.media_frame_bytes) {
                    have = true;
                } else if (!s_content.media_read_err) {
                    s_content.media_read_err = true;
                    ESP_LOGW(TAG, "pixel track 讀取失敗：%s frame=%u → 之後出黑格",
                             s_content.media_track.file, (unsigned)file_frame);
                }
            }
        }
    }
    if (!have) {
        memset(p, 0, (size_t)s_content.px * NC_PX_BPP);
    }
    if (s_content.canvas != NULL) {                  // 凍結影格鏡像
        memcpy(s_content.canvas, p, (size_t)s_content.px * NC_PX_BPP);
    }
    if (!ring_commit_slot(hdr, tag_mode, tag_step, tag_epoch)) {
        nc_pipe_stats_full();
        return false;
    }
    if (s_snap_wanted) {
        snapshot_publish(p, s_content.px, s_content.commits);
        s_snap_wanted = false;
    }
    // 下一格 deadline 跟原本 grid；若已經遲超過一個 period（例如 IO 慢），
    // 重排而唔連續爆追（audio 牆鐘唔會突然被超前）。
    if (s_content.media_period_us > 0) {
        const int64_t now = esp_timer_get_time();
        int64_t next = s_content.media_next_us + (int64_t)s_content.media_period_us;
        if (next <= now) {
            next = now + (int64_t)s_content.media_period_us;
        }
        s_content.media_next_us = next;
    }
    return true;
}

// 凍結（pause／stop）：唔再食 effect frame，每 20 ms 重交最後一格 canvas，
// 令燈保持靜止（唔會熄燈）。effect 任務自身會因為冇人 ack 而停產，相位凍結。
static bool content_frame_freeze(void)
{
    if (s_content.q == NULL || s_content.canvas == NULL || s_content.px == 0) {
        return false;
    }
    nc_px_hdr_t *hdr = NULL;
    uint8_t *p = nc_px_ring_begin_ex(s_content.q, &hdr);
    if (p == NULL) {
        s_content.busy++;
        return false;
    }
    memcpy(p, s_content.canvas, (size_t)s_content.px * NC_PX_BPP);
    if (hdr != NULL) {
        hdr->ts_us = (uint32_t)esp_timer_get_time();
        const bool tag_ok = s_content.ready && !s_content.fallback &&
                            s_content.mode_tag != 0;
        hdr->gen = tag_ok ? (uint16_t)s_plan_gen : 0;
        hdr->src = NC_PX_SRC_BUILTIN;
        hdr->flags = 0;
        hdr->drops = s_content.busy;
        hdr->mode = tag_ok ? s_content.mode_tag : NC_PX_MODE_NONE;
        hdr->step = tag_ok ? (uint16_t)s_content.steps_done : NC_PX_STEP_NONE;
    }
    nc_px_ring_commit(s_content.q);
    s_content.commits++;
    if (s_snap_wanted) {                 // 0xF06B：凍結時都要出到最後一格
        snapshot_publish(s_content.canvas, s_content.px, s_content.commits);
        s_snap_wanted = false;
    }
    return true;
}
// 一幀：ready → 四層合成；唔 ready → 黑（fallback）。
static bool content_frame_once(void)
{
    if (s_content.q == NULL) {
        return false;
    }
    if (nc_px_mode_last_dropped() > 0) {
        ESP_LOGW(TAG, "mode 解析：丟棄 %u 條 entry（第一條 effect=%s）",
                 (unsigned)nc_px_mode_last_dropped(), nc_px_mode_last_dropped_name());
    }
    if (s_content.ready && s_content.media_mode) {
        return content_frame_media();          // pixel.tracks／media-only：唔食 effect frame
    }
    if (s_content.ready && s_content.layout.njobs > 0) {
        // pair 逐格消化 effect 的 frame（按 seq 次序）：唔會跳格。
        // 舊版用 nc_pipe_effect_copy()（永遠最新）→ 較舊那格會被 ack 順手釋放、
        // 永遠冇畫過（eff 係 pair 的 2 倍）。2026-12-01 用家定案：一格都唔可以跳。
        if (!nc_pipe_effect_copy_next(&s_eff_frame, s_last_eff_seq)) {
            return false;                 // 未有新 frame（plan 未齊／effect 未出）
        }
        if (s_eff_frame.plan_gen != s_plan_gen) {
            return false;                 // plan 剛換，effect 未趕上
        }
        // Ring tag：實際 layout mode + 下一個視覺幀的 1-based step。
        // 4 子幀共用同一個 tag；成功 commit 完整一幀後才由 loop 加 steps_done。
        const uint16_t tag_mode = (s_content.mode_tag != 0)
                                      ? s_content.mode_tag : NC_PX_MODE_NONE;
        const uint16_t tag_step = (uint16_t)(s_content.steps_done + 1u);
        const uint16_t tag_epoch = (uint16_t)s_plan_gen;
        // 32-bit µs 絕對值每 71.58 分鐘 wrap；用 signed 差值（同一刻只會細）。
        const uint32_t t_now_us = (uint32_t)esp_timer_get_time();
        const int32_t lat_d = (int32_t)(t_now_us - s_eff_frame.t_pub_us);
        const uint32_t lat_us = (lat_d > 0) ? (uint32_t)lat_d : 0u;
#if CONFIG_NETCORE_PIXEL_SUBFRAMES > 1
        const uint32_t ns = (uint32_t)CONFIG_NETCORE_PIXEL_SUBFRAMES;
        uint32_t apply_us = 0, white_us = 0, commit_us = 0, clear_us = 0;
        const int64_t t_all0 = esp_timer_get_time();
        if (s_eff_frame.seq != s_sf_seq) {
            s_sf_seq = s_eff_frame.seq;
            s_sf_done = 0;                 // 新視覺幀：由第一個子幀開始
        }
        for (uint32_t sf = s_sf_done; sf < ns; sf++) {
            nc_px_hdr_t *hp = NULL;
            uint8_t *sp = nc_px_ring_begin_ex(s_content.q, &hp);
            if (sp == NULL) {
                nc_pipe_stats_full();
                return false;             // 環滿：已 commit 的子幀照用，下一輪再試
            }
            // 唔使成格 clear：layout 的每個 write（r/g/b/w/ww/rgb/rgbw）現在都會
            // 完整寫齊 4 個通道（單通道會把其餘設 0），所以環格重用都唔會殘留。
            const int64_t tc0 = esp_timer_get_time();
            if (nc_px_layout_needs_clear(&s_content.layout)) {
                memset(sp, 0, (size_t)s_content.px * 4u);
            }
            const int64_t tc1 = esp_timer_get_time();
            clear_us += (uint32_t)(tc1 - tc0);
            const int64_t t0 = esp_timer_get_time();
            nc_px_layout_apply_dither(&s_content.layout,
                                      (uint16_t *const *)s_eff_frame.vals,
                                      sp, (uint8_t)ns, (uint8_t)sf, s_content.commits);
            const int64_t t1 = esp_timer_get_time();
            white_mix(sp, s_content.px, s_content.white);
            if (s_content.canvas != NULL) {              // 凍結影格鏡像
                memcpy(s_content.canvas, sp, (size_t)s_content.px * NC_PX_BPP);
            }
            const int64_t t2 = esp_timer_get_time();
            if (!ring_commit_slot(hp, tag_mode, tag_step, tag_epoch)) {
                nc_pipe_stats_full();
                return false;
            }
            s_sf_done = sf + 1;             // 環滿重試時由呢度續，唔會重交
            const int64_t t3 = esp_timer_get_time();
            apply_us += (uint32_t)(t1 - t0);
            white_us += (uint32_t)(t2 - t1);
            commit_us += (uint32_t)(t3 - t2);
            if (sf == 0 && s_snap_wanted) {
                snapshot_publish(sp, s_content.px, s_content.commits);
                s_snap_wanted = false;
            }
        }
        (void)t_all0;
        s_sf_done = 0;                     // 四個子幀交齊
        nc_pipe_stats_pair(clear_us, apply_us, white_us, commit_us, lat_us);
#else
        nc_px_hdr_t *hdr = NULL;
        uint8_t *p = nc_px_ring_begin_ex(s_content.q, &hdr);
        if (p == NULL) {
            nc_pipe_stats_full();
            return false;                 // 環滿：下 tick 再試
        }
        // 清格：**唔再每幀**。excl layout（每個 px 一個 writer）根本唔使清；
        // 有重疊（rainbow r/g/b 疊同一 px）只寫自己嗰個 byte，所以每格要清一次——
        // 但係「換 layout 之後清一次」就夠（layout 是靜態的，唔會被寫的通道永遠係 0）。
        const int64_t clr0 = esp_timer_get_time();
        if (nc_px_layout_needs_clear(&s_content.layout)) {
            const int slot = nc_px_ring_slot_of(s_content.q, p);
            if (slot >= 0 && slot < NC_PX_MAX_SLOTS && s_cleared_gen[slot] != s_plan_gen) {
                memset(p, 0, (size_t)s_content.px * 4u);
                s_cleared_gen[slot] = s_plan_gen;
            }
        }
        const int64_t clr1 = esp_timer_get_time();
        const int64_t a0 = clr1;          // apply 唔再包住 memset（量法陷阱 §7.548）
#if CONFIG_NETCORE_PIXEL_APPLY_PIPE
        s_pipe.l = &s_content.layout;
        s_pipe.nflat = s_content.layout.nflat;
        if (!px_pipe_apply(p))
#endif
        {
            nc_px_layout_apply(&s_content.layout, s_eff_frame.vals, p);
        }
        const int64_t a1 = esp_timer_get_time();
        white_mix(p, s_content.px, s_content.white);
        if (s_content.canvas != NULL) {                  // 凍結影格鏡像
            memcpy(s_content.canvas, p, (size_t)s_content.px * NC_PX_BPP);
        }
        const int64_t w1 = esp_timer_get_time();
        if (!ring_commit_slot(hdr, tag_mode, tag_step, tag_epoch)) {
            nc_pipe_stats_full();
            return false;
        }
        const int64_t c1 = esp_timer_get_time();
        nc_pipe_stats_pair((uint32_t)(clr1 - clr0), (uint32_t)(a1 - a0), (uint32_t)(w1 - a1),
                           (uint32_t)(c1 - w1), lat_us);
        if (s_snap_wanted) {
            snapshot_publish(p, s_content.px, s_content.commits);
            s_snap_wanted = false;
        }
#endif
        s_last_eff_seq = s_eff_frame.seq;
        nc_pipe_effect_ack(s_eff_frame.seq);   // effect 可以重用該 slot
        return true;
    }
    // fallback：填黑。直接寫環的 payload（唔需要 canvas）。
    nc_px_hdr_t *hdr = NULL;
    uint8_t *p = nc_px_ring_begin_ex(s_content.q, &hdr);
    if (p == NULL) {
        s_content.busy++;
        return false;
    }
    memset(p, 0, (size_t)s_content.px * NC_PX_BPP);
    if (hdr != NULL) {
        hdr->ts_us = (uint32_t)esp_timer_get_time();
        hdr->gen = 0;
        hdr->src = NC_PX_SRC_BUILTIN;
        hdr->flags = NC_PX_F_CLEAR;
        hdr->drops = s_content.busy;
        hdr->mode = NC_PX_MODE_NONE;
        hdr->step = NC_PX_STEP_NONE;
    }
    nc_px_ring_commit(s_content.q);
    s_content.commits++;
    snapshot_publish(NULL, s_content.px, s_content.commits);   // 快照 = 黑
    return true;
}

static void content_prepare_next(void);
static void content_restart_current(void);
static esp_err_t content_swap_next(const nc_px_mode_t *mode);
// reload 揀 mode 用（模式表喺 pixel asset；生命週期仍由 content 擁有）。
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

static void content_set_fallback(const char *why)
{
    media_close();                    // 收 pixel track 檔；media 模式唔再出幀
    s_content.ready = false;
    s_content.fallback = true;
    s_content.mode_tag = 0;
    s_content.steps_done = 0;
    s_content.steps_total = 0;
    if (s_content.canvas != NULL && s_content.px != 0) {
        memset(s_content.canvas, 0, (size_t)s_content.px * NC_PX_BPP);
    }
    snprintf(s_content.fallback_why, sizeof(s_content.fallback_why), "%s",
             (why != NULL) ? why : "?");
    nc_content_note_fallback();        // mode manager 同步（0x3103／UI 老實回 0）
    ESP_LOGW(TAG, "%s → fallback：每幀填黑（render 會顯示黑；開機照常）", why);
}

// 清「預建下一張」的狀態：next_layout／next_assets／next_mode_name_id／名字。
// reload 之前一定要叫：next_layout 的 aprog[].asset 指向舊 assets 表，舊表一 clear
// 就 dangling；而且 reload 之後唔可以再 swap 舊預建 layout。
static void content_next_reset(void)
{
    nc_px_layout_free(&s_content.next_layout);
    s_content.next_ready = false;
    s_content.next_mode_name_id = NC_PX_NAME_DICT_BAD_ID;
    s_content.next_map_name_id = NC_PX_NAME_DICT_BAD_ID;
    s_content.next_mode_name[0] = '\0';
    s_content.next_map_name[0] = '\0';
    s_content.next_us = 0;
    s_content.next_why = 0;
    s_content.next_key = 0;
    if (s_content.next_assets != NULL) {
        s_content.next_assets->n = 0;      // 只清內容（表頭留住俾下次預建 realloc）
    }
}

static void content_state_reset(void)
{
    media_close();
    if (s_content.canvas != NULL) {
        heap_caps_free(s_content.canvas);
        s_content.canvas = NULL;
    }
    if (s_content.media_prebuf != NULL) {
        heap_caps_free(s_content.media_prebuf);
        s_content.media_prebuf = NULL;
    }
    s_content.media_prebuf_valid = false;
    s_content.ready = false;
    s_content.fallback = false;
    s_content.q = NULL;
    s_content.px = 0;
    s_content.step = 0;
    s_content.mode_tag = 0;
    s_content.steps_done = 0;
    s_content.steps_total = 0;
    s_content.white = 0;
    s_content.commits = 0;
    s_content.busy = 0;
    nc_px_layout_free(&s_content.layout);
    content_next_reset();
    if (s_content.assets != NULL) {
        s_content.assets->n = 0;
    }
    s_content.mode_name[0] = '\0';
    s_content.map_name[0] = '\0';
    s_content.pixel_dir[0] = '\0';
    s_plan_gen = 0;
    s_last_eff_seq = 0;
    s_sf_seq = 0;
    s_sf_done = 0;
    s_content.last_valid = false;
    s_content.last_px = 0;
    s_content.last_seq = 0;
    s_content.fallback_why[0] = '\0';
    nc_content_note_paint_ready(false);
}

// mode 的 mapping 欄 → map；空／搵唔到 → 用第一條 entry 的 group 前綴；
// 仍然搵唔到 → map 表第一個。全部搵唔到回 NULL。
static const nc_px_map_t *select_map(const nc_px_mode_t *mode)
{
    const nc_px_map_tbl_t *maps = nc_px_map_table();
    const nc_px_map_t *map = NULL;

    if (mode->mapping_id != NC_PX_NAME_DICT_BAD_ID) {
        map = nc_px_map_find_id(mode->mapping_id);
        if (map == NULL) {
            ESP_LOGW(TAG, "mode %s 的 mapping 搵唔到（id=%u）",
                     nc_px_name_dict_global_str(mode->name_id), (unsigned)mode->mapping_id);
        }
    }
    if (map == NULL && mode->map_id != NC_PX_NAME_DICT_BAD_ID) {
        map = nc_px_map_find_id(mode->map_id);
    }
    if (map == NULL && maps != NULL && maps->n > 0) {
        map = &maps->item[0];
        ESP_LOGW(TAG, "唔到對應 map → 用 map 表第一個（%s）",
                 nc_px_name_dict_global_str(map->name_id));
    }
    return map;
}

// 呢個 mode 的 LED 輸出來自 pixel.tracks（raw .bin）或完全冇 map（video／audio-only）：
// paint 唔行 layout／effect 路徑，改為 media 路徑（讀 .bin 或每幀黑格）。
// map＋video／audio（冇 pixel track）照舊行 map 路徑，只係 steps_total 由 media 延長。
static bool mode_is_media_output(const nc_px_mode_t *mode)
{
    if (mode == NULL) {
        return false;
    }
    if (mode->npixel_tracks > 0) {
        return true;                     // parser 保證 pixel.tracks 同 map 二選一
    }
    return mode->nentry == 0 &&
           (mode->nvideo_tracks > 0 || mode->naudio_tracks > 0);
}

// plan 只需要 mode 引用到的 asset；production 按 entry 數動態配置。
// asset 表本身係 sw/pixel 的私有表，只公開 find/at，所以在這裡建一份小表。
// 按 entry 數配置（distinct 效果一定 ≤ entry 數），所以冇固定上限，
// 亦唔會靜靜 drop 第 33 個效果。
static esp_err_t build_asset_tbl_into(nc_px_asset_tbl_t *dst, const nc_px_mode_t *mode)
{
    dst->n = 0;
    if (nc_px_asset_tbl_reserve(dst, (uint16_t)(mode->nentry ? mode->nentry : 1u)) != ESP_OK) {
        return ESP_ERR_NO_MEM;
    }
    for (uint32_t i = 0; i < mode->nentry; i++) {
        uint32_t eid = mode->entry[i].effect_id;
        if (eid == NC_PX_NAME_DICT_BAD_ID && mode->entry[i].effect != NULL) {
            eid = nc_px_name_dict_global_intern(mode->entry[i].effect,
                                                strlen(mode->entry[i].effect));
        }
        const nc_px_asset_t *a = nc_px_asset_find_id(eid);
        if (a == NULL) {
            continue;                     // 未知 effect：plan 會記入 skipped
        }
        bool dup = false;
        for (uint16_t k = 0; k < dst->n; k++) {
            if (dst->item[k].name_id == a->name_id) {
                dup = true;
                break;
            }
        }
        if (dup) {
            continue;
        }
        dst->item[dst->n++] = *a;
    }
    return ESP_OK;
}

// ── 統一 cache dictionary：layout/mode entry 管理 ───────────────────────
static const nc_px_mode_t *layout_mode_by_id(uint32_t id)
{
    const nc_px_mode_tbl_t *t = nc_px_mode_table();
    if (t == NULL) {
        return NULL;
    }
    for (uint32_t i = 0; i < t->n; i++) {
        if ((uint32_t)t->item[i].id == id) {
            return &t->item[i];
        }
    }
    return NULL;
}

// MODE entry：mode_id → name_id／mapping_id／assets_hash／layout content key。
// 屬性冇變就唔重寫字典（incremental）。
static bool layout_dict_mode_upsert(const nc_px_mode_t *m, uint32_t assets_fp,
                                    uint32_t layout_key)
{
    if (!nc_cache_dict_ready() || m == NULL) {
        return false;
    }
    const nc_cache_dict_entry_t *cur = nc_cache_dict_find(NC_CACHE_KIND_MODE, (uint32_t)m->id);
    if (cur != NULL && cur->source_fp == m->hash && cur->state == NC_CACHE_TBL_VALID &&
        cur->owner == NC_CACHE_TBL_OWNER_MODE &&
        cur->attr[NC_CACHE_MODE_ATTR_NAME_ID] == m->name_id &&
        cur->attr[NC_CACHE_MODE_ATTR_MAPPING_ID] == m->mapping_id &&
        cur->attr[NC_CACHE_MODE_ATTR_ASSETS_FP] == assets_fp &&
        cur->attr[NC_CACHE_MODE_ATTR_LAYOUT_KEY] == layout_key &&
        cur->payload[0] == '\0') {
        return true;
    }
    nc_cache_dict_entry_t e;
    memset(&e, 0, sizeof e);
    e.kind = NC_CACHE_KIND_MODE;
    e.id = (uint32_t)m->id;
    e.owner = NC_CACHE_TBL_OWNER_MODE;
    e.flags = NC_CACHE_F_DYNAMIC | NC_CACHE_F_DERIVED;
    e.state = NC_CACHE_TBL_VALID;
    e.source_fp = m->hash;
    e.attr[NC_CACHE_MODE_ATTR_NAME_ID] = m->name_id;
    e.attr[NC_CACHE_MODE_ATTR_MAPPING_ID] = m->mapping_id;
    e.attr[NC_CACHE_MODE_ATTR_ASSETS_FP] = assets_fp;
    e.attr[NC_CACHE_MODE_ATTR_LAYOUT_KEY] = layout_key;
    return nc_cache_dict_upsert(&e);
}

// LAYOUT entry：mode_id → layout_<id:04x>.ncst（content key 存 source_fp／header）。
static bool layout_dict_layout_upsert(uint32_t mode_id, uint32_t key, const char *payload)
{
    if (!nc_cache_dict_ready()) {
        return false;
    }
    char def[NC_CACHE_DICT_PAYLOAD_MAX];
    if (payload == NULL || payload[0] == '\0') {
        if (!nc_px_layout_cache_payload_name(mode_id, def, sizeof def)) {
            return false;
        }
        payload = def;
    }
    const nc_cache_dict_entry_t *cur = nc_cache_dict_find(NC_CACHE_KIND_LAYOUT, mode_id);
    if (cur != NULL && cur->source_fp == key && cur->state == NC_CACHE_TBL_VALID &&
        cur->payload_ver == NC_PX_LAYOUT_CACHE_VER && strcmp(cur->payload, payload) == 0) {
        return true;
    }
    nc_cache_dict_entry_t e;
    memset(&e, 0, sizeof e);
    e.kind = NC_CACHE_KIND_LAYOUT;
    e.id = mode_id;
    e.owner = NC_CACHE_TBL_OWNER_PIXEL_PAINT;
    e.flags = NC_CACHE_F_DYNAMIC | NC_CACHE_F_DERIVED | NC_CACHE_F_EVICTABLE;
    e.state = NC_CACHE_TBL_VALID;
    e.payload_ver = (uint8_t)NC_PX_LAYOUT_CACHE_VER;
    e.source_fp = key;
    snprintf(e.payload, sizeof e.payload, "%s", payload);
    return nc_cache_dict_upsert(&e);
}

// 新 layout cache full path：/data/cache/layout_<mode_id:04x>.ncst。
static bool layout_cache_path(uint32_t mode_id, char *out, size_t cap)
{
    char name[NC_CACHE_DICT_PAYLOAD_MAX];
    if (!nc_px_layout_cache_payload_name(mode_id, name, sizeof name)) {
        return false;
    }
    return cache_join(out, cap, NC_CACHE_ROOT, name);
}

// 任何 layout_*.ncst（包括舊版未補零 layout_1.ncst／非 canonical 名）：
// cleanup 要清走；只有 canonical 4 位 hex 名會由 dictionary 保留。
static bool layout_cache_name_like(const char *fn)
{
    const size_t nl = (fn != NULL) ? strlen(fn) : 0;
    return nl > 12u && strncmp(fn, "layout_", 7) == 0 &&
           strcmp(fn + nl - 5, ".ncst") == 0;
}

static void layout_cache_legacy_sweep(void)
{
    char cdir[96];
    (void)snprintf(cdir, sizeof(cdir), "%s", NC_CACHE_ROOT);
    DIR *d = opendir(cdir);
    if (d == NULL) {
        return;
    }
    struct dirent *de;
    uint32_t removed = 0;
    while ((de = readdir(d)) != NULL) {
        const char *fn = de->d_name;
        const size_t nl = strlen(fn);
        const size_t ol = sizeof(LAYOUT_CACHE_OLD) - 1;
        const bool legacy_ext = (nl > ol && strcmp(fn + nl - ol, LAYOUT_CACHE_OLD) == 0);
        const bool legacy_key = nc_px_layout_cache_file_key(fn, NULL);
        // dict 未 ready 時只清 legacy／非 canonical layout 名；canonical layout_*.ncst
        // 保留，apply 仍可按 path＋header key 重用（唔好因為一時 OOM 全部重建）。
        const bool layout_like = layout_cache_name_like(fn);
        const bool old_layout = layout_like && !nc_px_layout_cache_payload_mode(fn, NULL);
        if (!legacy_ext && !legacy_key && !old_layout) {
            continue;
        }
        char path[192];
        if (cache_join(path, sizeof(path), cdir, fn) && unlink(path) == 0) {
            nc_cache_tbl_forget_file(path);
            removed++;
        }
    }
    closedir(d);
    if (removed > 0) {
        ESP_LOGI(TAG, "cache 清理：刪走 %u 個舊 layout／legacy 檔", (unsigned)removed);
    }
}

// 按 dictionary  reconcile 目前 mode 的 MODE／LAYOUT entries，並掃走 orphan／legacy：
//   · modes==0／px==0 → 全部 LAYOUT／MODE entries＋layout payload 清走；
//   · mode 刪除／內容 key 變 → 對應 entry 移除（payload 用同一個 mode_id 路徑，
//     唔會再出現多個 content-key 檔）；
//   · layout_*.ncst 唔屬於任何有效 entry／唔係 canonical 4 位 hex（例如舊
//     layout_1.ncst）→ 刪走；舊 <8hex>.ncc／*.layout → 刪走。
// 呼叫時機：content_start／content_reload（所有 early-return 前）／prebuild。
static void layout_cache_cleanup_current(void)
{
    if (!nc_cache_dict_ready()) {
        layout_cache_legacy_sweep();
        return;
    }
    const nc_px_mode_tbl_t *modes = nc_px_mode_table();
    const bool any = (modes != NULL && modes->n > 0 && s_content.px != 0);

    uint32_t *valid_ids = NULL;
    uint32_t *valid_keys = NULL;
    uint32_t nvalid = 0;
    nc_px_asset_tbl_t *tmp = NULL;
    if (any) {
        if (modes->n > 0) {
            valid_ids = (uint32_t *)malloc((size_t)modes->n * sizeof(*valid_ids));
            valid_keys = (uint32_t *)malloc((size_t)modes->n * sizeof(*valid_keys));
        }
        tmp = nc_px_asset_tbl_alloc(0);
        for (uint32_t mi = 0; mi < modes->n; mi++) {
            const nc_px_mode_t *m = &modes->item[mi];
            if (mode_is_media_output(m)) {
                continue;               // media 模式冇 layout cache：唔計 valid、唔 warn
            }
            const nc_px_map_t *map = select_map(m);
            uint32_t assets_fp = 0;
            uint32_t key = 0;
            if (map != NULL && tmp != NULL && build_asset_tbl_into(tmp, m) == ESP_OK) {
                assets_fp = nc_px_layout_assets_hash(tmp);
                key = nc_px_layout_cache_key(m->hash, map->hash, s_content.px, assets_fp);
            } else {
                ESP_LOGW(TAG, "cache 清理：mode %s 計唔到 layout key（%s）",
                         (m->name != NULL) ? m->name : "?",
                         (map == NULL) ? "冇 map" : "asset 表建唔起");
            }
            (void)layout_dict_mode_upsert(m, assets_fp, key);
            if (key != 0 && valid_ids != NULL && valid_keys != NULL) {
                valid_ids[nvalid] = (uint32_t)m->id;
                valid_keys[nvalid] = key;
                nvalid++;
            }
        }
    }

    /* MODE entries：刪走已經唔存在嘅 mode id。 */
    for (uint32_t i = 0; i < nc_cache_dict_count_kind(NC_CACHE_KIND_MODE); ) {
        const nc_cache_dict_entry_t *e = nc_cache_dict_at_kind(NC_CACHE_KIND_MODE, i);
        if (e == NULL) {
            break;
        }
        if (layout_mode_by_id(e->id) == NULL) {
            if (!nc_cache_dict_remove(NC_CACHE_KIND_MODE, e->id, false)) {
                ESP_LOGW(TAG, "cache 清理：刪 MODE/%u 失敗", (unsigned)e->id);
                i++;
            }
        } else {
            i++;
        }
    }

    /* LAYOUT entries：只保留「mode 仍在 + content key 對得上 + payload 存在」。 */
    uint32_t removed = 0;
    for (uint32_t i = 0; i < nc_cache_dict_count_kind(NC_CACHE_KIND_LAYOUT); ) {
        const nc_cache_dict_entry_t *e = nc_cache_dict_at_kind(NC_CACHE_KIND_LAYOUT, i);
        if (e == NULL) {
            break;
        }
        bool keep = false;
        uint32_t mid = e->id;
        char expect[NC_CACHE_DICT_PAYLOAD_MAX];
        if (nc_px_layout_cache_payload_name(mid, expect, sizeof expect)) {
            for (uint32_t k = 0; k < nvalid; k++) {
                if (valid_ids[k] == mid && valid_keys[k] == e->source_fp &&
                    strcmp(e->payload, expect) == 0) {
                    char full[192];
                    struct stat st;
                    if (cache_join(full, sizeof(full), NC_CACHE_ROOT, expect) &&
                        stat(full, &st) == 0 && S_ISREG(st.st_mode)) {
                        keep = true;
                    }
                    break;
                }
            }
        }
        if (keep) {
            i++;
        } else {
            if (nc_cache_dict_remove(NC_CACHE_KIND_LAYOUT, mid, true)) {
                removed++;
            } else {
                ESP_LOGW(TAG, "cache 清理：刪 LAYOUT/%u 失敗", (unsigned)mid);
                i++;
            }
        }
    }

    /* 掃目錄：legacy <8hex>.ncc／*.layout；唔屬於有效 dictionary entry 嘅 layout_*.ncst。 */
    {
        char cdir[96];
        (void)snprintf(cdir, sizeof(cdir), "%s", NC_CACHE_ROOT);
        DIR *d = opendir(cdir);
        if (d != NULL) {
            struct dirent *de;
            while ((de = readdir(d)) != NULL) {
                const char *fn = de->d_name;
                const size_t nl = strlen(fn);
                const size_t ol = sizeof(LAYOUT_CACHE_OLD) - 1;
                const bool legacy_ext = (nl > ol && strcmp(fn + nl - ol, LAYOUT_CACHE_OLD) == 0);
                const bool legacy_key = nc_px_layout_cache_file_key(fn, NULL);
                uint32_t mid = 0;
                const bool new_layout = nc_px_layout_cache_payload_mode(fn, &mid);
                const bool layout_like = layout_cache_name_like(fn);
                if (!legacy_ext && !legacy_key && !layout_like) {
                    continue;
                }
                bool keep = false;
                if (new_layout) {
                    const nc_cache_dict_entry_t *e =
                        nc_cache_dict_find(NC_CACHE_KIND_LAYOUT, mid);
                    if (e != NULL && strcmp(e->payload, fn) == 0 && layout_mode_by_id(mid) != NULL) {
                        keep = true;
                    }
                }
                if (keep) {
                    continue;
                }
                char path[192];
                if (cache_join(path, sizeof(path), cdir, fn) && unlink(path) == 0) {
                    nc_cache_tbl_forget_file(path);
                    removed++;
                }
            }
            closedir(d);
        }
    }
    free(valid_ids);
    free(valid_keys);
    if (tmp != NULL) {
        nc_px_asset_tbl_free(tmp);
    }
    if (removed > 0 || !any) {
        ESP_LOGI(TAG, "cache 清理：layout 刪走 %u 個檔（有效 mode=%u、MODE=%u、LAYOUT=%u）",
                 (unsigned)removed, (unsigned)nvalid,
                 (unsigned)nc_cache_dict_count_kind(NC_CACHE_KIND_MODE),
                 (unsigned)nc_cache_dict_count_kind(NC_CACHE_KIND_LAYOUT));
    }
}

#if CONFIG_NETCORE_PIXEL_APPLY_PIPE
// ── flat 表 chunk 預取：core0 worker 做 PSRAM→internal memcpy ──

static void pipe_worker(void *arg)
{
    pipe_ctx_t *c = (pipe_ctx_t *)arg;
    while (1) {
        if (xSemaphoreTake(c->kick, portMAX_DELAY) != pdTRUE) {
            break;
        }
        if (c->stop) {
            break;
        }
        const uint32_t nch = (c->nflat + c->epc - 1u) / c->epc;
        for (uint32_t i = 0; i < nch; i++) {
            const uint32_t slot = i % PIPE_BUFS;
            xSemaphoreTake(c->free_s[slot], portMAX_DELAY);
            uint32_t cnt = c->epc;
            if (i * c->epc + cnt > c->nflat) {
                cnt = c->nflat - i * c->epc;
            }
            memcpy(c->buf[slot], (const uint8_t *)c->l->flat + (size_t)i * c->epc * 6u,
                   (size_t)cnt * 6u);
            xSemaphoreGive(c->full[slot]);
        }
    }
    vTaskDelete(NULL);
}

static bool pipe_start(void)
{
    if (s_pipe.ready) {
        return true;
    }
    memset(&s_pipe, 0, sizeof(s_pipe));
    s_pipe.epc = (PIPE_CHUNK_KB * 1024u) / 6u;
    s_pipe.bytes = s_pipe.epc * 6u;
    s_pipe.kick = xSemaphoreCreateBinary();
    if (s_pipe.kick == NULL) {
        return false;
    }
    for (uint32_t i = 0; i < PIPE_BUFS; i++) {
        s_pipe.buf[i] = (uint8_t *)heap_caps_malloc(s_pipe.bytes,
                                                    MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
        s_pipe.full[i] = xSemaphoreCreateBinary();
        s_pipe.free_s[i] = xSemaphoreCreateBinary();
        if (s_pipe.buf[i] == NULL || s_pipe.full[i] == NULL || s_pipe.free_s[i] == NULL) {
            return false;
        }
        xSemaphoreGive(s_pipe.free_s[i]);
    }
    if (xTaskCreatePinnedToCore(pipe_worker, "pxpipe", 3072, &s_pipe, 2, NULL, 1) != pdPASS) {
        return false;
    }
    s_pipe.ready = true;
    ESP_LOGI(TAG, "apply pipe：%u KB × %u 塊（internal）、worker core0",
             (unsigned)PIPE_CHUNK_KB, (unsigned)PIPE_BUFS);
    return true;
}

static void pipe_stop(void)
{
    if (s_pipe.ready) {
        s_pipe.stop = true;
        xSemaphoreGive(s_pipe.kick);
        s_pipe.ready = false;
    }
}

// 用預取 pipeline 套用目前 layout；失敗就退回直接 apply。
static bool px_pipe_apply(uint8_t *dst)
{
    if (!s_pipe.ready || s_pipe.l == NULL || s_pipe.l->flat == NULL || s_pipe.nflat == 0) {
        return false;
    }
    xSemaphoreGive(s_pipe.kick);
    const uint32_t nch = (s_pipe.nflat + s_pipe.epc - 1u) / s_pipe.epc;
    for (uint32_t i = 0; i < nch; i++) {
        const uint32_t slot = i % PIPE_BUFS;
        if (xSemaphoreTake(s_pipe.full[slot], pdMS_TO_TICKS(50)) != pdTRUE) {
            s_pipe_fail++;
            return false;                  // worker 卡住：退回直接 apply
        }
        uint32_t cnt = s_pipe.epc;
        if (i * s_pipe.epc + cnt > s_pipe.nflat) {
            cnt = s_pipe.nflat - i * s_pipe.epc;
        }
        (void)nc_px_layout_apply_range(s_pipe.l, s_eff_frame.vals, dst, i * s_pipe.epc, cnt);
        xSemaphoreGive(s_pipe.free_s[slot]);
    }
    s_pipe_ok++;
    return true;
}
#endif

// 給目前的 mode 建表（s_content.assets 是這個 mode 專用的）
static esp_err_t build_asset_tbl(const nc_px_mode_t *mode)
{
    return build_asset_tbl_into(s_content.assets, mode);
}

static void log_tree(const char *pixel_dir)
{
    const nc_px_map_tbl_t *maps = nc_px_map_table();
    const nc_px_mode_tbl_t *modes = nc_px_mode_table();
    const nc_px_show_t *show = nc_px_show();
    ESP_LOGI(TAG, "pixel 樹：%s → effects=%d maps=%u modes=%u list=%u",
             pixel_dir, nc_px_asset_count(),
             (maps != NULL) ? (unsigned)maps->n : 0u,
             (modes != NULL) ? (unsigned)modes->n : 0u,
             (show != NULL) ? (unsigned)show->nlist : 0u);
}

// 上傳的前提：FILE_BEGIN 直接 fopen("<path>.part","wb")，唔會 mkdir 父目錄
// （file_action 的行為）。main.c 的 seed_dirs() 只建 /data/pixel 同 /pixel/effects，
// 所以第一次用 Web UI 上傳 map/、modes/ 會 err_write_fail。content 是這些目錄的唯一
// 消費者，就在 on_start 建好（等於 show 自己的初始化）。EEXIST 當成功；失敗只 warn。
static void ensure_pixel_dirs(const char *pixel_dir)
{
    char path[64 + 16];
    static const char *const sub[] = { "map", "modes" };
    for (size_t i = 0; i < sizeof(sub) / sizeof(sub[0]); i++) {
        const int n = snprintf(path, sizeof(path), "%s/%s", pixel_dir, sub[i]);
        if (n <= 0 || (size_t)n >= sizeof(path)) {
            continue;
        }
        if (mkdir(path, 0777) != 0 && errno != EEXIST) {
            ESP_LOGW(TAG, "建目錄 %s 失敗（errno %d）→ 上傳 %s/*.json 可能失敗",
                     path, errno, sub[i]);
        }
    }
}

// 播放期間預建下一個 mode 的 layout＋flat（PSRAM）。成功後 next_ready = true，
// 切換嗰下只係 swap，唔使再 build／讀檔。
static void content_prepare_next(void)
{
    if (s_content.next_ready) {
        return;                        // 已預建好：唔好覆寫 why
    }
    if (!s_content.ready || s_content.px == 0) {
        s_content.next_why = 6;
        return;
    }
    const nc_px_mode_t *m = nc_content_next_preview();
    if (m == NULL) {
        s_content.next_why = 2;
        return;
    }
    if (mode_is_media_output(m)) {
        s_content.next_why = 7;        // media 模式冇 layout 可預建（切到時直接開檔／黑格）
        return;
    }
    if (s_content.next_assets == NULL) {
        s_content.next_assets = (nc_px_asset_tbl_t *)heap_caps_malloc(
            sizeof(nc_px_asset_tbl_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_content.next_assets == NULL) {
            return;
        }
        memset(s_content.next_assets, 0, sizeof(*s_content.next_assets));
    }
    if (build_asset_tbl_into(s_content.next_assets, m) != ESP_OK) {
        s_content.next_why = 3;
        ESP_LOGW(TAG, "預建下一張：%s 效果表失敗",
                 nc_px_name_dict_global_str(m->name_id));
        return;
    }
    const nc_px_map_t *map = select_map(m);
    if (map == NULL) {
        s_content.next_why = 4;
        ESP_LOGW(TAG, "預建下一張：%s 冇 map",
                 nc_px_name_dict_global_str(m->name_id));
        return;
    }
    const int64_t t0 = esp_timer_get_time();
    nc_px_layout_free(&s_content.next_layout);
    const uint32_t ckey = nc_px_layout_cache_key(m->hash, map->hash, s_content.px,
                                                   nc_px_layout_assets_hash(
                                                       s_content.next_assets));
    char cpath[96];
    (void)layout_cache_path((uint32_t)m->id, cpath, sizeof(cpath));
    esp_err_t e = nc_px_layout_load(&s_content.next_layout, cpath, ckey,
                                    s_content.next_assets);
    bool next_from_build = false;
    if (e == ESP_OK && s_content.next_layout.njobs > 0) {
        (void)layout_dict_layout_upsert((uint32_t)m->id, ckey, NULL);
    }
    if (e != ESP_OK || s_content.next_layout.njobs == 0) {
        if (e == ESP_OK) {
            nc_px_layout_free(&s_content.next_layout);
        }
        const nc_px_hw_inv_t inv = { .hw = NC_PX_HW_WS2812, .base = 0, .px = s_content.px };
        e = nc_px_layout_build(m, map, s_content.next_assets, &inv, 1,
                               &s_content.next_layout);
        next_from_build = (e == ESP_OK && s_content.next_layout.njobs > 0);
    }
    if (e != ESP_OK || s_content.next_layout.njobs == 0) {
        nc_px_layout_free(&s_content.next_layout);
        s_content.next_why = 5;
        ESP_LOGW(TAG, "預建下一張：%s 建表失敗（%s、jobs=%u）",
                 nc_px_name_dict_global_str(m->name_id),
                 esp_err_to_name(e), (unsigned)s_content.next_layout.njobs);
        return;
    }
    s_content.next_key = ckey;
    // 只有 runs 多過熱路徑門檻才需要 6 B 表；runs=1（呼吸／純色／新彩虹）時
    // flatify 9,600 px 要 ~38 ms，白白卡住 paint loop（換場抖動的主因）。
    if (s_content.next_layout.nruns > 64u) {
        (void)nc_px_layout_flatify(&s_content.next_layout);
    }
    // 2026-12-02：**runtime 預建唔寫 cache**。
    // 寫 cache 係「下次開機快」的優化，但一次寫入實測 363,024 µs（363 ms，
    // 80 B 的檔也一樣：FAT＋WL 要抹一個 4 KB sector，抹寫期間 cache 停用），
    // 而它卡在 paint loop 裡面 → 每次換場掉 ~18 幀。
    // 開機的 cache_prebuild_missing() 照樣寫（那時未有幀要出）。
    const size_t cache_bytes = nc_px_layout_cache_bytes(&s_content.next_layout);
    if (next_from_build && cache_bytes <= layout_cache_file_max()) {
        ESP_LOGD(TAG, "預建下一張：%u B 唔寫 cache（runtime 寫入 363 ms 會掉幀）",
                 (unsigned)cache_bytes);
    }
    ESP_LOGI(TAG, "預建下一張：%s —— %s（%u us）",
             nc_px_name_dict_global_str(m->name_id),
             next_from_build ? "建表（cache miss）" : "由 cache 讀",
             (unsigned)((esp_timer_get_time() - t0)));
    s_content.next_mode_name_id = m->name_id;
    s_content.next_map_name_id = map->name_id;
    snprintf(s_content.next_mode_name, sizeof(s_content.next_mode_name), "%s",
             nc_px_name_dict_global_str(m->name_id));
    snprintf(s_content.next_map_name, sizeof(s_content.next_map_name), "%s",
             nc_px_name_dict_global_str(map->name_id));
    s_content.next_ready = true;
    s_content.next_why = 1;
    s_content.next_us = (uint32_t)(esp_timer_get_time() - t0);
    ESP_LOGI(TAG, "預建下一張：mode=%s、runs=%u、flat=%u B、%u us",
             nc_px_name_dict_global_str(m->name_id), (unsigned)s_content.next_layout.nruns,
             (unsigned)nc_px_layout_flat_bytes(&s_content.next_layout),
             (unsigned)s_content.next_us);
}

// 2026-12-03：把 mode JSON 的 params 交俾效果（ncm 寫入效果的 params block）。
// 效果未載入時 ncm 自己排隊，載入後補套；呢度只負責「講一次」。
static void apply_mode_params(const nc_px_mode_t *mode)
{
    const nc_px_effect_params_fn_t fn = nc_px_effect_params_hook();
    if (fn == NULL || mode == NULL || mode->nparam == 0) {
        return;
    }
    for (uint32_t i = 0; i < mode->nparam; i++) {
        const char *eff = nc_px_name_dict_global_str(mode->param[i].effect_id);
        const char *key = nc_px_name_dict_global_str(mode->param[i].key_id);
        if (eff != NULL && key != NULL) {
            fn(eff, key, mode->param[i].value);
        }
    }
}

// ring header step 係 uint16_t（0 = STEP_NONE）→ mode 最多 65535 步。layer helper
// 已 clamp；apply 時明示一次（media／效果自然長度超過就會截短，唔會 header wrap）。
static void note_steps_cap(const nc_px_mode_t *mode, uint32_t steps)
{
    if (steps >= NC_PX_MODE_STEPS_MAX) {
        ESP_LOGW(TAG, "mode %s：steps_total=%u 到 16-bit ring step 上限"
                      "（超過 65535 的 media／效果長度已截短；最尾格後收 mode）",
                 nc_px_name_dict_global_str(mode->name_id), (unsigned)steps);
    }
}

// 切換到已預建的下一張：swap layout／assets，唔重建。
static esp_err_t content_swap_next(const nc_px_mode_t *mode)
{
    const int64_t t0 = esp_timer_get_time();
    const uint32_t lkey = s_content.next_key;
    nc_px_layout_free(&s_content.layout);
    s_content.layout = s_content.next_layout;
    memset(&s_content.next_layout, 0, sizeof(s_content.next_layout));
    nc_px_asset_tbl_t *tmp = s_content.assets;
    s_content.assets = s_content.next_assets;
    s_content.next_assets = tmp;
    s_content.map_name_id = s_content.next_map_name_id;
    s_content.mode_name_id = mode->name_id;
    snprintf(s_content.map_name, sizeof(s_content.map_name), "%s", s_content.next_map_name);
    snprintf(s_content.mode_name, sizeof(s_content.mode_name), "%s",
             nc_px_name_dict_global_str(mode->name_id));
    (void)hot_flat_place(&s_content.layout);
    s_content.white = (mode->white > 100) ? 100 : mode->white;
    s_content.step = 0;
    s_content.mode_tag = (uint16_t)(0x0100u | (mode->id & 0xFFu));
    s_content.steps_done = 0;
    s_content.steps_total = nc_px_mode_steps(mode);
    note_steps_cap(mode, s_content.steps_total);
    s_content.ready = true;
    s_content.fallback = false;
    content_next_reset();
    s_last_eff_seq = 0;
    s_sf_seq = 0;
    s_sf_done = 0;
    s_plan_gen++;
    nc_pipe_aprog_publish(s_content.layout.aprog, s_content.layout.naprog, s_plan_gen);
    s_last_apply_us = (uint32_t)(esp_timer_get_time() - t0);
    s_last_swap_us = s_last_apply_us;
    if (lkey != 0) {
        (void)nc_cache_tbl_publish(NC_CACHE_TBL_PX_LAYOUT, NC_CACHE_TBL_OWNER_PIXEL_PAINT,
                                   NC_CACHE_TBL_VALID, lkey, 0, s_last_apply_us,
                                   nc_px_layout_cache_bytes(&s_content.layout));
    }
    apply_mode_params(mode);
    ESP_LOGI(TAG, "換場（預建 swap）：%s、%u us、runs=%u",
             nc_px_name_dict_global_str(mode->name_id),
             (unsigned)s_last_apply_us, (unsigned)s_content.layout.nruns);
    return ESP_OK;
}

// media 模式 apply（pixel.tracks raw .bin 或 video／audio-only；唔行 layout／effect）：
//   · pixel track：開檔＋驗大細係 px×4 B 整數倍；缺失／大細唔啱 → 回錯誤（content fallback）。
//   · start_frame 越界、fread 失敗唔令 apply 失敗：該幀起出黑格（apply 時 log 清楚）。
//   · steps_total = nc_px_mode_steps_avail()：pixel frames==0 用 start_frame..EOF 幀數；
//     video／audio frames==0 自然長度未知（除非 maxF）。apply_done 回報這個實際值。
static esp_err_t content_apply_media_mode(const nc_px_mode_t *mode)
{
    const int64_t t0 = esp_timer_get_time();
    media_close();
    nc_px_layout_free(&s_content.layout);
    if (s_content.assets != NULL) {
        s_content.assets->n = 0;
    }
    content_next_reset();
    if (s_content.canvas != NULL && s_content.px != 0) {
        memset(s_content.canvas, 0, (size_t)s_content.px * NC_PX_BPP);
    }
    const uint32_t frame_bytes = s_content.px * NC_PX_BPP;
    uint32_t avail_frames = 0;
    const nc_px_media_track_t *pt =
        (mode->npixel_tracks > 0) ? &mode->pixel_tracks[0] : NULL;
    if (pt != NULL) {
        FILE *fp = fopen(pt->file, "rb");
        if (fp == NULL) {
            ESP_LOGW(TAG, "pixel track 開唔到：%s（errno=%d）→ apply 失敗",
                     pt->file, errno);
            return ESP_ERR_NOT_FOUND;
        }
        uint32_t file_frames = 0;
        esp_err_t ge = ESP_ERR_INVALID_SIZE;
        if (fseek(fp, 0, SEEK_END) != 0) {
            ESP_LOGW(TAG, "pixel track fseek 失敗：%s（errno=%d）→ apply 失敗",
                     pt->file, errno);
        } else {
            const long sz = ftell(fp);
            if (sz <= 0) {
                ESP_LOGW(TAG, "pixel track 空檔／ftell 失敗：%s（sz=%ld）→ apply 失敗",
                         pt->file, sz);
            } else {
                ge = nc_px_pixel_track_geometry((uint64_t)sz, s_content.px,
                                                pt->start_frame, &file_frames, &avail_frames);
                if (ge != ESP_OK) {
                    ESP_LOGW(TAG, "pixel track 大細唔啱：%s = %ld B，px=%u 每幀要 %u B"
                                  "（大細要係整數倍）→ apply 失敗",
                             pt->file, sz, (unsigned)s_content.px, (unsigned)frame_bytes);
                }
            }
        }
        if (ge != ESP_OK) {
            (void)fclose(fp);
            return ESP_ERR_INVALID_SIZE;
        }
        if (pt->start_frame >= file_frames) {
            ESP_LOGW(TAG, "pixel track %s：start_frame=%u ≥ file_frames=%u → 全黑（超出 EOF）",
                     pt->file, (unsigned)pt->start_frame, (unsigned)file_frames);
        } else if (pt->frames > 0 && pt->frames > avail_frames) {
            ESP_LOGW(TAG, "pixel track %s：frames=%u > 可用 %u → 尾段黑格",
                     pt->file, (unsigned)pt->frames, (unsigned)avail_frames);
        }
        snprintf(s_content.media_track.file, sizeof(s_content.media_track.file), "%s",
                 pt->file);
        s_content.media_track.start_frame = pt->start_frame;
        s_content.media_track.delay_frames = pt->delay_frames;
        s_content.media_track.frames = pt->frames;
        s_content.media_frame_bytes = frame_bytes;
        s_content.media_file_frames = file_frames;
        s_content.media_avail_frames = avail_frames;
        s_content.media_fp = fp;
        s_content.media_has_pixel = true;
        s_content.media_read_err = false;
        // prepare barrier：apply 期間先讀定「delay 之後第一格有內容」那格；
        // 時間軸 release 後第一格直接用 prebuf，唔使等 FAT read。
        s_content.media_prebuf_valid = false;
        if (s_content.media_prebuf != NULL) {
            uint32_t file_frame = 0;
            if (nc_px_pixel_track_frame_at(&s_content.media_track,
                                           s_content.media_avail_frames,
                                           s_content.media_track.delay_frames,
                                           &file_frame)) {
                const uint64_t off = (uint64_t)file_frame *
                                     (uint64_t)s_content.media_frame_bytes;
                if (off <= (uint64_t)LONG_MAX &&
                    fseek(fp, (long)off, SEEK_SET) == 0 &&
                    fread(s_content.media_prebuf, 1,
                          (size_t)s_content.media_frame_bytes, fp) ==
                        (size_t)s_content.media_frame_bytes) {
                    s_content.media_prebuf_valid = true;
                } else {
                    ESP_LOGW(TAG, "pixel track 首格 pre-read 失敗：%s frame=%u（開始後再讀）",
                             pt->file, (unsigned)file_frame);
                }
            }
        }
    }
    const uint32_t steps = nc_px_mode_steps_avail(mode, avail_frames);
    note_steps_cap(mode, steps);

    s_content.map_name_id = NC_PX_NAME_DICT_BAD_ID;
    s_content.map_name[0] = '\0';
    s_content.mode_name_id = mode->name_id;
    snprintf(s_content.mode_name, sizeof(s_content.mode_name), "%s",
             nc_px_name_dict_global_str(mode->name_id));
    s_content.white = 0;                 // raw .bin 已係最終輸出，唔做 white mix
    s_content.step = 0;
    s_content.mode_tag = (uint16_t)(0x0100u | (mode->id & 0xFFu));
    s_content.steps_done = 0;
    s_content.steps_total = steps;
    s_content.media_mode = true;
    s_content.media_period_us = media_period_us_from_cfg();
    s_content.media_next_us = esp_timer_get_time();     // 第一格即出；之後每 period 一格
    s_content.ready = true;
    s_content.fallback = false;
    s_last_eff_seq = 0;
    s_sf_seq = 0;
    s_sf_done = 0;
    s_plan_gen++;
    // layout 已 free（naprog=0）：nc_pipe_aprog_publish 對 0 條目係 no-op；舊 plan 的
    // effect frame 會被 media 路徑忽略。切返 map mode 時 apply 會 bump gen、paint 亦
    // 會 reset s_last_eff_seq，effect 只會交新 gen 的 frame（原有 plan_gen gate）。
    apply_mode_params(mode);
    s_last_apply_us = (uint32_t)(esp_timer_get_time() - t0);
    s_last_swap_us = 0;
    ESP_LOGI(TAG, "選中 media mode：%s（id=%u）pixel=%u video=%u audio=%u、steps=%u、"
                  "frame=%u ms；pixel %s",
             nc_px_name_dict_global_str(mode->name_id), (unsigned)mode->id,
             (unsigned)mode->npixel_tracks, (unsigned)mode->nvideo_tracks,
             (unsigned)mode->naudio_tracks, (unsigned)steps,
             (unsigned)(s_content.media_period_us / 1000u),
             (pt != NULL) ? "raw .bin" : "冇 track → 每幀黑格");
    if (pt != NULL) {
        ESP_LOGI(TAG, "pixel track：delay=%u frames=%u start=%u（file %u 幀、可用 %u 幀）"
                      "；file_bytes=%llu、frame_bytes=%u",
                 (unsigned)pt->delay_frames, (unsigned)pt->frames,
                 (unsigned)pt->start_frame, (unsigned)s_content.media_file_frames,
                 (unsigned)avail_frames,
                 (unsigned long long)s_content.media_file_frames * (unsigned long long)frame_bytes,
                 (unsigned)frame_bytes);
    }
    if (steps == 0) {
        ESP_LOGW(TAG, "media mode %s：steps_total=0（冇 frames>0、冇 maxF、pixel 檔又冇可用幀）"
                      " → 時間軸由 content 決定／每幀黑格",
                 nc_px_name_dict_global_str(mode->name_id));
    }
    return ESP_OK;
}

static esp_err_t content_apply_mode_locked(const nc_px_mode_t *mode)
{
    if (mode == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (mode_is_media_output(mode)) {
        return content_apply_media_mode(mode);
    }
    media_close();                       // 由 media mode 返 map mode：收檔、清 media 狀態
    if (s_content.next_ready && mode->name_id == s_content.next_mode_name_id) {
        return content_swap_next(mode);
    }
    const int64_t t0 = esp_timer_get_time();

    // map：mode.mapping → entry group 前綴 → map 表第一個。
    const nc_px_map_t *map = select_map(mode);
    if (map == NULL) {
        ESP_LOGW(TAG, "mode %s 冇對應 map",
                 nc_px_name_dict_global_str(mode->name_id));
        return ESP_ERR_NOT_FOUND;
    }
    s_content.map_name_id = map->name_id;
    snprintf(s_content.map_name, sizeof(s_content.map_name), "%s",
             nc_px_name_dict_global_str(map->name_id));

    // white：mode JSON 的 "white"／"white_mix"（0..100，預設 0）。
    s_content.white = (mode->white > 100) ? 100 : mode->white;

    // plan：mode + map + assets + inventory（8×8 Matrix = 一條 WS2812、base 0）。
    const esp_err_t te = build_asset_tbl(mode);
    if (te != ESP_OK) {
        ESP_LOGW(TAG, "mode %s：效果表配置失敗（entry=%u）",
                 nc_px_name_dict_global_str(mode->name_id),
                 (unsigned)mode->nentry);
        return te;
    }
    const nc_px_hw_inv_t inv = {
        .hw = NC_PX_HW_WS2812,
        .base = 0,
        .px = s_content.px,
    };
    nc_px_layout_free(&s_content.layout);

    // 組合快取（Option A）：每個 mode_id 一個 payload `layout_<mode_id:04x>.ncst`，
    // 字典 key=(LAYOUT, mode_id)。header 仍然存 content key；
    // 內容一改（hash 變）或 px／NCE 值數改 → header key 唔夾 → 重建並**覆寫同一個**
    // mode_id 檔（唔會再有多個 content-key `.ncc` 累積）。
    const uint32_t ckey = nc_px_layout_cache_key(mode->hash, map->hash, s_content.px,
                                                 nc_px_layout_assets_hash(s_content.assets));
    char cpath[96];
    (void)layout_cache_path((uint32_t)mode->id, cpath, sizeof(cpath));
    const int64_t t_load0 = esp_timer_get_time();
    esp_err_t pe = nc_px_layout_load(&s_content.layout, cpath, ckey, s_content.assets);
    const uint32_t load_us = (uint32_t)(esp_timer_get_time() - t_load0);
    if (pe == ESP_OK && s_content.layout.njobs > 0) {
        (void)layout_dict_layout_upsert((uint32_t)mode->id, ckey, NULL);
        ESP_LOGI(TAG, "組合由快取讀取：%s（%u 條目、%u 段、%u us）", cpath,
                 (unsigned)s_content.layout.njobs, (unsigned)s_content.layout.nruns,
                 (unsigned)load_us);
    } else {
        if (pe == ESP_OK) {
            nc_px_layout_free(&s_content.layout);
        }
        const int64_t tb0 = esp_timer_get_time();
        ESP_LOGI(TAG, "build: mode=%s nentry=%u px=%u", 
                 nc_px_name_dict_global_str(mode->name_id),
                 (unsigned)mode->nentry, (unsigned)s_content.px);
        pe = nc_px_layout_build(mode, map, s_content.assets, &inv, 1, &s_content.layout);
        const uint32_t build_us = (uint32_t)(esp_timer_get_time() - tb0);
        if (pe == ESP_OK && s_content.layout.njobs > 0) {
            // 快取只對「表細」的組合有意義：表大（例如完全隨機 ~230 KB）時，
            // 舊版門檻 32 KB；現在由 Kconfig 控制（預設 0=不限，flash 容量以 MB 計）。
            const size_t cache_bytes = nc_px_layout_cache_bytes(&s_content.layout);
            if (cache_bytes <= layout_cache_file_max()) {
                const int64_t ts0 = esp_timer_get_time();
                const esp_err_t se = layout_cache_save(&s_content.layout, cpath, ckey,
                                                       cache_bytes);
                const uint32_t save_us = (uint32_t)(esp_timer_get_time() - ts0);
                ESP_LOGI(TAG, "組合重建：build %u us、快取 %u B、寫入 %u us（%s）",
                         build_us, (unsigned)cache_bytes, save_us,
                         (se == ESP_OK) ? "ok" : esp_err_to_name(se));
                if (se == ESP_OK) {
                    (void)layout_dict_layout_upsert((uint32_t)mode->id, ckey, NULL);
                } else if (nc_cache_dict_find(NC_CACHE_KIND_LAYOUT, (uint32_t)mode->id) != NULL) {
                    (void)nc_cache_dict_remove(NC_CACHE_KIND_LAYOUT, (uint32_t)mode->id, false);
                }
            } else {
                ESP_LOGW(TAG, "組合重建：build %u us、快取表 %u B 超過單張上限 → 唔存",
                         build_us, (unsigned)cache_bytes);
                if (nc_cache_dict_find(NC_CACHE_KIND_LAYOUT, (uint32_t)mode->id) != NULL) {
                    (void)nc_cache_dict_remove(NC_CACHE_KIND_LAYOUT, (uint32_t)mode->id, true);
                }
            }
        }
        // 舊 layout 版本由同一個 path 覆寫；唔會再有多餘 content-key 檔。
    }
    if (pe != ESP_OK || s_content.layout.njobs == 0) {
        ESP_LOGW(TAG, "layout err=%s", esp_err_to_name(pe));   // 短行（長行會被截斷）
        ESP_LOGW(TAG, "skips a=%u g=%u w=%u e=%u full=%u prog=%u oom=%u",
                 (unsigned)nc_px_layout_last_skip(0), (unsigned)nc_px_layout_last_skip(1),
                 (unsigned)nc_px_layout_last_skip(2), (unsigned)nc_px_layout_last_skip(3),
                 (unsigned)nc_px_layout_last_skip(4), (unsigned)nc_px_layout_last_skip(5),
                 (unsigned)nc_px_layout_last_skip(6));
        ESP_LOGW(TAG, "layout 失敗：mode=%s map=%s jobs=%u runs=%u skipped=%u"
                      "（effect 唔存在 %u、group 唔存在 %u、write 唔識 %u、空 %u、"
                      "效果超上限 %u、program 壞 %u、記憶體 %u）（%s）",
                 nc_px_name_dict_global_str(mode->name_id),
                 nc_px_name_dict_global_str(map->name_id), (unsigned)s_content.layout.njobs,
                 (unsigned)s_content.layout.nruns, (unsigned)s_content.layout.skipped,
                 (unsigned)s_content.layout.skip_no_asset,
                 (unsigned)s_content.layout.skip_no_group,
                 (unsigned)s_content.layout.skip_bad_write,
                 (unsigned)s_content.layout.skip_empty,
                 (unsigned)s_content.layout.skip_asset_full,
                 (unsigned)s_content.layout.skip_prog,
                 (unsigned)s_content.layout.skip_oom,
                 esp_err_to_name(pe));
        return ESP_ERR_NOT_FOUND;
    }
    (void)nc_cache_tbl_publish(NC_CACHE_TBL_PX_LAYOUT, NC_CACHE_TBL_OWNER_PIXEL_PAINT,
                               NC_CACHE_TBL_VALID, ckey, 0, 0,
                               nc_px_layout_cache_bytes(&s_content.layout));

    s_content.mode_name_id = mode->name_id;
    snprintf(s_content.mode_name, sizeof(s_content.mode_name), "%s",
             nc_px_name_dict_global_str(mode->name_id));
    s_content.step = 0;
    s_content.mode_tag = (uint16_t)(0x0100u | (mode->id & 0xFFu));
    s_content.steps_done = 0;
    s_content.steps_total = nc_px_mode_steps(mode);
    note_steps_cap(mode, s_content.steps_total);
    if (s_content.layout.flat_err != 0) {
        ESP_LOGW(TAG, "6 B 表建唔到（%s）：行 runs（熱路徑會慢）",
                 esp_err_to_name((esp_err_t)s_content.layout.flat_err));
    }
    (void)hot_flat_place(&s_content.layout);
    s_content.ready = true;
    s_content.fallback = false;
    s_last_eff_seq = 0;
    s_sf_seq = 0;
    s_sf_done = 0;
    s_plan_gen++;
    nc_pipe_aprog_publish(s_content.layout.aprog, s_content.layout.naprog, s_plan_gen);
    s_last_apply_us = (uint32_t)(esp_timer_get_time() - t0);

    ESP_LOGI(TAG, "選中 mode：%s（id=%u）mapping=%s white=%u%%；map=%s（%u groups）",
             nc_px_name_dict_global_str(mode->name_id), (unsigned)mode->id,
             (mode->mapping_id != NC_PX_NAME_DICT_BAD_ID)
                 ? nc_px_name_dict_global_str(mode->mapping_id) : "-",
             (unsigned)s_content.white,
             nc_px_name_dict_global_str(map->name_id), (unsigned)map->ngroups);
    // 記憶體預算（由實際 plan 計，唔用固定上限）：呢四個數加起來就是 pair 的 steady-state。
    ESP_LOGI(TAG, "pair 記憶體：canvas %u B、值流 %u B（×2）、runs %u × 16 B、"
                  "jobs %u × 8 B、aprog %u × %u B（全部 PSRAM）",
             (unsigned)(s_content.layout.px * NC_PX_BPP),
             (unsigned)(s_content.layout.nvals * 2u),
             (unsigned)s_content.layout.nruns, (unsigned)s_content.layout.njobs,
             (unsigned)s_content.layout.naprog, (unsigned)sizeof(nc_px_aprog_t));
    if (s_content.layout.skipped > 0) {
        ESP_LOGW(TAG, "layout 有 %u 條目被跳過：effect 唔存在 %u、group 唔存在 %u、"
                      "write 唔識 %u、空 %u、效果超上限 %u、program 壞 %u、記憶體 %u",
                 (unsigned)s_content.layout.skipped,
                 (unsigned)s_content.layout.skip_no_asset,
                 (unsigned)s_content.layout.skip_no_group,
                 (unsigned)s_content.layout.skip_bad_write,
                 (unsigned)s_content.layout.skip_empty,
                 (unsigned)s_content.layout.skip_asset_full,
                 (unsigned)s_content.layout.skip_prog,
                 (unsigned)s_content.layout.skip_oom);
    }
    ESP_LOGI(TAG, "layout：px=%u jobs=%u runs=%u aprog=%u skipped=%u；rebuild %u us；環 %s",
             (unsigned)s_content.layout.px, (unsigned)s_content.layout.njobs,
             (unsigned)s_content.layout.nruns, (unsigned)s_content.layout.naprog,
             (unsigned)s_content.layout.skipped, (unsigned)s_last_apply_us,
             nc_px_ring_name(s_content.q));
    apply_mode_params(mode);
    return ESP_OK;
}

// 0xF06F：重新掃四層，按目前 mode 名重建 plan（名唔存在 → registry list[0]）。
// 0xF06F：重新掃四層（layer 表由 paint 任務擁有 → 一定喺呢個任務掃），
// 成功之後交 mode manager（content）餵目錄、揀 mode、起佇列；下一步由 loop apply。
static esp_err_t content_reload(void)
{
    if (s_content.pixel_dir[0] == '\0' || s_plan_mtx == NULL) {
        content_set_fallback("reload：未有 pixel_dir／plan mutex");
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(s_plan_mtx, portMAX_DELAY) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    // 重掃之前清預建：唔清嘅話 next_ready／next_mode_name_id 仲留住舊內容，
    // reload 後第一次切 mode 可能 swap 到用舊 assets／舊 map 建出嚟嘅 layout。
    content_next_reset();
    const esp_err_t le = nc_px_layer_load_all(s_content.pixel_dir);
    log_tree(s_content.pixel_dir);
    effect_registry_write();
    xSemaphoreGive(s_plan_mtx);
    s_px_tree_fp = px_tree_fp(s_content.pixel_dir);
    s_px_tree_fp_ok = true;
    // 即使之後 le!=OK／冇 mode early-return，都要先清走唔再有效嘅 layout cache
    // （modes=0 時會全部清），唔可以留低舊 `.ncc` 累積。
    layout_cache_cleanup_current();
    (void)nc_cache_tbl_clear(NC_CACHE_TBL_PX_LAYOUT,
                             NC_CACHE_TBL_OWNER_PIXEL_PAINT);
    nc_content_on_scan_done(le == ESP_OK);
    if (le != ESP_OK) {
        content_set_fallback("reload：四層載入失敗");
        return le;
    }
    // 揀 mode：目前播緊 → registry list[0] → 表第一個（同舊行為一致）
    const nc_px_mode_t *mode = NULL;
    const uint16_t cur = nc_content_current_mode();
    if (cur != 0) {
        mode = mode_find_by_id((uint16_t)(cur & 0xFFu));
    }
    const nc_px_show_t *reg = nc_px_show();
    if (mode == NULL && reg != NULL && reg->nlist > 0) {
        mode = nc_px_mode_find_id(reg->list_ids[0]);
    }
    if (mode == NULL) {
        const nc_px_mode_tbl_t *tbl = nc_px_mode_table();
        if (tbl != NULL && tbl->n > 0) {
            mode = &tbl->item[0];
        }
    }
    if (mode == NULL) {
        content_set_fallback("reload：冇 mode");
        return ESP_ERR_NOT_FOUND;
    }
    const bool registry = (reg != NULL) && reg->auto_play && reg->nlist > 0;
    ESP_LOGI(TAG, "reload 完成：mode=%s auto_play=%d",
             nc_px_name_dict_global_str(mode->name_id), registry ? 1 : 0);
    cache_prebuild_missing();
    return nc_content_start_mode(mode, registry);
}

static esp_err_t content_apply_mode(const nc_px_mode_t *mode)
{
    if (s_plan_mtx == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (xSemaphoreTake(s_plan_mtx, portMAX_DELAY) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }
    const esp_err_t e = content_apply_mode_locked(mode);
    xSemaphoreGive(s_plan_mtx);
    return e;
}

// ═══════════════════════ paint loop（只做畫）═══════════════════════
// 模式決策（揀邊隻、幾時換、幾時停）喺 render_task 的 nc_px_content；
// 呢個 loop 每圈做四件事：收 reload／收 apply／畫一格或凍結／預建下一張。
static void content_loop(void *arg)
{
    (void)arg;
    while (!nc_task_exit_requested()) {
        if (s_content.q == NULL) {
            nc_task_beat();
            vTaskDelay(pdMS_TO_TICKS(100));      // render 未起：閒著等
            continue;
        }
        // 0xF06F：mode manager 排 reload；layer 表由 paint 擁有 → 一定喺呢個任務重掃。
        if (nc_content_take_reload()) {
            (void)content_reload();
        }
        // `.nce` 值流信箱由 ncm 效果器（另一個 task、effect loop 開頭）初始化：
        // 開機時 paint 先 scan／build（mailbox 0 → nce nv=0 → skip_prog → no job）；
        // ncm 成功載入 .nce 之後 mailbox 0→N。呢個 0→N 就係「NCE 可用」訊號 →
        // 自動 reload 一次，layout 先會用 mailbox 的實際 bytes 做 nv。
        // 冇呢步：每次開機都要人手 0xF06F，否則 NCE 永遠 fallback/黑。
        {
            const uint32_t nce_bytes = nc_px_nce_bytes();
            if (nce_bytes != s_nce_bytes_seen) {
                ESP_LOGI(TAG, "NCE 值流信箱 %u → %u B → reload",
                         (unsigned)s_nce_bytes_seen, (unsigned)nce_bytes);
                s_nce_bytes_seen = nce_bytes;
                (void)content_reload();
                continue;
            }
        }
        // 統一快取自動失效（Task C 保險線）：每 ~1s 對一次 pixel 樹指紋；
        // 有變就由唯一 writer（本任務）自動 reload，唔使等 0xF06F 或 FAT 事件。
        {
            const uint32_t now_ms = (uint32_t)(esp_timer_get_time() / 1000);
            if (s_px_tree_fp_ok && (now_ms - s_px_fp_check_ms) >= 1000u) {
                s_px_fp_check_ms = now_ms;
                const uint32_t fp = px_tree_fp(s_content.pixel_dir);
                const bool stale = (nc_cache_tbl_state(NC_CACHE_TBL_PX_ASSETS) ==
                                    NC_CACHE_TBL_STALE);
                if (fp != 0 && (fp != s_px_tree_fp || stale)) {
                    ESP_LOGW(TAG, "pixel 樹有變（fp %08x → %08x%s）→ 自動 reload",
                             (unsigned)s_px_tree_fp, (unsigned)fp,
                             stale ? "、FAT 事件標 STALE" : "");
                    nc_cache_tbl_on_path_changed("/pixel/");
                    s_px_tree_fp = fp;
                    (void)content_reload();
                    continue;
                }
            }
        }
        // render_task mode manager 要求 apply／restart／off → 由 paint 自己任務做；
        // manager 唔會跨 task 拿 plan lock。
        nc_content_req_t req;
        if (nc_content_take_request(&req)) {
            if (req.kind == NC_CONTENT_REQ_APPLY) {
                const bool ok = (req.mode != NULL) &&
                                (content_apply_mode(req.mode) == ESP_OK);
                if (!ok) {
                    ESP_LOGW(TAG, "套用 mode 失敗 → fallback");
                }
                nc_content_apply_done(ok, (uint16_t)s_plan_gen, s_content.steps_total);
                if (!ok) {
                    content_set_fallback("plan 冇有效 job");
                } else {
                    // 開機路徑 content_start_pipeline() 一早 set paint_ready=true；
                    // 但 auto-reload（upload 完 / tree 變）成功 apply 之後從來冇
                    // set 返。若開機嗰輪 layout 失敗（paint_ready=false），之後
                    // reload 成功 → nc_content_tick 仍然 forever early-return：
                    // 唔處理 0x3105 pending、唔處理圈尾 → 0x3103 卡 elapsed=total。
                    // 成功 apply 就代表 ring/canvas+plan ready；設返 true。
                    nc_content_note_paint_ready(true);
                }
            } else if (req.kind == NC_CONTENT_REQ_RESTART) {
                content_restart_current();
                nc_content_apply_done(true, (uint16_t)s_plan_gen, s_content.steps_total);
            } else if (req.kind == NC_CONTENT_REQ_OFF) {
                content_set_fallback("MODE_STOP action=1（熄燈）");
            }
        }
        const bool content_frozen = !nc_content_should_paint();
        // Paint 自己守住「本 mode 已播夠 steps_total」：唔再產生超過一圈的 frame。
        // 換場決策仍然由 render_task 的 mode manager 收到 observed step 後發布。
        const bool own_done = (s_content.steps_total > 0 &&
                               s_content.steps_done >= s_content.steps_total);
        const bool frozen = content_frozen || own_done;
        const bool ok = frozen ? content_frame_freeze() : content_frame_once();
        if (ok && !frozen) {
            s_content.steps_done++;
        }
        nc_task_beat();
        if (!ok) {
            vTaskDelay(pdMS_TO_TICKS(1));    // 環滿：1 tick 後再看有冇還格
            continue;
        }
        // 預建下一張（只喺環仲有兩格空間時做，避免 render 餓死）。
        if (nc_content_playing() &&
            nc_px_ring_fill(s_content.q) + 2u <= nc_px_ring_slots(s_content.q)) {
            content_prepare_next();
        }
        taskYIELD();
    }
}

// ── 重播目前 mode：只 bump plan gen／重發 aprog，唔重建 layout ──────────
static void content_restart_current(void)
{
    if (s_plan_mtx != NULL && xSemaphoreTake(s_plan_mtx, portMAX_DELAY) != pdTRUE) {
        return;
    }
    s_last_eff_seq = 0;
    s_sf_seq = 0;
    s_sf_done = 0;
    s_content.steps_done = 0;
    s_content.step = 0;
    if (s_content.media_mode) {
        // 每幀都會 fseek 到 start_frame + k；重播只需由 steps_done=0 再嚟，唔使 reopen。
        s_content.media_read_err = false;
        // 重播重新對節拍：第一格即出，之後每 frame_interval_ms 一格。
        s_content.media_period_us = media_period_us_from_cfg();
        s_content.media_next_us = esp_timer_get_time();
    }
    s_plan_gen++;
    nc_pipe_aprog_publish(s_content.layout.aprog, s_content.layout.naprog, s_plan_gen);
    if (s_plan_mtx != NULL) {
        xSemaphoreGive(s_plan_mtx);
    }
}

static void content_start_pipeline(void)
{
    // ① 環：render 先起（同 level、order 10），所以這裡應該搵到。
    s_content.q = find_prd_ring();
    if (s_content.q == NULL) {
        ESP_LOGW(TAG, "找不到 prd 環 → content 唔會出畫面（render 任務有起嗎？）");
        return;
    }
    s_content.px = nc_px_ring_px(s_content.q);
    if (s_content.px == 0) {
        content_set_fallback("prd 環 px=0");
        return;
    }

    // ①b 兩塊「大但唔熱」的表放 PSRAM，避免佔 internal BSS：
    //     asset 表（表頭 ＋ 按 entry 數的效果，262 B／個）只在換場讀；
    //     0xF06B 快照 2 KB 只在主機 poll 時讀。
    if (s_content.assets == NULL) {
        s_content.assets = (nc_px_asset_tbl_t *)heap_caps_malloc(
            sizeof(nc_px_asset_tbl_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_content.assets == NULL) {
            content_set_fallback("asset 表配置失敗（PSRAM）");
            return;
        }
        memset(s_content.assets, 0, sizeof(*s_content.assets));
    }
    if (s_content.last == NULL) {
        s_content.last = (uint8_t *)heap_caps_malloc(SHOWFRAME_PX_MAX * NC_PX_BPP,
                                                     MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_content.last == NULL) {
            content_set_fallback("0xF06B 快照配置失敗（PSRAM）");
            return;
        }
        memset(s_content.last, 0, SHOWFRAME_PX_MAX * NC_PX_BPP);
    }
    // 凍結影格鏡像（pause／stop 用）：最後一格 4 B/px 副本，重交環格保持靜止畫面。
    if (s_content.canvas == NULL) {
        s_content.canvas = (uint8_t *)heap_caps_malloc(
            (size_t)s_content.px * NC_PX_BPP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_content.canvas == NULL) {
            content_set_fallback("凍結影格配置失敗（PSRAM）");
            return;
        }
        memset(s_content.canvas, 0, (size_t)s_content.px * NC_PX_BPP);
    }
    if (s_content.media_prebuf == NULL) {
        s_content.media_prebuf = (uint8_t *)heap_caps_malloc(
            (size_t)s_content.px * NC_PX_BPP, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (s_content.media_prebuf == NULL) {
            content_set_fallback("media 首格 prebuf 配置失敗（PSRAM）");
            return;
        }
    }

    // ② 檔案樹：/data 由 store 掛載（B02 在任務啟動之前）。
    const char *base = nc_store_fs_base();
    if (base == NULL) {
        content_set_fallback("/data 未掛載（nc_store_fs_base()=NULL）");
        return;
    }
    char pixel_dir[64];
    if (snprintf(pixel_dir, sizeof(pixel_dir), "%s/pixel", base) >= (int)sizeof(pixel_dir)) {
        content_set_fallback("pixel 路徑太長");
        return;
    }
    snprintf(s_content.pixel_dir, sizeof(s_content.pixel_dir), "%s", pixel_dir);
    ensure_pixel_dirs(pixel_dir);          // 先建 map/、modes/（上傳/FILE_BEGIN 需要）
    const esp_err_t le = nc_px_layer_load_all(pixel_dir);
    log_tree(pixel_dir);
    effect_registry_write();
    s_px_tree_fp = px_tree_fp(pixel_dir);
    s_px_tree_fp_ok = true;
    layout_cache_cleanup_current();   // modes=0／le 失敗都要清走舊 layout cache
    (void)nc_cache_tbl_clear(NC_CACHE_TBL_PX_LAYOUT, NC_CACHE_TBL_OWNER_PIXEL_PAINT);
    if (le != ESP_OK) {
        content_set_fallback("四層載入失敗（/data/pixel 缺失或 effects 全壞）");
        return;
    }
    (void)nc_content_boot_after_scan(pixel_dir);

    // ③ 起播 mode：先 (a) NCSTORE 上次選擇（跨重開機；UI confirm 寫）→
    //    (b) registry list[0] → (c) mode 表第一個。
    //    目錄（modes.ncst）係可重建清單；「上次選擇」係 user data（store.ncst）——
    //    兩份 cache 分工，開機兩邊都要用返（2026-12-08 用家：模式傳遞／檢測同緩存強相關）。
    const nc_px_mode_tbl_t *modes = nc_px_mode_table();
    if (modes == NULL || modes->n == 0) {
        content_set_fallback("冇任何 mode（/data/pixel/modes）");
        return;
    }
    const nc_px_mode_t *mode = NULL;
    const char *why = "mode 表第一個";
    const uint32_t last = nc_db_get_u32(NC_MODE_DB_KEY_LAST, NULL);
    if (last != 0) {
        mode = mode_find_by_id((uint16_t)(last & 0xFFu));
        if (mode != NULL) {
            why = "NCSTORE 上次選擇";
        } else {
            ESP_LOGW(TAG, "NCSTORE 上次選擇 mode=0x%04x 唔在表入面 → 用 registry／預設",
                     (unsigned)last);
        }
    }
    const nc_px_show_t *show = nc_px_show();
    if (mode == NULL && show != NULL && show->nlist > 0) {
        mode = nc_px_mode_find_id(show->list_ids[0]);
        if (mode != NULL) {
            why = "registry list[0]";
        } else {
            ESP_LOGW(TAG, "registry list[0]=%u 搵唔到 → 用 mode 表第一個",
                     (unsigned)show->list_ids[0]);
        }
    }
    if (mode == NULL) {
        mode = &modes->item[0];
    }
    const nc_px_show_t *reg = nc_px_show();
    const bool auto_play = (reg != NULL) ? reg->auto_play : false;
    // auto_play：由 registry list 次序開始；上次選擇如果喺 list 入面就由嗰個 slot
    // 開始（保留「記得上次」），否則由 list[0] 開始（mp 行為）。
    if (auto_play && reg != NULL && reg->nlist > 0) {
        uint32_t slot = 0;
        if (mode != NULL) {
            for (uint32_t i = 0; i < reg->nlist; i++) {
                if (reg->list_ids[i] == mode->name_id) {
                    slot = i;
                    break;
                }
            }
        }
        const nc_px_mode_t *m2 = nc_px_mode_find_id(reg->list_ids[slot]);
        if (m2 != NULL) {
            mode = m2;
            why = "registry auto_play 次序";
        }
    }
// 套用第一個 mode：開機唔想黑一幀 → 即刻 take_request＋apply（同步）。
    const bool registry = auto_play && reg != NULL && reg->nlist > 0;
    (void)nc_content_start_mode(mode, registry);
    nc_content_req_t req;
    const bool ok = nc_content_take_request(&req) &&
                    req.kind == NC_CONTENT_REQ_APPLY && req.mode != NULL &&
                    (content_apply_mode(req.mode) == ESP_OK);
    nc_content_apply_done(ok, (uint16_t)s_plan_gen, s_content.steps_total);
    if (!ok) {
        content_set_fallback("plan 冇有效 job（effect／group 名對唔上？）");
        return;
    }
    nc_content_note_paint_ready(true);
    ESP_LOGI(TAG, "開機起播：%s（%s）",
             nc_px_name_dict_global_str(mode->name_id), why);
    ESP_LOGI(TAG, "pair 就緒：%u px、prd 環 %s", (unsigned)s_content.px,
             nc_px_ring_name(s_content.q));
#if CONFIG_NETCORE_PIXEL_APPLY_PIPE
    (void)pipe_start();
#endif
    cache_prebuild_missing();          // 開機檢查一次，缺的組合表補建
}

// 開機只預建 registry list 頭 N 個 mode 的組合表（N=Kconfig，預設 4；0=唔預建）。
// 其餘在 0xF06D 切 mode 時才 build／load。避免 mode 多時開機連續 build 39–137 ms × N，
// 亦避免一次過寫滿 FAT；cache 總量另有 layout_cache_save() 的預算／LRU 把關。
static void cache_prebuild_missing(void)
{
    // 先按「目前所有 mode」清走無效 layout cache；無論之後 modes==0／px==0／
    // OOM early-return，都唔會再累積舊 `.ncc`。
    layout_cache_cleanup_current();
    const uint32_t max_modes = (uint32_t)CONFIG_NETCORE_PIXEL_LAYOUT_PREBUILD_MAX;
    const nc_px_mode_tbl_t *modes = nc_px_mode_table();
    if (modes == NULL || modes->n == 0 || s_content.px == 0) {
        return;
    }
    // 0 = 全部（預設）；>0 = 只前 N 個。runtime 不再 build 係用家定案。
    const uint32_t limit = (max_modes == 0) ? modes->n : max_modes;
    const nc_px_show_t *reg = nc_px_show();
    const nc_px_mode_t **cand = (const nc_px_mode_t **)malloc(
        (size_t)(modes->n ? modes->n : 1u) * sizeof(*cand));
    if (cand == NULL) {
        return;
    }
    uint32_t n = 0;
    // 先跟 registry list（播放清單次序），再加其餘 mode（去重）。
    if (reg != NULL) {
        for (uint32_t i = 0; i < reg->nlist && n < modes->n; i++) {
            const nc_px_mode_t *m = nc_px_mode_find_id(reg->list_ids[i]);
            bool dup = false;
            for (uint32_t k = 0; k < n; k++) {
                if (cand[k] == m) {
                    dup = true;
                    break;
                }
            }
            if (m != NULL && !dup && !mode_is_media_output(m)) {
                cand[n++] = m;
            }
        }
    }
    for (uint32_t i = 0; i < modes->n; i++) {
        const nc_px_mode_t *m = &modes->item[i];
        bool dup = false;
        for (uint32_t k = 0; k < n; k++) {
            if (cand[k] == m) {
                dup = true;
                break;
            }
        }
        if (!dup && !mode_is_media_output(m)) {
            cand[n++] = m;
        }
    }
    if (n > limit) {
        n = limit;
    }

    nc_px_asset_tbl_t *tmp = nc_px_asset_tbl_alloc(0);
    if (tmp == NULL) {
        ESP_LOGW(TAG, "開機預建：臨時 asset 表配置失敗 → 略過");
        free(cand);
        return;
    }
    uint32_t present = 0, built = 0, too_big = 0, failed = 0;
    s_prebuild.f_map = s_prebuild.f_build = s_prebuild.f_save = 0;
    const int64_t t0 = esp_timer_get_time();
    const nc_px_hw_inv_t inv = { .hw = NC_PX_HW_WS2812, .base = 0, .px = s_content.px };
    for (uint32_t ci = 0; ci < n; ci++) {
        const nc_px_mode_t *m = cand[ci];
        if (mode_is_media_output(m)) {
            continue;                   // media 模式冇 layout（paint 直接讀 .bin／出黑格）
        }
        const nc_px_map_t *map = select_map(m);
        if (map == NULL) {
            ESP_LOGW(TAG, "預建失敗 %s：冇 map（mode 冇 mapping 又冇預設 map）",
                     (m->name != NULL) ? m->name : "?");
            s_prebuild.f_map++;
            failed++;
            continue;
        }
        if (build_asset_tbl_into(tmp, m) != ESP_OK) {
            ESP_LOGW(TAG, "預建失敗 %s：asset 表建唔起（map %s、%u 個 effect 引不到）",
                     (m->name != NULL) ? m->name : "?",
                     (map->name != NULL) ? map->name : "?", (unsigned)m->nentry);
            s_prebuild.f_build++;
            failed++;
            continue;
        }
        const uint32_t key = nc_px_layout_cache_key(m->hash, map->hash, s_content.px,
                                                    nc_px_layout_assets_hash(tmp));
        char path[96];
        (void)layout_cache_path((uint32_t)m->id, path, sizeof(path));
        nc_px_layout_t probe;
        if (nc_px_layout_load(&probe, path, key, tmp) == ESP_OK) {
            nc_px_layout_free(&probe);
            (void)layout_dict_layout_upsert((uint32_t)m->id, key, NULL);
            present++;
            continue;
        }
        nc_px_layout_t lay;
        if (nc_px_layout_build(m, map, tmp, &inv, 1, &lay) != ESP_OK || lay.njobs == 0) {
            ESP_LOGW(TAG, "預建失敗 %s：layout build 失敗（njobs=%u skipped=%u）",
                     (m->name != NULL) ? m->name : "?", (unsigned)lay.njobs,
                     (unsigned)lay.skipped);
            nc_px_layout_free(&lay);
            s_prebuild.f_build++;
            failed++;
            continue;
        }
        const size_t cache_bytes = nc_px_layout_cache_bytes(&lay);
        if (cache_bytes > layout_cache_file_max()) {
            ESP_LOGW(TAG, "預建太大 %s：cache %u B > 單檔上限 %u B",
                     (m->name != NULL) ? m->name : "?", (unsigned)cache_bytes,
                     (unsigned)layout_cache_file_max());
            too_big++;
        } else {
            const esp_err_t serr = layout_cache_save(&lay, path, key, cache_bytes);
            if (serr == ESP_OK) {
                (void)layout_dict_layout_upsert((uint32_t)m->id, key, NULL);
                built++;
            } else {
                ESP_LOGW(TAG, "預建失敗 %s：寫 cache %s（%u B）→ %s",
                         (m->name != NULL) ? m->name : "?", path, (unsigned)cache_bytes,
                         esp_err_to_name(serr));
                if (nc_cache_dict_find(NC_CACHE_KIND_LAYOUT, (uint32_t)m->id) != NULL) {
                    (void)nc_cache_dict_remove(NC_CACHE_KIND_LAYOUT, (uint32_t)m->id, false);
                }
                s_prebuild.f_save++;
                failed++;                    // 預算不足／寫入失敗
            }
        }
        nc_px_layout_free(&lay);
    }
    nc_px_asset_tbl_free(tmp);
    free(cand);
    s_prebuild.present = present;
    s_prebuild.built = built;
    s_prebuild.too_big = too_big;
    s_prebuild.failed = failed;
    s_prebuild.ms = (uint32_t)((esp_timer_get_time() - t0) / 1000);
    uint32_t cfiles = 0, cbytes = 0;
    layout_cache_scan(&cfiles, &cbytes, NULL, 0, NULL);
    ESP_LOGI(TAG, "開機預建組合表：候選 %u／上限 %u、已有 %u、新建 %u、太大 %u、失敗 %u"
                  "（%u ms、cache 預算 %u KB、現在 %u 檔／%u B、累計刪 %u）",
             (unsigned)n, (unsigned)limit, (unsigned)present, (unsigned)built,
             (unsigned)too_big, (unsigned)failed, (unsigned)s_prebuild.ms,
             (unsigned)(layout_cache_budget() / 1024u), (unsigned)cfiles,
             (unsigned)cbytes, (unsigned)s_cache_trimmed);
}

static esp_err_t content_start(const nc_task_res_view_t *res, int nres)
{
    (void)res;
    (void)nres;
    if (s_plan_mtx == NULL) {
        s_plan_mtx = xSemaphoreCreateMutex();
    }
    if (s_plan_mtx == NULL) {
        return ESP_ERR_NO_MEM;
    }
    s_nce_bytes_seen = nc_px_nce_bytes();
    content_state_reset();
    content_start_pipeline();
    // 永遠回 ESP_OK：載入失敗已經 fallback（填黑），唔好因為內容問題令 boot 失敗。
    return ESP_OK;
}

static void content_stop(void)
{
    media_close();
#if CONFIG_NETCORE_PIXEL_APPLY_PIPE
    pipe_stop();
#endif
    if (s_content.canvas != NULL) {
        heap_caps_free(s_content.canvas);
        s_content.canvas = NULL;
    }
    if (s_content.assets != NULL) {
        nc_px_asset_tbl_free(s_content.assets);   // 連 item 一齊放（owned）
        s_content.assets = NULL;
    }
    nc_px_layout_free(&s_content.next_layout);
    s_content.next_ready = false;
    if (s_content.next_assets != NULL) {
        nc_px_asset_tbl_free(s_content.next_assets);
        s_content.next_assets = NULL;
    }
    if (s_content.last != NULL) {
        heap_caps_free(s_content.last);
        s_content.last = NULL;
    }
    s_content.ready = false;
    s_content.q = NULL;
}

// ═══════════════════════ 0xF06B SHOWFRAME ═══════════════════════
//
// 回覆 JSON：{"px":N,"seq":M,"hex":"<4 B/px 的 hex>"}（64 px = 512 hex 字元）。
// 冇快照（show 未起）→ {"err":"nodata"}；px > 512 或 hex 塞唔落回覆緩衝 →
// {"err":"big","px":N}。
static void on_showframe(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    // 2026-12-21：可選 payload [start:u16][len:u16] → 回 snapshot 的 slice。
    // 4096 px 整幀 hex 超回覆上限；頭 512 px 的 snapshot 已經足夠診斷。
    uint32_t slice_start = 0, slice_len = 0;
    const bool want_slice = (f != NULL && f->len >= 4);
    if (want_slice) {
        slice_start = (uint32_t)(f->data[0] | ((uint32_t)f->data[1] << 8));
        slice_len = (uint32_t)(f->data[2] | ((uint32_t)f->data[3] << 8));
    }
    if (ctx == NULL || ctx->send == NULL || ctx->decoder == NULL) {
        return;
    }
    s_snap_wanted = true;          // 由下一幀的環槽複製（零拷貝路徑唔再寫 canvas）
    uint8_t *fb = nc4_decoder_reply_buf(ctx->decoder);
    if (fb == NULL) {
        return;
    }
    uint8_t *data = fb + NC4_HDR_LEN;
    char *js = (char *)(data + 2);               // 2 B = JSON 長度（NC4 回覆格式）
    const size_t cap = NC4_REPLY_JSON_MAX + 1;   // + NUL；回覆幀另有 4 B CRC 餘量
    int n = 0;

    // 快照由 paint loop 更新（另一個任務、可能另一核）→ 短臨界區。
    // hex 直接寫入 decoder 的回覆緩衝，唔喺 decode task 的棧上開大 buffer。
    taskENTER_CRITICAL(&s_content.lock);
    if (!s_content.last_valid || s_content.last == NULL) {
        n = snprintf(js, cap, "{\"err\":\"nodata\"}");
    } else {
        const uint32_t total = s_content.last_px;
        const uint32_t have = (total > SHOWFRAME_PX_MAX) ? SHOWFRAME_PX_MAX : total;
        uint32_t start = 0, px = total;
        bool ok = true;
        if (want_slice) {
            start = slice_start;
            px = (slice_len > 256u) ? 256u : slice_len;
            if (start >= have || px == 0) {
                ok = false;
            } else if (start + px > have) {
                px = have - start;
            }
        } else if (total > SHOWFRAME_PX_MAX ||
                   total > (uint32_t)((NC4_REPLY_JSON_MAX - 80u) / 8u)) {
            ok = false;
        }
        if (!ok) {
            n = snprintf(js, cap, "{\"err\":\"big\",\"px\":%u}", (unsigned)total);
        } else {
            static const char hexd[] = "0123456789abcdef";
            if (want_slice) {
                n = snprintf(js, cap, "{\"px\":%u,\"start\":%u,\"total\":%u,"
                             "\"seq\":%u,\"mode\":\"%s\",\"white\":%u,"
                             "\"apply_us\":%u,\"fallback\":\"%s\",\"hex\":\"",
                             (unsigned)px, (unsigned)start, (unsigned)total,
                             (unsigned)s_content.last_seq, s_content.mode_name,
                             (unsigned)s_content.white, (unsigned)s_last_apply_us,
                             s_content.fallback_why);
            } else {
                n = snprintf(js, cap, "{\"px\":%u,\"seq\":%u,\"mode\":\"%s\","
                             "\"white\":%u,\"apply_us\":%u,\"fallback\":\"%s\",\"hex\":\"",
                             (unsigned)px, (unsigned)s_content.last_seq, s_content.mode_name,
                             (unsigned)s_content.white, (unsigned)s_last_apply_us,
                             s_content.fallback_why);
            }
            if (n > 0) {
                for (uint32_t i = 0; i < px * NC_PX_BPP; i++) {
                    const uint8_t b = s_content.last[start * NC_PX_BPP + i];
                    js[n++] = hexd[b >> 4];
                    js[n++] = hexd[b & 0x0F];
                }
                js[n++] = '"';
                js[n++] = '}';
                js[n] = '\0';
            }
        }
    }
    taskEXIT_CRITICAL(&s_content.lock);

    if (n <= 0) {
        return;
    }
    if ((size_t)n > NC4_REPLY_JSON_MAX) {
        n = NC4_REPLY_JSON_MAX;                  // 保險：正常路徑一定 ≤ 上限
    }
    data[0] = (uint8_t)n;
    data[1] = (uint8_t)((unsigned)n >> 8);
    const int total = nc4_pack_into(fb, NC4_REPLY_FRAME_MAX, NC4_CMD_SHOWFRAME_RSP,
                                    nc4_reply_addr(ctx), data, (size_t)(2 + n));
    if (total > 0) {
        ctx->send(ctx->send_arg, fb, (size_t)total);
    }
}

// ═══════════════════════ 任務宣告／指令表 ═══════════════════════

static const nc_task_loop_t s_loops[] = {
    {
        // 生產者：檔案樹 → 環。優先級低 render 一級（同 pixel_task 的 prd 一樣）。
        .name = "paint",
        .fn = content_loop,
        .stack = 4096,
        .prio = NC_PRIO_OTHERS_MAX - 1,
        .core = NC_TASK_CORE_ANY,   // 由 tasks.json affinity 決定（唔寫死）
        .layer = 5,
        .period_ms = 0,               // 環滿自己延遲，有空間就填
    },
};

static const nc_task_t s_task = {
    .name = "pixel_paint_task",        // 2026-11-25 正名（tasks.json 舊名 pair 由 alias 讀）
    .is_task = true,
    .kind = NC_TASK_NORMAL,
    .level = 4,
    .order = 21,
    .on_start = content_start,
    .on_stop = content_stop,
    .loops = s_loops,
    .nloops = 1,
};

NC_TASK_AUTO_REG(pixel_paint_task, &s_task);

#define NC4_CMD_SHOWMODE     0xF06D
#define NC4_CMD_SHOWMODE_RSP 0xF06E

// 通用 JSON 回覆（同 effect_bench 一樣：decoder 預配的回覆緩衝，不放棧）。
static void reply_json(nc4_ctx_t *ctx, uint16_t cmd, const char *json)
{
    if (ctx == NULL || ctx->send == NULL || ctx->decoder == NULL) {
        return;
    }
    uint8_t *fb = nc4_decoder_reply_buf(ctx->decoder);
    if (fb == NULL) {
        return;
    }
    size_t n = strlen(json);
    uint8_t *data = fb + NC4_HDR_LEN;
    if (n > NC4_REPLY_JSON_MAX) {
        n = (size_t)snprintf((char *)data + 2, NC4_REPLY_JSON_MAX + 1,
                             "{\"err\":\"reply_too_big\"}");
    } else {
        memcpy(data + 2, json, n);
    }
    data[0] = (uint8_t)n;
    data[1] = (uint8_t)(n >> 8);
    const int total = nc4_pack_into(fb, NC4_REPLY_FRAME_MAX, cmd,
                                    nc4_reply_addr(ctx), data, 2 + n);
    if (total > 0) {
        ctx->send(ctx->send_arg, fb, (size_t)total);
    }
}

// ── 產品域 pixel 指令（0x31xx）已集中喺 components/action/pixel_action（2026-12-30）；
//    本檔只留下面嘅 0xF0xx 量測指令。
// 0xF087 PLAY_END_SET：手動選 mode 播完一圈之後——0=LOOP、1=NEXT、2=STOP。
// payload 空＝查詢；1 byte＝設定。reply 0xF088 JSON（同 0xF06E 一樣係 str_u16）。
#define NC4_CMD_PLAYEND     0xF087
#define NC4_CMD_PLAYEND_RSP 0xF088

#define NC4_CMD_RELOAD     0xF06F
#define NC4_CMD_RELOAD_RSP 0xF070

#define NC4_CMD_PIPESTATS 0xF071
#define NC4_CMD_PIPESTATS_RSP 0xF072
#define NC4_CMD_PIPEBURN 0xF073
#define NC4_CMD_PIPEBURN_RSP 0xF074
#define NC4_CMD_PIPERESET 0xF075
#define NC4_CMD_PIPERESET_RSP 0xF076
#define NC4_CMD_PIXDIAG   0xF079
#define NC4_CMD_PIXDIAG_RSP 0xF07A
#define NC4_CMD_FLATREAD  0xF07B
#define NC4_CMD_FLATREAD_RSP 0xF07C
#define NC4_CMD_FLATTIME  0xF07D
#define NC4_CMD_FLATTIME_RSP 0xF07E
#define NC4_CMD_APPLYTIME 0xF07F
#define NC4_CMD_APPLYTIME_RSP 0xF080
#define NC4_CMD_RENDER_STATS       0xF081
#define NC4_CMD_RENDER_STATS_RSP   0xF082

static void on_pipestats(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    nc_pipe_stats_t st = {0};
    nc_px_stat_t st_render = {0};
    nc_pipe_stats_get(&st);
    nc_render_get_stats(&st_render);
    nc_px_q_stat_t qs = {0};
    const char *ring_name = (s_content.q != NULL) ? nc_px_ring_name(s_content.q) : "-";
    const uint32_t fill = (s_content.q != NULL) ? nc_px_ring_fill(s_content.q) : 0;
    if (s_content.q != NULL) {
        nc_px_ring_stats(s_content.q, &qs);
    }
    char j[1024];
    (void)snprintf(j, sizeof(j),
        "{\"eff\":{\"n\":%u,\"avg_us\":%u,\"max_us\":%u,\"last_us\":%u},"
        "\"pair\":{\"n\":%u,\"avg_us\":%u,\"max_us\":%u,\"last_us\":%u},"
        "\"clear\":{\"avg_us\":%u,\"max_us\":%u},"
        "\"apply\":{\"avg_us\":%u,\"max_us\":%u},"
        "\"white\":{\"avg_us\":%u,\"max_us\":%u},"
        "\"commit\":{\"avg_us\":%u,\"max_us\":%u},"
        "\"lat\":{\"avg_us\":%u,\"max_us\":%u},"
        "\"render\":{\"frames\":%u,\"fresh\":%u,\"starved\":%u,\"late\":%u,"
        "\"s_nonew\":%u,\"s_noslot\":%u,\"s_qfull\":%u,"
        "\"frame_us\":%u,\"frame_max_us\":%u,\"enc_us\":%u,\"tx_us\":%u,\"render_frames\":%u},"
        "\"eff_frames\":%lu,"
        "\"ring\":\"%s\",\"fill\":%u,\"puts\":%u,\"drops\":%u,"
        "\"full\":%u}",
        (unsigned)st.eff_n, (unsigned)st.eff_avg_us,
        (unsigned)st.eff_max_us, (unsigned)st.eff_last_us,
        (unsigned)st.pair_n, (unsigned)st.pair_avg_us,
        (unsigned)st.pair_max_us, (unsigned)st.pair_last_us,
        (unsigned)st.clear_avg_us, (unsigned)st.clear_max_us,
        (unsigned)st.apply_avg_us, (unsigned)st.apply_max_us,
        (unsigned)st.white_avg_us, (unsigned)st.white_max_us,
        (unsigned)st.commit_avg_us, (unsigned)st.commit_max_us,
        (unsigned)st.lat_avg_us, (unsigned)st.lat_max_us,
        (unsigned)st_render.frames, (unsigned)st_render.fresh,
        (unsigned)st_render.starved, (unsigned)st_render.late,
        (unsigned)st_render.starve_nonew, (unsigned)st_render.starve_noslot,
        (unsigned)st_render.starve_qfull,
        (unsigned)st_render.frame_us, (unsigned)st_render.frame_max_us,
        (unsigned)st_render.enc_us, (unsigned)st_render.tx_us,
        (unsigned)st_render.frames, (unsigned long)nc_px_effect_frames(),
        ring_name, (unsigned)fill,
        (unsigned)qs.puts, (unsigned)qs.drops, (unsigned)st.full);
    reply_json(ctx, NC4_CMD_PIPESTATS_RSP, j);
}

// 0xF079：一個指令回答「呢個配置要幾多記憶體、有幾多、唔夠嘅話爭幾多」。
// 用戶可以按自己想法設 px／lane；超出能力時，這裡直接講清楚，唔會有隱藏上限。
static void on_pixdiag(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    // 16 lane 的 render JSON 約 1.8 KB，384 B 會截斷成壞 JSON（之前 0xF079 的
    // "render" 就一直被切掉）。pair 任務 stack 只有 4096 B，唔可以放 2 KB 上 stack，
    // 所以用 static（同一個 pair 任務序列執行 handler，冇並發）。
    static char rj[2048];
    memset(rj, 0, sizeof(rj));
    if (nc_render_json(rj, sizeof(rj)) == 0) {
        (void)snprintf(rj, sizeof(rj), "{\"err\":\"render_json\"}");
    }
    const uint32_t px = s_content.px;
    const uint32_t slots = 3;                       // render 的 prc 環固定 3 格
    const uint32_t ring_b = px * NC_PX_BPP * slots; // px×4×slots
    const uint32_t canvas_b = px * NC_PX_BPP;
    const uint32_t vals_b = (s_content.ready) ? (s_content.layout.nvals * 2u) : 0u;
    const uint32_t runs_b = (s_content.ready) ? (s_content.layout.nruns * 16u) : 0u;
    // 6 B 落點表：衍生自 runs，熱路徑實際讀的是它（0 = 冇展開，行 runs）
    const uint32_t flat_n = (s_content.ready) ? s_content.layout.nflat : 0u;
    const uint32_t flat_b = (s_content.ready)
                                ? (uint32_t)nc_px_layout_flat_bytes(&s_content.layout) : 0u;
    // 同上：要容得下 2048 B 的 render JSON，又要放得進 NC4_REPLY_JSON_MAX(2600)。
    static char j[2700];
    (void)snprintf(j, sizeof(j),
        "{\"px\":%u,\"slots\":%u,\"ring_b\":%u,\"canvas_b\":%u,"
        "\"vals_b\":%u,\"runs_b\":%u,\"flat_n\":%u,\"flat_b\":%u,\"flat_err\":%d,"
        "\"jobs\":%u,\"runs\":%u,\"naprog\":%u,\"skipped\":%u,"
        "\"skip\":{\"no_asset\":%u,\"no_group\":%u,\"bad_write\":%u,"
        "\"empty\":%u,\"asset_full\":%u,\"prog\":%u,\"oom\":%u},"
        "\"free_int\":%u,\"free_ps\":%u,"
        "\"prebuild\":{\"present\":%u,\"built\":%u,\"too_big\":%u,"
        "\"failed\":%u,\"ms\":%u},"
        "\"mode\":\"%s\",\"show_nlist\":%u,\"pipe\":%d,\"pipe_ok\":%u,\"pipe_fail\":%u,"
        "\"next\":\"%s\",\"next_ready\":%d,\"next_us\":%u,\"next_why\":%u,"
        "\"render\":%s}",
        (unsigned)px, (unsigned)slots, (unsigned)ring_b, (unsigned)canvas_b,
        (unsigned)vals_b, (unsigned)runs_b, (unsigned)flat_n, (unsigned)flat_b,
        (int)s_content.layout.flat_err,
        (unsigned)s_content.layout.njobs, (unsigned)s_content.layout.nruns,
        (unsigned)s_content.layout.naprog, (unsigned)s_content.layout.skipped,
        (unsigned)s_content.layout.skip_no_asset, (unsigned)s_content.layout.skip_no_group,
        (unsigned)s_content.layout.skip_bad_write, (unsigned)s_content.layout.skip_empty,
        (unsigned)s_content.layout.skip_asset_full, (unsigned)s_content.layout.skip_prog,
        (unsigned)s_content.layout.skip_oom,
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
        (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
        (unsigned)s_prebuild.present, (unsigned)s_prebuild.built,
        (unsigned)s_prebuild.too_big, (unsigned)s_prebuild.failed,
        (unsigned)s_prebuild.ms,
        s_content.mode_name,
        (unsigned)((nc_px_show() != NULL) ? nc_px_show()->nlist : 0u),
#if CONFIG_NETCORE_PIXEL_APPLY_PIPE
        s_pipe.ready ? 1 : 0, (unsigned)s_pipe_ok, (unsigned)s_pipe_fail,
#else
        0, 0u, 0u,
#endif
        s_content.next_mode_name, s_content.next_ready ? 1 : 0,
        (unsigned)s_content.next_us, (unsigned)s_content.next_why,
        rj[0] ? rj : "{}");
    reply_json(ctx, NC4_CMD_PIXDIAG_RSP, j);
}

// 0xF07B：量 FAT 讀一張平坦表（預設 57,600 B）。payload = size(u32 LE)。
// 用途：評估「flat 表存 Flash、換場前預讀」值唔值得；會佔用 pair 任務（播放會停一下）。
static void on_flatread(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    uint32_t size = 57600;
    if (f != NULL && f->len >= 4) {
        memcpy(&size, f->data, 4);
    }
    if (size == 0 || size > (256u * 1024u)) {
        reply_json(ctx, NC4_CMD_FLATREAD_RSP, "{\"err\":\"size\"}");
        return;
    }
    const char *base = nc_store_fs_base();
    char path[96];
    if (f != NULL && f->len >= 4) {
        (void)snprintf(path, sizeof(path), "%s/flat_bench.bin",
                       (base != NULL) ? base : "/data");
    } else {
        // 冇 payload：讀板上已有嘅大檔（501 組 map ≈58 KB），量同一個 FAT 的讀速
        (void)snprintf(path, sizeof(path), "%s/map/matrix.json", s_content.pixel_dir);
        size = 0;                     // 由檔案大小決定
    }
    uint8_t *buf = heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf == NULL) {
        reply_json(ctx, NC4_CMD_FLATREAD_RSP, "{\"err\":\"oom\"}");
        return;
    }
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        heap_caps_free(buf);
        reply_json(ctx, NC4_CMD_FLATREAD_RSP, "{\"err\":\"open\"}");
        return;
    }
    if (size == 0) {
        (void)fseek(fp, 0, SEEK_END);
        size = (uint32_t)ftell(fp);
        (void)fseek(fp, 0, SEEK_SET);
        if (size == 0 || size > (256u * 1024u)) {
            (void)fclose(fp);
            heap_caps_free(buf);
            reply_json(ctx, NC4_CMD_FLATREAD_RSP, "{\"err\":\"filesize\"}");
            return;
        }
    }
    const int64_t t0 = esp_timer_get_time();
    const size_t got = fread(buf, 1, size, fp);
    const int64_t t1 = esp_timer_get_time();
    (void)fclose(fp);
    heap_caps_free(buf);
    char j[160];
    (void)snprintf(j, sizeof(j), "{\"ok\":%d,\"bytes\":%u,\"us\":%u}",
                   (got == size) ? 1 : 0, (unsigned)got, (unsigned)(t1 - t0));
    reply_json(ctx, NC4_CMD_FLATREAD_RSP, j);
}

// 0xF07D：量「真實 layout」的 flatify 成本（runs → 6 B 表），唔係 bench 的隨機。
static void on_flattime(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    if (!s_content.ready) {
        reply_json(ctx, NC4_CMD_FLATTIME_RSP, "{\"err\":\"not_ready\"}");
        return;
    }
    const uint32_t runs = s_content.layout.nruns;
    const int64_t t0 = esp_timer_get_time();
    const esp_err_t e = nc_px_layout_flatify_place(&s_content.layout, false);
    const uint32_t us = (uint32_t)(esp_timer_get_time() - t0);
    char j[192];
    (void)snprintf(j, sizeof(j),
                   "{\"rc\":%d,\"runs\":%u,\"nflat\":%u,\"nflat_b\":%u,\"us\":%u,"
                   "\"cache_b\":%u,\"px\":%u}",
                   (int)e, (unsigned)runs, (unsigned)s_content.layout.nflat,
                   (unsigned)nc_px_layout_flat_bytes(&s_content.layout),
                   (unsigned)us, (unsigned)nc_px_layout_cache_bytes(&s_content.layout),
                   (unsigned)s_content.px);
    reply_json(ctx, NC4_CMD_FLATTIME_RSP, j);
}

// 0xF07F：同一份真實 layout，量 internal / PSRAM flat 表的每幀 apply。
static void on_applytime(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    if (!s_content.ready || s_content.layout.nflat == 0) {
        reply_json(ctx, NC4_CMD_APPLYTIME_RSP, "{\"err\":\"not_ready\"}");
        return;
    }
    const uint32_t runs = s_content.layout.nruns;
    const uint32_t nflat = s_content.layout.nflat;
    const uint32_t naprog = s_content.layout.naprog;
    uint32_t total = 0;
    for (uint32_t i = 0; i < naprog; i++) {
        total += s_content.layout.aprog[i].nv;
    }
    uint32_t int_us = 0, ps_us = 0;
    uint8_t *dst = (uint8_t *)heap_caps_malloc((size_t)s_content.px * NC_PX_BPP,
                                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint8_t *dst2 = (uint8_t *)heap_caps_malloc((size_t)s_content.px * NC_PX_BPP,
                                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint16_t *vbuf = (uint16_t *)heap_caps_malloc((size_t)total * sizeof(uint16_t),
                                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    uint16_t **vp = (uint16_t **)heap_caps_malloc((size_t)naprog * sizeof(uint16_t *),
                                                  MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (dst == NULL || dst2 == NULL || vbuf == NULL || vp == NULL) {
        heap_caps_free(dst);
        heap_caps_free(dst2);
        heap_caps_free(vbuf);
        heap_caps_free(vp);
        reply_json(ctx, NC4_CMD_APPLYTIME_RSP, "{\"err\":\"oom\"}");
        return;
    }
    uint32_t off = 0;
    for (uint32_t i = 0; i < naprog; i++) {
        vp[i] = vbuf + off;
        for (uint32_t k = 0; k < s_content.layout.aprog[i].nv; k++) {
            vbuf[off + k] = (uint16_t)((k * 37u + i * 101u) & 0x0FFFu);
        }
        off += s_content.layout.aprog[i].nv;
    }
    if (nc_px_layout_flatify_place(&s_content.layout, false) == ESP_OK) {
        for (int r = 0; r < 5; r++) {
            const int64_t t = esp_timer_get_time();
            (void)nc_px_layout_apply(&s_content.layout, vp, dst);
            const uint32_t us = (uint32_t)(esp_timer_get_time() - t);
            if (r == 0 || us < int_us) int_us = us;
        }
    }
    // 兩條 apply 路徑對唔對得上（flat 表 vs run 迴圈）：0 = 完全一樣。
    // 由非零底開始，所以「少寫一個 byte」（例如單通道冇順手清其餘 3 個）會即刻現形。
    uint32_t path_diff = nc_px_layout_apply_path_diff(&s_content.layout, vp, dst, dst2);
    if (nc_px_layout_flatify_place(&s_content.layout, true) == ESP_OK) {
        for (int r = 0; r < 5; r++) {
            const int64_t t = esp_timer_get_time();
            (void)nc_px_layout_apply(&s_content.layout, vp, dst);
            const uint32_t us = (uint32_t)(esp_timer_get_time() - t);
            if (r == 0 || us < ps_us) ps_us = us;
        }
    }
    heap_caps_free(dst);
    heap_caps_free(dst2);
    heap_caps_free(vbuf);
    heap_caps_free(vp);
    (void)hot_flat_place(&s_content.layout);
    char j[224];
    (void)snprintf(j, sizeof(j),
                   "{\"runs\":%u,\"nflat\":%u,\"apply_int_us\":%u,\"apply_ps_us\":%u,"
                   "\"path_diff\":%u,\"last_swap_us\":%u,\"px\":%u}",
                   (unsigned)runs, (unsigned)nflat,
                   (unsigned)int_us, (unsigned)ps_us, (unsigned)path_diff,
                   (unsigned)s_last_swap_us, (unsigned)s_content.px);
    reply_json(ctx, NC4_CMD_APPLYTIME_RSP, j);
}

// ── 0xF083 WRITEBENCH：量 PSRAM 四種寫入寬度＋encode 的散寫／多流讀 ──
// 為什麼要量：16×600 每幀的 CPU→PSRAM 動作只有三種 ——
//   ① apply 寫環格 38,400 B（4 B/px）
//   ② encode 讀環格 38,400 B（16 條 pointer 交錯行進）
//   ③ encode 寫 DMA 槽的 mask 28,800 B（每 3 個 word 寫 1 個 = stride 6 B 散寫）
// 已知「4 個 byte store 比 1 個 32-bit store 快 1.5×」（見 nc_px_layout.c apply_range 註解），
// 但未在同一塊 buffer／同一個 cache 狀態下量過四種寬度，而 encode 的散寫更加完全未量。
// 所以 12,360 µs 的 enc_us 一直拆唔開：唔知係散寫慢、多流讀慢、抑或 CPU 慢。
// 呢條指令用**真 DMA 槽**（slot 0）同**真 px×4 buffer** 量，數字可以直接同 enc_us 對比。
// 副作用：會寫爛一兩幀（slot 可能正在飛）→ 燈會閃一下，量完自動回復。
#define NC4_CMD_WRITEBENCH     0xF083
#define NC4_CMD_WRITEBENCH_RSP 0xF084

static volatile uint32_t s_bench_sink;

static uint32_t bench_once(uint8_t *p, uint32_t n, int kind)
{
    const int64_t t0 = esp_timer_get_time();
    const uint32_t seed = 0x1234567u + (uint32_t)kind;
    switch (kind) {
    case 0:                                    // libc memset（基準）
        memset(p, 0x5A, n);
        break;
    case 1:                                    // 逐 byte 順寫
        for (uint32_t i = 0; i < n; i++) {
            p[i] = (uint8_t)(seed + i);
        }
        break;
    case 2: {                                  // 16-bit 順寫（舊 encode 內圈）
        uint16_t *q = (uint16_t *)(void *)p;
        for (uint32_t i = 0; i < n / 2u; i++) {
            q[i] = (uint16_t)(seed + i);
        }
        break;
    }
    case 3: {                                  // 32-bit 順寫
        uint32_t *q = (uint32_t *)(void *)p;
        for (uint32_t i = 0; i < n / 4u; i++) {
            q[i] = seed + i;
        }
        break;
    }
    case 4: {                                  // encode 真寫法：word 1/4/7/10…（stride 6 B）
        uint16_t *q = (uint16_t *)(void *)p;
        const uint32_t nw = n / 2u;
        for (uint32_t t = 1; t + 2u < nw; t += 3u) {
            q[t] = (uint16_t)(seed + t);
        }
        break;
    }
    default: {                                 // encode 真讀法：16 條 pointer 交錯，每次 4 B
        const uint8_t *s[16];
        const uint32_t lane_px = n / 4u / 16u;
        uint32_t acc = 0;
        for (int k = 0; k < 16; k++) {
            s[k] = p + (size_t)k * (size_t)lane_px * 4u;
        }
        for (uint32_t i = 0; i < lane_px; i++) {
            for (int k = 0; k < 16; k++) {
                acc += *(const uint32_t *)(const void *)s[k];
            }
            for (int k = 0; k < 16; k++) {
                s[k] += 4;
            }
        }
        s_bench_sink = acc;
        break;
    }
    }
    return (uint32_t)(esp_timer_get_time() - t0);
}

// 5 次取最小：避開中斷／DMA 搶 bus 的一次性抖動。
static uint32_t bench_min(uint8_t *p, uint32_t n, int kind)
{
    uint32_t best = 0;
    for (int i = 0; i < 5; i++) {
        const uint32_t us = bench_once(p, n, kind);
        if (best == 0 || us < best) {
            best = us;
        }
    }
    return best;
}

static void on_writebench(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    uint8_t *slot = nc_i80_drv_slot_buf(0);
    const uint32_t slot_b = nc_i80_drv_slot_bytes();
    const uint32_t canvas_b = s_content.px * NC_PX_BPP;
    if (slot == NULL || slot_b == 0) {
        reply_json(ctx, NC4_CMD_WRITEBENCH_RSP, "{\"err\":\"no_slot\"}");
        return;
    }
    uint8_t *canvas = s_content.canvas;
    const bool canvas_tmp = (canvas == NULL || canvas_b == 0);
    if (canvas_tmp) {
        canvas = (uint8_t *)heap_caps_malloc(canvas_b ? canvas_b : 4u,
                                             MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (canvas == NULL) {
            reply_json(ctx, NC4_CMD_WRITEBENCH_RSP, "{\"err\":\"oom\"}");
            return;
        }
    }
    // 槽：memset／byte／u16／u32／mask 散寫；畫布：同樣五種 ＋ 16 流交錯讀。
    const uint32_t s_memset = bench_min(slot, slot_b, 0);
    const uint32_t s_b8 = bench_min(slot, slot_b, 1);
    const uint32_t s_u16 = bench_min(slot, slot_b, 2);
    const uint32_t s_u32 = bench_min(slot, slot_b, 3);
    const uint32_t s_mask = bench_min(slot, slot_b, 4);
    const uint32_t c_memset = bench_min(canvas, canvas_b, 0);
    const uint32_t c_u32 = bench_min(canvas, canvas_b, 3);
    const uint32_t c_read16 = bench_min(canvas, canvas_b, 5);
    if (canvas_tmp) {
        heap_caps_free(canvas);
    }
    char j[416];
    (void)snprintf(j, sizeof(j),
                   "{\"slot_b\":%u,\"canvas_b\":%u,\"px\":%u,"
                   "\"slot_at\":%08x,\"canvas_at\":%08x,"
                   "\"slot\":{\"memset\":%u,\"b8\":%u,\"u16\":%u,\"u32\":%u,\"mask\":%u},"
                   "\"canvas\":{\"memset\":%u,\"u32\":%u,\"read16\":%u},\"us\":1}",
                   (unsigned)slot_b, (unsigned)canvas_b, (unsigned)s_content.px,
                   (unsigned)(uintptr_t)slot, (unsigned)(uintptr_t)canvas,
                   (unsigned)s_memset, (unsigned)s_b8, (unsigned)s_u16, (unsigned)s_u32,
                   (unsigned)s_mask, (unsigned)c_memset, (unsigned)c_u32,
                   (unsigned)c_read16);
    reply_json(ctx, NC4_CMD_WRITEBENCH_RSP, j);
}

// 0xF081：逐幀間隔統計（payload[0]=1 → 先 reset）；回 0xF082。
static void on_stats(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (f != NULL && f->len >= 1 && f->data[0] == 1) {
        nc_render_stats_reset();
    }
    static char j[900];
    if (nc_render_stats_json(j, sizeof(j)) == 0) {
        reply_json(ctx, NC4_CMD_RENDER_STATS_RSP, "{\"err\":\"nodata\"}");
        return;
    }
    reply_json(ctx, NC4_CMD_RENDER_STATS_RSP, j);
}

static void on_pipeburn(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    uint32_t sec = 10;
    if (f->len >= 1) {
        sec = f->data[0];
    }
    nc_pipe_stats_burn(sec);
    char j[96];
    (void)snprintf(j, sizeof(j), "{\"ok\":1,\"burn_s\":%u}", (unsigned)sec);
    reply_json(ctx, NC4_CMD_PIPEBURN_RSP, j);
}

static void on_pipereset(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    nc_pipe_stats_reset();
    reply_json(ctx, NC4_CMD_PIPERESET_RSP, "{\"ok\":1,\"reset\":1}");
}

static const nc_action_t s_actions[] = {
    { NC4_CMD_SHOWFRAME, on_showframe, "pair" },
    { NC4_CMD_PIPESTATS, on_pipestats, "pair" },
    { NC4_CMD_PIPEBURN, on_pipeburn, "pair" },
    { NC4_CMD_PIPERESET, on_pipereset, "pair" },
    { NC4_CMD_PIXDIAG, on_pixdiag, "pair" },
    { NC4_CMD_FLATREAD, on_flatread, "pair" },
    { NC4_CMD_FLATTIME, on_flattime, "pair" },
    { NC4_CMD_APPLYTIME, on_applytime, "pair" },
    { NC4_CMD_RENDER_STATS, on_stats, "pair" },
    { NC4_CMD_WRITEBENCH, on_writebench, "pair" },
};

NC_ACTION_TABLE_DEF(nc_pair_task_table, "pair", s_actions);


#endif  // CONFIG_NETCORE_CONTENT
