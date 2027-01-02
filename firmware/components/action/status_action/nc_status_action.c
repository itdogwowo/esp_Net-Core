// nc_status_action.c — status 域（0x11xx）：STATUS_GET／STATUS_SET／ROUTE_GET。
//
// 2026-12-30：由 main.c（0x1101 STATUS_GET／0x1105 ROUTE_GET 同全部 status 砌 JSON
// 嘅 helper）同 file_action（0x1103 STATUS_SET／0x1104 STATUS_ACK）搬入。
//
// 邊界：
//   · main.c 持有 config probe／SD／開機計時／cid／decoder 數等 static globals；
//     status_action.c 用弱引用 nc_status_info_get() 每次查詢時取快照
//     （main.c 提供強定義；SD 交 USB 之後嘅狀態即時反映）。
//   · STATUS_SET 嘅 state／wifi.cred／fs_format 寫入仍然經 state／cred／store 層。
//   · 0x1105／0x1106 係 esp 擴充（唔喺 mp schema），同 0x1101 一樣屬 status 域。
#include "sdkconfig.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_log.h"
#include "esp_memory_utils.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "ff.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "nc4.h"
#include "nc4_bus.h"
#include "nc4_link.h"
#include "nc4_router.h"
#include "nc4_udp.h"
#include "nc4_ws.h"
#include "nc_action.h"
#include "nc_boot.h"
#include "nc_buf.h"
#include "nc_cache_tbl.h"
#include "nc_cfg.h"
#include "nc_cred.h"
#include "nc_hub.h"
#include "nc_log.h"
#include "nc_mode_catalog.h"
#include "nc_plan.h"
#include "nc_state.h"
#include "nc_state_api.h"
#include "nc_state_boot.h"
#include "nc_state_db.h"
#include "nc_state_schema.h"
#include "nc_status.h"
#include "nc_status_action.h"

// 同 main.c 一致：ETH 能力以 SOC 為準（C3／C6 冇 EMAC）。
// （原本喺 main.c；搬入 component 後要自己定義，否則 ws/udp 區塊會靜靜編掉。）
#define NC_HAS_ETH CONFIG_SOC_EMAC_SUPPORTED
#include "nc_store.h"
#include "nc_task.h"
#if defined(CONFIG_NETCORE_PIXEL) && CONFIG_NETCORE_PIXEL
#include "nc_px_nce.h"
#endif

static const char *TAG = "statusact";

// sys 域命令（status.json 已用 0x1101–0x1104；ROUTE 係 esp 擴充）
#define NC4_CMD_ROUTE_GET 0x1105
#define NC4_CMD_ROUTE_RSP 0x1106
#define STATUS_SET        0x1103
#define STATUS_ACK        0x1104

// main.c 提供：main 嘅 probe globals 快照（見 nc_status_action.h）。
extern bool nc_status_info_get(nc_status_info_t *out) __attribute__((weak));
// main/nc_wifi.c 提供（main component）；弱引用：冇 Wi-Fi 實作時回空物件。
extern size_t nc_wifi_json(char *buf, size_t cap) __attribute__((weak));

// 冇 main（host test）／未提供 hook 時嘅預設：等同「未探測」。
static void status_info(nc_status_info_t *out)
{
    memset(out, 0, sizeof(*out));
    out->cfg_app_ready = -1;
    out->cfg_fat_match = -1;
    out->sd_err = -100;
    out->sd_probe_errno = -1;
    out->sd_fr = -1;
    snprintf(out->sd_drive, sizeof(out->sd_drive), "-");
    out->ndec = 1;
    if (nc_status_info_get != NULL) {
        (void)nc_status_info_get(out);
    }
}

// hardware.json 嘅 SDIO[0]（同 main 以前嘅 sd_hw() 一樣：enable=0 → n_sdio=0）。
static const nc_sdio_cfg_t *sd_cfg(void)
{
    const nc_hardware_cfg_t *hw = nc_cfg_hardware();
    if (hw == NULL || hw->n_sdio <= 0) {
        return NULL;
    }
    return &hw->sdio[0];
}


// str_u16len 編碼（與 schema 的 str_u16len 一致：2B 長度前綴 + UTF-8）
//
// 回覆直接砌入 TX 幀：DATA = [len u16][json]，中間冇獨立工作區。
// 緩衝由 **decoder** 持有（`nc4_decoder_reply_buf()`，預設 PSRAM）：
// 每個 decode 任務私有、互不相撞，而且不再佔任務棧（以前每個 decode 棧上有 2,615 B）。
//
// 回覆建構器：整塊幀在呼叫者棧上。
//   nc4_reply_t r; char *j = reply_open(&r, ctx, CMD); …寫 j…; reply_send(&r, len);
// 兩個 decoder 各自一份，所以「砌 JSON」這件事本身不再需要全域鎖。
typedef struct {
    nc4_ctx_t *ctx;
    uint16_t cmd;
    uint8_t *frame;        // → nc4_decoder_reply_buf()，不在棧上
} nc4_reply_t;

// 回傳可寫的 JSON 區（容量 NC4_REPLY_JSON_MAX + 1，已清空）
static char *reply_open(nc4_reply_t *r, nc4_ctx_t *ctx, uint16_t cmd)
{
    r->ctx = ctx;
    r->cmd = cmd;
    r->frame = nc4_decoder_reply_buf(ctx->decoder);
    if (r->frame == NULL) {
        return NULL;      // decoder 建立時已經配置好，正常唔會發生
    }
    char *json = (char *)r->frame + NC4_HDR_LEN + 2;
    // ★ 整段清空：分頁會重用同一塊 frame，上一頁較長的殘留會令 strnlen 量到
    //   舊資料（真機見到 n=416 = 新 JSON 404 + 上一頁殘留 12 B → extra data）。
    memset(json, 0, NC4_REPLY_JSON_MAX + 1);
    return json;
}

static void reply_send(nc4_reply_t *r, size_t len)
{
    if (r->ctx == NULL || r->ctx->send == NULL || r->frame == NULL) {
        return;
    }
    if (len > NC4_REPLY_JSON_MAX) {
        // ⚠️ 超限是**缺陷**，不是「盡量送」：以前 clamp 之後送出半截 JSON，
        // 主機一定 parse 失敗，而且外面完全唔知發生咩事（見 tx-path-design §7）。
        // 現在回一個合法、帶數字的錯誤物件：主機可以照 parse，亦知道要分批問。
        const size_t need = len;
        char *json = (char *)r->frame + NC4_HDR_LEN + 2;
        len = (size_t)snprintf(json, NC4_REPLY_JSON_MAX + 1,
                               "{\"err\":\"reply_too_big\",\"need\":%u,\"cap\":%u}",
                               (unsigned)need, (unsigned)NC4_REPLY_JSON_MAX);
        ESP_LOGW(TAG, "[%s] 回覆超限（cmd 0x%04X）：需要 %u B > 上限 %u → 回錯誤物件",
                 r->ctx->source, (unsigned)r->cmd, (unsigned)need,
                 (unsigned)NC4_REPLY_JSON_MAX);
    }
    uint8_t *data = r->frame + NC4_HDR_LEN;   // DATA 區：2B 長度前綴 + JSON
    data[0] = (uint8_t)len;
    data[1] = (uint8_t)(len >> 8);

    // 就地打包：payload 指向 frame 自己的 DATA 區（pack_into 用 memmove，安全）
    const int total = nc4_pack_into(r->frame, NC4_REPLY_FRAME_MAX, r->cmd,
                                    nc4_reply_addr(r->ctx), data, 2 + len);
    if (total > 0) {
        r->ctx->send(r->ctx->send_arg, r->frame, (size_t)total);
    }
}

// 跟 schema 的 STATUS_RSP：payload = [len:u16][json][more:u8][timeout_ms:u16 LE]
// len 只包 JSON；尾段喺字串之外（mp_Net-Core/slave/schema/status.json）。
static esp_err_t reply_send_tail(nc4_reply_t *r, size_t json_len, uint8_t more, uint16_t timeout_ms)
{
    if (r->ctx == NULL || r->ctx->send == NULL || r->frame == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    // 用實際字串長度覆核：任何 jappend／snprintf 截斷都會令「回報長度」≠「實際長度」，
    // 主機就會讀多幾 byte（JSON extra data）。以 strlen 為準，唔一致就 log。
    {
        const char *jb = (const char *)r->frame + NC4_HDR_LEN + 2;
        const size_t real = strnlen(jb, NC4_REPLY_JSON_MAX);
        if (real < json_len) {
            ESP_LOGW(TAG, "status：頁長度校正 %u → %u", (unsigned)json_len, (unsigned)real);
            json_len = real;          // 只准縮：尾段本身會令 strnlen 多 2，唔可以跟佢脹
        }
    }
    if (json_len + 3 > NC4_REPLY_JSON_MAX) {
        reply_send(r, json_len);              // 超限：交返舊路徑（會回錯誤物件）
        return ESP_ERR_INVALID_SIZE;
    }
    uint8_t *data = r->frame + NC4_HDR_LEN;
    data[0] = (uint8_t)json_len;
    data[1] = (uint8_t)(json_len >> 8);
    uint8_t *tail = data + 2 + json_len;
    memset(tail, 0, 4);               // 舊尾段殘留會令下一頁 strnlen 量錯
    tail[0] = more;
    tail[1] = (uint8_t)timeout_ms;
    tail[2] = (uint8_t)(timeout_ms >> 8);
    const int total = nc4_pack_into(r->frame, NC4_REPLY_FRAME_MAX, r->cmd,
                                    nc4_reply_addr(r->ctx), data, 2 + json_len + 3);
    if (total <= 0) {
        return ESP_ERR_INVALID_SIZE;
    }
    // ★ 一定要檢查：link TX 滿了會回錯誤（nc4_link_send 會 drops++）。
    //   以前丟棄回傳值 → 頁面靜靜消失，主機只收到前面幾頁。
    return r->ctx->send(r->ctx->send_arg, r->frame, (size_t)total);
}

// 舊介面：已經有現成字串的（多數 handler）走這條
static void reply_json(nc4_ctx_t *ctx, uint16_t cmd, const char *json)
{
    if (ctx->send == NULL) {
        return;
    }
    nc4_reply_t r;
    char *dst = reply_open(&r, ctx, cmd);
    if (dst == NULL) {
        return;
    }
    const size_t n = strlen(json);
    if (n > NC4_REPLY_JSON_MAX) {
        // 唔可以截斷再送（會變成無效 JSON），亦唔可以 copy 落去（會越界）：
        // 直接交畀 reply_send 換成錯誤物件。
        reply_send(&r, n);
        return;
    }
    memcpy(dst, json, n);
    reply_send(&r, n);
}



// ── 0x1101 STATUS_GET → 0x1102 STATUS_RSP ──
// keys 語義照 mp 版：空 = 全部、"? "= 目錄、其餘逗號分隔

// ── 有界 JSON append ──
// snprintf 回的是「本來想寫多少」，off 可能超過 cap；直接拿 cap - off 下去會 size_t 下溢。
// 所有 status 區塊都走這裡。
static void jappend(char *buf, size_t cap, size_t *off, const char *fmt, ...)
{
    if (*off >= cap) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(buf + *off, cap - *off, fmt, ap);
    va_end(ap);
    if (n > 0) {
        *off += (size_t)n;
        if (*off >= cap) {
            *off = cap - 1;      // 截斷：保住 NUL，不要再往後寫
        }
    }
}

// 把子系統的 JSON 直接接到 buf + *off。
// 這些函式（nc_plan_json / nc_task_json / nc_mod_status_json …）都回傳「實際寫了幾多」，
// 所以**不需要中間緩衝**——這正是以前那些 static char plan[700] 存在的原因。
typedef size_t (*nc_json_fn)(char *buf, size_t cap);

static void jchain(char *buf, size_t cap, size_t *off, nc_json_fn fn)
{
    if (*off >= cap) {
        return;
    }
    *off += fn(buf + *off, cap - *off);
    if (*off >= cap) {
        *off = cap - 1;
    }
}

// 把一個 status 區塊接上去（自動補逗號）。以前是「砌入 part[] 再 jappend("%s")」，
// 現在直接接在同一個緩衝，少一次複製、少一塊 static。
static void status_add(char *buf, size_t cap, size_t *off, bool *first, nc_json_fn fn)
{
    if (*off >= cap) {
        return;
    }
    if (!*first) {
        jappend(buf, cap, off, ",");
    }
    jchain(buf, cap, off, fn);
    *first = false;
}

// ── status 的各區塊 ──
// 全部改成「寫入呼叫者給的緩衝並回傳長度」：沒有 static，所以兩個 decoder 同時
// 問 STATUS_GET 也不會互相踩（以前那 ~10 KB static 正是「開第二個 decoder」的硬阻塞）。

// log 管道（兩個核的 ESP_LOG → 每核 ring → 單一 consumer → CDC 出口）
static size_t status_put_log(char *buf, size_t cap)
{
    size_t off = 0;
    char lj[256];
    nc_log_json(lj, sizeof(lj));
    jappend(buf, cap, &off, "\"log\":%s", lj);
    return off;
}

// 執行期任務表（名稱 / 核 / 優先序 / stack 剩餘）。需要 CONFIG_FREERTOS_USE_TRACE_FACILITY。
// 用途：判斷每個 task 的 stack 到底用幾多，唔好靠估。
// CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS=y 時多兩個欄位：
//   · `rt_us`：兩核累計執行時間（µs，esp_timer 1 MHz）——主機取兩次樣本差額做分母；
//   · 每任務 `run`：累計執行時間（µs）。兩個都係累計值，唔係百分比。
#if CONFIG_FREERTOS_USE_TRACE_FACILITY
static size_t status_put_rt(char *buf, size_t cap)
{
    // 2026-12-26：新增 player_mix_loop 後系統 task 去到 25 個；原本 24 唔夠 →
    // uxTaskGetSystemState 回 0（status rt 空）。加到 40。
    static TaskStatus_t st[40];
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
    configRUN_TIME_COUNTER_TYPE total = 0;
    const UBaseType_t n = uxTaskGetSystemState(st, 40, &total);
#else
    const UBaseType_t n = uxTaskGetSystemState(st, 40, NULL);
#endif
    size_t off = 0;
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
    jappend(buf, cap, &off, "\"rt_us\":%lu,\"rt\":[", (unsigned long)total);
#else
    jappend(buf, cap, &off, "\"rt\":[");
#endif
    for (UBaseType_t i = 0; i < n && off < cap; i++) {
        // xCoreID = affinity（tskNO_AFFINITY = 可遷移；0/1 = 固定）。
        // 需要 CONFIG_FREERTOS_VTASKLIST_INCLUDE_COREID=y（本板已開）。
        // 顯示時把 tskNO_AFFINITY（0x7FFFFFFF）收成 -1，主機／文件統一講 -1。
#if (configTASKLIST_INCLUDE_COREID == 1)
        int core = (int)st[i].xCoreID;
        if (core == (int)tskNO_AFFINITY) {
            core = -1;
        }
        jappend(buf, cap, &off, "%s{\"n\":\"%s\",\"prio\":%u,\"core\":%d,\"hwm\":%u",
                (i != 0) ? "," : "", st[i].pcTaskName,
                (unsigned)st[i].uxCurrentPriority,
                core,
                (unsigned)st[i].usStackHighWaterMark);
#else
        jappend(buf, cap, &off, "%s{\"n\":\"%s\",\"prio\":%u,\"hwm\":%u",
                (i != 0) ? "," : "", st[i].pcTaskName,
                (unsigned)st[i].uxCurrentPriority,
                (unsigned)st[i].usStackHighWaterMark);
#endif
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
        jappend(buf, cap, &off, ",\"run\":%lu}",
                (unsigned long)st[i].ulRunTimeCounter);
#else
        jappend(buf, cap, &off, "}");
#endif
    }
    jappend(buf, cap, &off, "]");
    return off;
}
#endif



// 設定檔宣稱的腳位對照（照 hardware.json，不是實測值）：
//   "CLK7 CMD6 D0=15 D1=16 D2=4 D3=5"
// 用途：一眼看出 config 與手冊/原理圖是否同一個次序（data[0..3] = D0..D3）。
static const char *sd_pins_txt(void)
{
    static char t[64];
    const nc_sdio_cfg_t *e = sd_cfg();
    if (e == NULL) {
        return "-";
    }
    if (e->width == 4) {
        snprintf(t, sizeof(t), "CLK%d CMD%d D0=%d D1=%d D2=%d D3=%d", (int)e->clk, (int)e->cmd,
                 (int)e->d[0], (int)e->d[1], (int)e->d[2], (int)e->d[3]);
    } else {
        snprintf(t, sizeof(t), "CLK%d CMD%d D0=%d（1-bit，只用 data[0]）", (int)e->clk, (int)e->cmd,
                 (int)e->d[0]);
    }
    return t;
}

// SD 卡現在的 FAT 卷標（主機看到的名字）；讀不到就 "-"
static const char *sd_label_now(const nc_status_info_t *in)
{
    static char lbl[16];
    snprintf(lbl, sizeof(lbl), "-");
    if (in->sd_vfs_mounted) {
        if (f_getlabel(in->sd_drive, lbl, NULL) != FR_OK) {
            snprintf(lbl, sizeof(lbl), "?");
        }
    }
    return lbl;
}

// 每一個 FatFS 邏輯磁碟的實況：FRESULT + 容量。
// 這係「/sd 到底掛到邊個磁碟」唯一講得清的地方 —— 價格很便宜。
static const char *sd_drives_json(void)
{
    static char js[192];
    size_t off = 0;
    js[off++] = '[';
    for (int d = 0; d < 3; d++) {
        char drv[4];
        snprintf(drv, sizeof(drv), "%d:", d);
        FATFS *fs = NULL;
        DWORD nclst = 0;
        const FRESULT fr = f_getfree(drv, &nclst, &fs);
        uint64_t mb = 0;
        if (fr == FR_OK && fs != NULL) {
            mb = (uint64_t)nclst * fs->csize * fs->ssize / (1024ull * 1024ull);
        }
        off += (size_t)snprintf(js + off, sizeof(js) - off, "%s{\"d\":%d,\"fr\":%d,\"mb\":%llu}",
                                (d == 0) ? "" : ",", d, (int)fr, (unsigned long long)mb);
        if (off >= sizeof(js) - 48) {
            break;
        }
    }
    if (off < sizeof(js) - 2) {
        js[off++] = ']';
        js[off] = '\0';
    }
    return js;
}

static size_t status_put_storage(char *buf, size_t cap)
{
    nc_status_info_t in;
    status_info(&in);
    size_t off = 0;
    char boot[96];
    nc_boot_json(boot, sizeof(boot));   // {"prov":1,"fmtq":0,"degr":0,"fw_new":0}

    // UI 要一個「Free / Total」meter。f_getfree 回 free clusters；
    // total = (n_fatent - 2) × cluster size（FatFS 的保留區）。單位 = bytes（同 UI 一致）。
    uint32_t free_b = 0;
    uint32_t total_b = 0;
    const char *drv = nc_store_fs_drive();
    if (drv != NULL) {
        FATFS *fs = NULL;
        DWORD nclst = 0;
        if (f_getfree(drv, &nclst, &fs) == FR_OK && fs != NULL) {
            const uint64_t csize = (uint64_t)fs->csize * fs->ssize;
            free_b = (uint32_t)((uint64_t)nclst * csize);
            total_b = (uint32_t)((uint64_t)(fs->n_fatent > 2 ? fs->n_fatent - 2 : 0) * csize);
        }
    }

    // FAT 現在在誰手上、裝置能不能直接讀；app_decl / cfg_errno = 宣告階段的探測結果。
    // boot = state manager 的開機狀態（provisioned / format_pending / degraded / fw_new）
    jappend(buf, cap, &off,
            "\"storage\":{\"mode\":\"%s\",\"app_ready\":%d,\"boot\":%s,"
            "\"free\":%u,\"total\":%u,"
            "\"app_decl\":%d,\"cfg_errno\":%d,\"cfg_open\":%d,"
            "\"cfg_hdr\":\"%02X%02X%02X%02X\",\"fmt\":%d,\"reconn_hwm\":%u,"
            "\"sd\":{\"en\":%d,\"mnt\":\"%s\",\"mb\":%llu,\"vfs_mb\":%llu,"
            "\"pins\":\"%s\",\"lbl\":\"%s\",\"host\":%d,\"drv\":\"%s\",\"fr\":%d,\"probe\":%d,"
            "\"sv_err\":%d,\"err\":%d,"
            "\"drives\":%s}}",
            nc_store_mode_name(), nc_store_app_ready() ? 1 : 0, boot,
            (unsigned)free_b, (unsigned)total_b,
            in.cfg_app_ready, in.cfg_errno, in.cfg_open_ok,
            (unsigned)(in.cfg_hdr & 0xFF), (unsigned)((in.cfg_hdr >> 8) & 0xFF),
            (unsigned)((in.cfg_hdr >> 16) & 0xFF), (unsigned)((in.cfg_hdr >> 24) & 0xFF),
            in.fmt_err, (unsigned)nc_store_reconn_hwm(),
            sd_cfg() != NULL ? 1 : 0,
            NC_STORE_SD_MOUNT,
            (unsigned long long)in.sd_mb, (unsigned long long)in.sd_vfs_mb,
            sd_pins_txt(), sd_label_now(&in), nc_store_sd_on_usb() ? 1 : 0,
            in.sd_drive, in.sd_fr, in.sd_probe_errno, in.sd_statvfs_errno, in.sd_err,
            sd_drives_json());
    return off;
}



static size_t status_put_cfg(char *buf, size_t cap)
{
    nc_status_info_t in;
    status_info(&in);
    size_t off = 0;
    char cj[512];
    nc_cfg_json(cj, sizeof(cj));
    jappend(buf, cap, &off, "\"cfg\":%s", cj);
    {
        // act：build-time 表只作對照；**run**=今次開機真正生效（由 typed cfg 計）。
        // 數由 main 的 nc_status_info_get() 計好（nc_port_* 住 main 嘅 generated 檔）。
        jappend(buf, cap, &off,
                ",\"act\":{\"src\":%u,\"n\":%u,\"build_en\":%u,"
                "\"run_en\":%u,\"run\":\"%s\",\"fat\":%u,\"match\":%d}",
                in.act_src, in.act_n,
                in.act_build_en, in.act_run_en, in.act_run,
                (unsigned)in.cfg_fat_hash, in.cfg_fat_match);
    }
    jappend(buf, cap, &off,
            ",\"t\":{\"cfg_us\":%u,\"state_us\":%u,\"store_us\":%u}",
            (unsigned)in.cfg_parse_us, (unsigned)in.state_sync_us,
            (unsigned)in.cred_boot_us);
    if (nc_cfg_system() != NULL) {
        uint32_t fmv = 0;
        const bool fm_ok = nc_state_get_u32(NC_KEY_SYS_FRAME_MS, &fmv);
        jappend(buf, cap, &off, ",\"fm\":%d,\"dirty\":%u",
                fm_ok ? (int)fmv : -1, (unsigned)nc_state_dirty_count());
        jappend(buf, cap, &off,
                ",\"sys\":{\"frame_ms\":%u,\"px\":%u,\"log\":%u,\"cid\":\"%s\"}",
                (unsigned)nc_cfg_system()->frame_interval_ms,
                (unsigned)nc_cfg_system()->num_pixels,
                (unsigned)nc_cfg_system()->log_debug_mode,
                nc_cfg_system()->cid);
    }
    const nc_state_boot_result_t *st = nc_state_boot_last();
    if (st != NULL) {
        jappend(buf, cap, &off,
                ",\"state\":{\"hit\":%u,\"cmp_ok\":%u,\"rebuilt\":%u,\"fast\":%u,"
                "\"fp\":%u,\"nfiles\":%u,"
                "\"src\":%u,\"n\":%u,\"bytes\":%u,\"mism\":%u,\"first\":%u,"
                "\"store\":%u,\"cap\":%u,\"apply\":%u,\"inactive\":%u}",
                st->hit ? 1u : 0u, st->cmp_ok ? 1u : 0u, st->rebuilt ? 1u : 0u,
                st->fast_path ? 1u : 0u,
                (unsigned)nc_state_boot_file_fp(), (unsigned)nc_state_boot_n_files(),
                (unsigned)st->src_hash, (unsigned)st->n_records,
                (unsigned)st->bytes, (unsigned)st->n_mismatch,
                (unsigned)st->first_diff,
                (unsigned)((nc_state_boot_store() != NULL)
                               ? nc_state_boot_store()->n : 0u),
                (unsigned)nc_state_store_cap(nc_state_boot_store()),
                (unsigned)in.state_apply_n,
                (unsigned)((st != NULL) ? st->n_inactive : 0u));
    }
    // 權威 DB（NCSTORE）：n／gen／dirty。
    //   gen 每次成功 flush +1；同值寫入唔算 dirty，所以「重開機 gen 不變」
    //   就證明冇白白重寫 FAT（憑證 mark_good 那條路）。
    jappend(buf, cap, &off,
            ",\"db\":{\"n\":%u,\"gen\":%u,\"dirty\":%u}",
            (unsigned)(nc_db_ready() ? nc_db_count() : 0u),
            (unsigned)(nc_db_ready() ? nc_db_generation() : 0u),
            nc_db_dirty() ? 1u : 0u);
    // 模式目錄（NCMODES）：source（0 無／1 local／2 remote）＋筆數。
    jappend(buf, cap, &off, ",\"modes\":{\"src\":%u,\"n\":%u}",
            (unsigned)nc_mode_catalog_source(),
            (unsigned)nc_mode_catalog_count());
    // schema registry：一份宣告（schema/state-keys.json）→ 生成的表。
    //   ver／crc 同 build 對數；bad = 由 cfg 造的 record 同 schema 唔一致（要修）；
    //   dirty = 今次開機經 nc_state_set_* 改過幾個 key（只改 RAM，reboot 會重算）。
    jappend(buf, cap, &off,
            ",\"schema\":{\"ver\":%u,\"crc\":%u,\"keys\":%u,\"units\":%u,"
            "\"bad\":%u,\"dirty\":%u}",
            (unsigned)nc_state_schema_version(), (unsigned)nc_state_schema_crc(),
            (unsigned)nc_state_key_count(), (unsigned)nc_state_unit_count(),
            (unsigned)((st != NULL) ? st->n_schema_bad : 0u),
            (unsigned)nc_state_dirty_count());
    return off;
}



// 已註冊指令清單：{"c":0x1101,"o":"status"}。
// 用途：主機可以逐條打一次，令 HWM 覆蓋**全部** handler ——
// 間接呼叫（函數指標）令靜態呼叫圖看不到這一段，唯一可靠的方法就是把表列出來跑一遍。
// 2026-12-30：直接讀 nc_action_all()（decoder 表本身就係嗰份，nc4_decoder_at 都係讀它）。
static size_t status_put_cmds(char *buf, size_t cap)
{
    size_t off = 0;
    jappend(buf, cap, &off, "\"cmds\":[");
    // 順便做完整性檢查：排序 + 每條都查得回自己（= dispatch 找得到）。
    // 呢個係「加咗一條指令但靜靜咁冇人叫到」最便宜的防護。
    unsigned n = 0, unsorted = 0, lookup_bad = 0, null_fn = 0;
    uint16_t prev = 0;
    const nc_action_t *all = nc_action_all();
    const size_t total = nc_action_count();
    for (size_t i = 0; all != NULL && i < total; i++) {
        const uint16_t cmd = all[i].cmd;
        const char *owner = all[i].owner;
        const nc4_handler_t h = all[i].fn;
        if (h == NULL) {
            null_fn++;
        }
        if (nc_action_find(cmd) != h) {
            lookup_bad++;
        }
        if (n > 0 && cmd < prev) {
            unsorted++;
        }
        prev = cmd;
        n++;
        jappend(buf, cap, &off, "%s{\"c\":%u,\"o\":\"%s\"}",
                (n > 1) ? "," : "", (unsigned)cmd, owner ? owner : "-");
    }
    jappend(buf, cap, &off,
            "],\"verify\":{\"n\":%u,\"unsorted\":%u,\"lookup_bad\":%u,\"null_fn\":%u,\"bytes\":%u}",
            n, unsorted, lookup_bad, null_fn, (unsigned)nc_action_bytes());
    return off;
}


static size_t status_put_sys(char *buf, size_t cap)
{
    nc_status_info_t in;
    status_info(&in);
    size_t off = 0;
    // 版本只有一個來源：app descriptor 的 PROJECT_VER（build 時由 git describe 注入）。
    // 唔好再硬編 "0.1.2"——否則 status／OTA／image 三方版本會唔一致。
    const esp_app_desc_t *app = esp_app_get_description();
    const char *fw_ver = (app != NULL && app->version[0] != '\0') ? app->version : "?";
    jappend(buf, cap, &off,
            "\"sys\":{\"chip\":\"%s\",\"fw\":\"%s\",\"app\":\"%02x%02x%02x%02x\",\"heap\":%u,\"up_s\":%lld,"
            "\"idf\":\"%s\",\"cid\":%u,\"ndec\":%d,"
            // 三種 heap 分開報：內部 / DMA 用 / PSRAM。冇呢三個數字，
            // 「搬去 PSRAM 到底有冇用」只能靠估。
            "\"h_int\":%u,\"h_dma\":%u,\"h_ps\":%u,\"rep_ps\":%d,\"rst\":%d}",
            CONFIG_IDF_TARGET,
            fw_ver,
            (unsigned)esp_app_get_description()->app_elf_sha256[0],
            (unsigned)esp_app_get_description()->app_elf_sha256[1],
            (unsigned)esp_app_get_description()->app_elf_sha256[2],
            (unsigned)esp_app_get_description()->app_elf_sha256[3],
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
            (long long)(esp_timer_get_time() / 1000000),
            esp_get_idf_version(), (unsigned)in.cid, in.ndec,
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
            (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
            in.rep_ps,
            (int)esp_reset_reason());
    return off;
}

// 靜態／動態分開報（2026-11-27）：`.bss`＋`.data` 係**開機前就定死**的靜態量，
// plan 的 carve 才係「按 cfg／掃描量度」申請的動態量。用 linker symbol 量，唔靠估算。
extern char _bss_start, _bss_end, _data_start, _data_end;

static size_t status_put_mem(char *buf, size_t cap)
{
    size_t off = 0;
    const size_t bss = (size_t)(&_bss_end - &_bss_start);
    const size_t data = (size_t)(&_data_end - &_data_start);
    jappend(buf, cap, &off, "\"mem\":{\"static\":{\"bss\":%u,\"data\":%u,\"total\":%u},\"plan\":",
            (unsigned)bss, (unsigned)data, (unsigned)(bss + data));
    jchain(buf, cap, &off, nc_plan_json);
    jappend(buf, cap, &off, ",\"hub\":");
    jchain(buf, cap, &off, nc_hub_registry_json);
    // 統一緩衝（nc_buf）：格數／位置／off·len／換手 gén／四方向 copy 帳。
    // 設計見 docs/03_notes/buffers.md；用法模式見 buffer-patterns.md。
    jappend(buf, cap, &off, ",\"buf\":");
    jchain(buf, cap, &off, nc_buf_json);
    jappend(buf, cap, &off, "}");
    return off;
}

static size_t status_put_provides(char *buf, size_t cap)
{
    size_t off = 0;
    jappend(buf, cap, &off, "\"provides\":");
    jchain(buf, cap, &off, nc_provide_list_json);
    return off;
}

// nc_wifi_json 只回物件本體（模組不認得 STATUS 的 key），外層要補 "wifi": 前綴。
// 以前直接 status_add(nc_wifi_json) → 出咗 `...],{"compiled":0,...}` 呢個無 key 的成員，
// 整份 STATUS 即刻變成非法 JSON。
static size_t status_put_wifi(char *buf, size_t cap)
{
    size_t off = 0;
    jappend(buf, cap, &off, "\"wifi\":");
    if (nc_wifi_json != NULL) {
        jchain(buf, cap, &off, nc_wifi_json);
    } else {
        jappend(buf, cap, &off, "{}");
    }
    return off;
}

// bus 統計（S3／P4 都要；WS／UDP 只有 P4 有）
static size_t status_put_net(char *buf, size_t cap)
{
    size_t off = 0;
    jappend(buf, cap, &off, "\"net\":{\"bus\":");
    jchain(buf, cap, &off, nc4_bus_stats_json);
    // 出口（轉寄）統計：frames = 成功交出的幀、drops = 目的通道拒收／短送。
    // 轉寄的資料來源 handler 返回後就失效，所以 drops 只可以記錄，唔可以重試。
    jappend(buf, cap, &off, ",\"links\":");
    jchain(buf, cap, &off, nc4_link_json);
    jappend(buf, cap, &off, ",\"fwd\":");
    jchain(buf, cap, &off, nc4_fwd_json);
#if NC_HAS_ETH
    jappend(buf, cap, &off, ",\"ws\":");
    jchain(buf, cap, &off, nc4_ws_json);
    jappend(buf, cap, &off, ",\"udp\":");
    jchain(buf, cap, &off, nc4_udp_json);
#endif
    jappend(buf, cap, &off, "}");
    return off;
}

// 任務表（含每個 loop 的核心、量測）。"task" / "modules" / "svc" 都是舊名，照樣接受。
static size_t status_put_tasks(char *buf, size_t cap)
{
    size_t off = 0;
    jappend(buf, cap, &off, "\"tasks\":");
    jchain(buf, cap, &off, nc_task_json);
    return off;
}

static bool keys_want(const char *keys, const char *name)
{
    if (keys == NULL || keys[0] == '\0' || strcmp(keys, "all") == 0) {
        return true;
    }
    size_t n = strlen(name);
    const char *p = keys;
    while (*p) {
        while (*p == ',' || *p == ' ') p++;
        if (strncmp(p, name, n) == 0) {
            return true;
        }
        while (*p && *p != ',') p++;
    }
    return false;
}

// ── 0x1101 STATUS_GET → 0x1102 STATUS_RSP ──
// keys 語義照 mp 版：空 = 全部、"? "= 目錄、其餘逗號分隔
static size_t status_put_ncm(char *buf, size_t cap);   // 定義喺下面（自註冊區塊）
#if defined(CONFIG_NETCORE_PIXEL) && CONFIG_NETCORE_PIXEL
static size_t status_put_nce(char *buf, size_t cap);   // .nce 值流信箱（診斷）
#endif

// status 區塊的固定次序（＝分頁次序）。主機只靠 `more` 決定仲要唔要收下一幀，
// 所以次序一定要穩定：唔可以跟容量或時間變。
typedef struct {
    const char *name;
    size_t (*fn)(char *buf, size_t cap);
    // 已知可能超過一頁的 block（實測上限）。大過 cap 就**唔叫 fn**，
    // 直接回 block_too_big —— 唔係省時間，係防止 fn 寫爆 frame（會令後面的頁消失）。
    uint16_t known_max;
} status_block_t;

// 放唔落一頁的 block：告訴主機要用哪條專用指令（唔好只講「太大」）。
static const char *status_hint(const char *key)
{
    if (key == NULL) {
        return NULL;
    }
    if (strcmp(key, "tasks") == 0) {
        return "0x1005";
    }
    if (strcmp(key, "cmds") == 0) {
        return "nc4.py raw 0x1101 可分批；或用專用指令";
    }
    return NULL;
}

// 顯示（TFT＋LVGL）：NC_TFT／NC_LVGL 建置才有；main.c 唔 include UI/driver 標頭，
// 用 weak symbol 由 component 自己填 JSON（冇就回 en=0）。
__attribute__((weak)) size_t nc_display_status_json(char *buf, size_t cap);
__attribute__((weak)) size_t nc_display_pages_json(char *buf, size_t cap);
__attribute__((weak)) size_t nc_clock_json(char *buf, size_t cap);
// player compositor status（NC_PLAYER build 才有；weak NULL → en=0）。
__attribute__((weak)) size_t nc_player_mix_comp_json(char *buf, size_t cap);

static size_t status_put_clock(char *buf, size_t cap)
{
    if (nc_clock_json != NULL) {
        return nc_clock_json(buf, cap);
    }
    const int n = snprintf(buf, cap, "\"clock\":{\"en\":0}");
    return (n > 0) ? (size_t)n : 0;
}

static size_t status_put_pages(char *buf, size_t cap)
{
    if (nc_display_pages_json != NULL) {
        return nc_display_pages_json(buf, cap);
    }
    const int n = snprintf(buf, cap, "\"pages\":{\"en\":0}");
    return (n > 0) ? (size_t)n : 0;
}

static size_t status_put_display(char *buf, size_t cap)
{
    if (nc_display_status_json != NULL) {
        return nc_display_status_json(buf, cap);
    }
    const int n = snprintf(buf, cap, "\"display\":{\"en\":0}");
    return (n > 0 && (size_t)n < cap) ? (size_t)n : 0;
}

static size_t status_put_comp(char *buf, size_t cap)
{
    if (nc_player_mix_comp_json != NULL) {
        return nc_player_mix_comp_json(buf, cap);
    }
    const int n = snprintf(buf, cap, "\"comp\":{\"en\":0}");
    return (n > 0 && (size_t)n < cap) ? (size_t)n : 0;
}

static size_t status_put_cache(char *buf, size_t cap)
{
    return nc_cache_tbl_status_json(buf, cap);
}

static const status_block_t k_status_blocks[] = {
    { "sys", status_put_sys, 0 },
    { "storage", status_put_storage, 0 },
    { "cfg", status_put_cfg, 0 },
    { "cache", status_put_cache, 0 },
    { "log", status_put_log, 0 },
#if CONFIG_FREERTOS_USE_TRACE_FACILITY
    { "rt", status_put_rt, 0 },
#endif
    { "mem", status_put_mem, 1700 },
    { "provides", status_put_provides, 0 },
    { "tasks", status_put_tasks, 3200 },
    { "wifi", status_put_wifi, 0 },
    { "cmds", status_put_cmds, 5000 },
    { "net", status_put_net, 0 },
    { "display", status_put_display, 0 },
    { "comp", status_put_comp, 0 },
    { "pages", status_put_pages, 0 },
    { "clock", status_put_clock, 0 },
#if defined(CONFIG_NETCORE_PIXEL) && CONFIG_NETCORE_PIXEL
    { "nce", status_put_nce, 0 },      // .nce 值流信箱：pub 次數＋bytes
#endif
    { "ncm", status_put_ncm, 0 },      // 自註冊區塊（test-only）排最後，頁界穩定
};
#define NC_STATUS_BLOCKS (sizeof(k_status_blocks) / sizeof(k_status_blocks[0]))

// 元件自註冊的區塊（目前只有 ncm，test-only）。值由 nc_status 取，
// main 唔需要識佢係邊個 —— 冇註冊就寫 {}（合法性優先）。
#if defined(CONFIG_NETCORE_PIXEL) && CONFIG_NETCORE_PIXEL
// ⚠ 唯讀 32-bit 計數，**唔 copy payload**：nce 係「單 writer（ncm 模組任務）／
// 單 reader（pixel effect 任務）」雙緩衝契約；status 喺 decode 任務讀，如果又
// copy 一份就變第二個 reader（跨核競態）。要睇值用 pixel 自己嘅診斷。
static size_t status_put_nce(char *buf, size_t cap)
{
    const int k = snprintf(buf, cap, "\"nce\":{\"pub\":%u,\"px\":%u}",
                           (unsigned)nc_px_nce_seq(), (unsigned)nc_px_nce_bytes());
    return (k > 0) ? (size_t)k : 0;
}
#endif

static size_t status_put_ncm(char *buf, size_t cap)
{
    // ⚠ 契約：每個 status_put_* **自己寫 "key":**（jchain 只接字串，唔補 key）。
    // 之前只回 "{}" → 整頁變成 {{}}（非法 JSON）。
    const int k = snprintf(buf, cap, "\"ncm\":");
    if (k < 0 || (size_t)k >= cap) {
        return 0;
    }
    const size_t room = cap - (size_t)k;
    const size_t n = nc_status_value("ncm", buf + k, room);
    // 防禦：provider 回的長度一定要 < room（唔可以等於／超過），否則整頁會爆界、
    // 之後的 jappend 會踩到 frame 外面 → 主機一頁都收唔到（真機 sys,ncm 就係咁）。
    if (n > 0 && n < room) {
        buf[k + n] = '\0';
        return (size_t)k + n;
    }
    const int e = snprintf(buf + k, room, "{}");
    return (e > 0 && (size_t)e < room) ? ((size_t)k + (size_t)e) : 0;
}

static bool status_block_wanted(const status_block_t *b, const char *keys)
{
    return keys_want(keys, b->name) ||
           (strcmp(b->name, "tasks") == 0 && keys_want(keys, "task"));
}

static void on_status_get(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    // keys 是 str_u16len：2B 長度 + 內容
    char keys[64] = {0};
    if (f->len >= 2) {
        uint16_t klen = (uint16_t)(f->data[0] | (f->data[1] << 8));
        if (klen < sizeof(keys) && 2 + klen <= f->len) {
            memcpy(keys, f->data + 2, klen);
        }
    }

    if (strcmp(keys, "?") == 0) {
        // 目錄由 k_status_blocks 即時砌（包 cache／display／pages／clock／nce 等
        // 條件 block）——唔好再手抄一份：2026-12-14 加 cache 就係手抄漏咗。
        char list[256] = {0};
        size_t lo = 0;
        bool first = true;
        for (size_t i = 0; i < NC_STATUS_BLOCKS; i++) {
            const int w = snprintf(list + lo, sizeof(list) - lo, "%s\"%s\"",
                                   first ? "" : ",", k_status_blocks[i].name);
            if (w <= 0 || (size_t)w >= sizeof(list) - lo) {
                break;
            }
            lo += (size_t)w;
            first = false;
        }
        char out[320];
        const int n = snprintf(out, sizeof(out), "{\"keys\":[%s]}", list);
        if (n > 0 && (size_t)n < sizeof(out)) {
            reply_json(ctx, NC4_CMD_STATUS_RSP, out);
        } else {
            reply_json(ctx, NC4_CMD_STATUS_RSP, "{\"keys\":[]}");
        }
        return;
    }

    // 尾段 3 B：more(u8) ＋ timeout_ms(u16 LE)。JSON **永遠唔准食到佢**
    // （協議見 docs/03_notes/reply-paging.md；schema 在 mp_Net-Core/slave/schema/status.json）。
    const size_t cap = NC4_REPLY_JSON_MAX + 1 - 3;

    // 由便宜排到貴：真係放唔落的時候，至少前面幾項係完整嘅。
    // （全部 key 加埋大約 5.8 KB，一個 2.6 KB 的幀一定裝唔落 —— 所以「空 keys」係
    //   「盡量裝」，唔係「保證全部」。要齊就分批問。）
    // 分頁：一頁一個 key，逐幀送出（裝置推）。more=1 = 仲有下一幀，
    // 主機唔使問、只係繼續收。timeout_ms 暫 0（burst：下一幀已經喺路上）。
    size_t wanted = 0;
    for (size_t i = 0; i < NC_STATUS_BLOCKS; i++) {
        if (status_block_wanted(&k_status_blocks[i], keys)) {
            wanted++;
        }
    }
    if (wanted == 0) {
        reply_json(ctx, NC4_CMD_STATUS_RSP, "{}");
        return;
    }
    size_t sent = 0;
    for (size_t i = 0; i < NC_STATUS_BLOCKS; i++) {
        if (!status_block_wanted(&k_status_blocks[i], keys)) {
            continue;
        }
        sent++;
        nc4_reply_t rr;
        char *j = reply_open(&rr, ctx, NC4_CMD_STATUS_RSP);
        if (j == NULL) {
            return;
        }
        size_t o = 0;
        bool f1 = true;
        jappend(j, cap, &o, "{");
        if (k_status_blocks[i].known_max != 0 && k_status_blocks[i].known_max > cap - 32) {
            // 已知放唔落：唔叫 fn（佢可能寫爆 frame）；明示、但仍然繼續下一頁。
            const char *hint = status_hint(k_status_blocks[i].name);
            if (hint != NULL) {
                jappend(j, cap, &o,
                        "\"err\":\"block_too_big\",\"key\":\"%s\",\"hint\":\"%s\"",
                        k_status_blocks[i].name, hint);
            } else {
                jappend(j, cap, &o, "\"err\":\"block_too_big\",\"key\":\"%s\"",
                        k_status_blocks[i].name);
            }
            // 唔喺度收尾：下面統一的 else 會補 "}"（重複會變 extra data）。
        } else {
            status_add(j, cap, &o, &f1, k_status_blocks[i].fn);
        }
        if (o >= cap - 1) {
            // 單一 block 自己就爆（例如 cmds 4.9 KB）：**唔可以 return**，
            // 否則後面所有 key（net／ncm）永遠收唔到。回一個合法錯誤頁，
            // 但仍然保留 more（仲有下一頁）。
            o = 0;
            const char *hint2 = status_hint(k_status_blocks[i].name);
            if (hint2 != NULL) {
                jappend(j, cap, &o,
                        "{\"err\":\"block_too_big\",\"key\":\"%s\",\"hint\":\"%s\"}",
                        k_status_blocks[i].name, hint2);
            } else {
                jappend(j, cap, &o, "{\"err\":\"block_too_big\",\"key\":\"%s\"}",
                        k_status_blocks[i].name);
            }
        } else {
            jappend(j, cap, &o, "}");
        }
        // 逐頁送；TX 滿就讓一讓（vTaskDelay(1)）再試。
        // timeout_ms 報 10 ms：主機見到 more=1 就等呢個時間再收。
        const uint8_t more = (sent < wanted) ? 1 : 0;
        // 主機會一直等「下一頁」或者「冇了」。所以**唔用重試次數**（魔法數字）：
        // 一直重試到 link 接受為止（本地 link，正常幾 ms 就排空），上限用**時間**
        // 而唔係次數。真係送唔出 → 一定要補一頁 more=0 講清楚，唔可以無聲消失。
        esp_err_t serr = reply_send_tail(&rr, o, more, 10);
        const int64_t t_begin = esp_timer_get_time();
        while (serr != ESP_OK && (esp_timer_get_time() - t_begin) < 2000000) {
            vTaskDelay(1);
            serr = reply_send_tail(&rr, o, more, 10);
        }
        if (serr != ESP_OK) {
            ESP_LOGW(TAG, "status：第 %u 頁送唔出（%s）→ 補一頁 more=0 收尾",
                     (unsigned)sent, esp_err_to_name(serr));
            nc4_reply_t ra;
            char *ja = reply_open(&ra, ctx, NC4_CMD_STATUS_RSP);
            if (ja != NULL) {
                size_t oa = 0;
                jappend(ja, cap, &oa, "{\"err\":\"paging_abort\"}");
                (void)reply_send_tail(&ra, oa, 0, 0);
            }
            return;
        }
    }
}



// ── 0x1105 ROUTE_GET → 0x1106 ROUTE_RSP ──
// 查「邊條線去邊個核」。表本身在 nc4_router，開機時由 system.json 的 nc4.routes[] 填。
// 以前只有開機 log 印一次，出貨之後查唔到；現在可以隨時問。
static void on_route_get(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)f;
    nc4_reply_t r;
    char *json = reply_open(&r, ctx, NC4_CMD_ROUTE_RSP);
    const size_t n = nc4_router_json(json, NC4_REPLY_JSON_MAX + 1);
    reply_send(&r, n);
}




// ── 0x1103 STATUS_SET → 0x1104 STATUS_ACK ──
// 本版只認 System.file_mode（0 = 交還 host、1 = 裝置接管）、fs_format、log_debug_mode、
// 通用 state 寫入同 WiFi 憑證。2026-12-30 由 file_action 搬入（status 域命令）。

static void send_payload(nc4_ctx_t *ctx, uint16_t cmd, const uint8_t *p, size_t n)
{
    if (ctx == NULL || ctx->send == NULL || n > NC4_MAX_PAYLOAD) {
        return;
    }
    const size_t cap = (size_t)NC4_HDR_LEN + n + NC4_CRC_LEN;
    uint8_t *frame = malloc(cap);
    if (frame == NULL) {
        return;
    }
    const int len = nc4_pack_into(frame, cap, cmd, nc4_reply_addr(ctx), p, n);
    if (len > 0) {
        ctx->send(ctx->send_arg, frame, (size_t)len);
    }
    free(frame);
}



// str_u16len：2B 長度 + UTF-8
static size_t wr_str(uint8_t *b, const char *s)
{
    const size_t n = strlen(s);
    b[0] = (uint8_t)n;
    b[1] = (uint8_t)(n >> 8);
    memcpy(b + 2, s, n);
    return 2 + n;
}

static size_t rd_str(const uint8_t *p, size_t len, char *out, size_t cap)
{
    if (len < 2) {
        return 0;
    }
    const size_t n = (size_t)p[0] | ((size_t)p[1] << 8);
    if (n + 2 > len || n >= cap) {
        return 0;
    }
    memcpy(out, p + 2, n);
    out[n] = '\0';
    return n + 2;
}



static void ack(nc4_ctx_t *ctx, bool ok, const char *msg)
{
    uint8_t b[1 + 2 + 160];
    b[0] = ok ? 1 : 0;
    const size_t n = 1 + wr_str(b + 1, msg ? msg : "");
    send_payload(ctx, STATUS_ACK, b, n);
}

// JSON 真假：true／非 0 數字都算真。手寫 JSON 同工具兩種寫法都要收
//（cJSON_IsTrue 只認 true，唔認 1 —— 之前 "clear":1 就靜靜當冇寫）。
static bool j_truthy(const cJSON *j)
{
    if (j == NULL) {
        return false;
    }
    if (cJSON_IsBool(j)) {
        return cJSON_IsTrue(j);
    }
    if (cJSON_IsNumber(j)) {
        return j->valuedouble != 0;
    }
    return false;
}

static void on_status_set(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    char json[256] = {0};
    const size_t used = rd_str(f->data, f->len, json, sizeof(json));
    if (used == 0) {
        ack(ctx, false, "bad payload");
        return;
    }    const uint8_t persist = (f->len > used) ? f->data[used] : 0;
    (void)persist;    // file_mode 是執行期狀態，不落盤

    cJSON *root = cJSON_Parse(json);
    if (root == NULL) {
        ack(ctx, false, "bad json");
        return;
    }

    // ── S3：{"state":{"key":<id>,"value":<v>,"persist":1}} ──
    // 通用寫入：key 由 schema 決定型別／範圍；persist=1 就即刻回寫 state.ncst，
    // 否則只改 RAM（下次 reboot 由 JSON 重建）。回覆講清楚係「記住」定「只今次」。
    cJSON *st = cJSON_GetObjectItemCaseSensitive(root, "state");
    if (cJSON_IsObject(st)) {
        cJSON *jk = cJSON_GetObjectItemCaseSensitive(st, "key");
        cJSON *jv = cJSON_GetObjectItemCaseSensitive(st, "value");
        cJSON *jp = cJSON_GetObjectItemCaseSensitive(st, "persist");
        if (!cJSON_IsNumber(jk) || !cJSON_IsNumber(jv)) {
            cJSON_Delete(root);
            ack(ctx, false, "state 要 {key,value[,persist]}");
            return;
        }
        const uint32_t key = (uint32_t)jk->valuedouble;
        const int32_t v = jv->valueint;
        // persist 兩個來源都收：JSON 內 "persist":1，或 STATUS_SET 的 persist byte。
        const bool want_persist = cJSON_IsTrue(jp) || (f->len > used && f->data[used] != 0);
        const nc_state_keydef_t *def = nc_state_key(key);
        nc_state_set_res_t r;
        if (def == NULL) {
            r = NC_STATE_SET_UNKNOWN_KEY;
        } else if (def->type == NC_STATE_T_SINT) {
            r = nc_state_set_i32(key, v);
        } else if (def->type == NC_STATE_T_BOOL) {
            r = nc_state_set_bool(key, v != 0);
        } else {
            r = nc_state_set_u32(key, (uint32_t)v);
        }
        bool persisted = false;
        esp_err_t se = ESP_OK;
        if (r == NC_STATE_SET_OK && want_persist) {
            // 只排隊：真正寫 FAT 由 main 任務喺 reboot 前做（decode stack 唔夠）。
            nc_state_persist_request();
            persisted = true;
            se = ESP_OK;
        }
        cJSON_Delete(root);
        char msg[128];
        (void)snprintf(msg, sizeof(msg), "key=0x%08x -> %s%s", (unsigned)key,
                       nc_state_set_res_name(r),
                       (r != NC_STATE_SET_OK) ? ""
                       : persisted ? "；已排隊，reboot 前落盤"
                       : want_persist ? "；寫入失敗（只改 RAM）"
                                      : "；只改 RAM（重啟失效）");
        if (r == NC_STATE_SET_OK && want_persist && !persisted) {
            ESP_LOGW(TAG, "STATE_SET persist 失敗：%s", esp_err_to_name(se));
        }
        ESP_LOGI(TAG, "STATUS_SET state %s", msg);
        ack(ctx, r == NC_STATE_SET_OK, msg);
        return;
    }

    // ── WiFi 憑證：{"wifi":{"cred":{"add":{"ssid","pw"}}}} ──
    // 一個檔案裝多組 SSID（/data/cache/store.ncst），次序 = 嘗試次序。
    // 刻意唔經 schema：憑證係用家資料（key 空間 0x0E…），同派生 state 分開，
    // 而且冇編 WiFi 都要寫得入（換 firmware 之後即刻用）。
    cJSON *wifi = cJSON_GetObjectItemCaseSensitive(root, "wifi");
    cJSON *cred = cJSON_IsObject(wifi) ? cJSON_GetObjectItemCaseSensitive(wifi, "cred") : NULL;
    if (cJSON_IsObject(cred)) {
        const cJSON *jadd = cJSON_GetObjectItemCaseSensitive(cred, "add");
        const cJSON *jdel = cJSON_GetObjectItemCaseSensitive(cred, "del");
        const cJSON *jgood = cJSON_GetObjectItemCaseSensitive(cred, "good");
        const cJSON *jclr = cJSON_GetObjectItemCaseSensitive(cred, "clear");
        const cJSON *jlist = cJSON_GetObjectItemCaseSensitive(cred, "list");
        esp_err_t ce = ESP_ERR_INVALID_ARG;
        char what[24] = "";
        if (cJSON_IsObject(jadd)) {
            const cJSON *js = cJSON_GetObjectItemCaseSensitive(jadd, "ssid");
            const cJSON *jp = cJSON_GetObjectItemCaseSensitive(jadd, "pw");
            const char *ssid = cJSON_IsString(js) ? js->valuestring : NULL;
            const char *pw = cJSON_IsString(jp) ? jp->valuestring : "";
            ce = nc_cred_add(ssid, pw);
            (void)snprintf(what, sizeof(what), "add");
        } else if (cJSON_IsObject(jdel)) {
            const cJSON *js = cJSON_GetObjectItemCaseSensitive(jdel, "ssid");
            ce = nc_cred_remove(cJSON_IsString(js) ? js->valuestring : NULL);
            (void)snprintf(what, sizeof(what), "del");
        } else if (cJSON_IsObject(jgood)) {
            const cJSON *js = cJSON_GetObjectItemCaseSensitive(jgood, "ssid");
            ce = nc_cred_mark_good(cJSON_IsString(js) ? js->valuestring : NULL);
            (void)snprintf(what, sizeof(what), "good");
        } else if (j_truthy(jclr)) {
            ce = nc_cred_clear();
            (void)snprintf(what, sizeof(what), "clear");
        } else if (jlist != NULL) {
            ce = ESP_OK;                       // 只讀：下面一齊回覆
            (void)snprintf(what, sizeof(what), "list");
        }
        char msg[192];
        char ssids[128];
        // 唔會露密碼：只列 ssid（次序 = 嘗試次序）。
        {
            size_t o = 0;
            const int n = nc_cred_count();
            for (int i = 0; i < n && o + 1 < sizeof(ssids); i++) {
                char s[NC_CRED_SSID_MAX + 1] = {0};
                if (nc_cred_get(i, s, sizeof(s), NULL, 0) != ESP_OK) {
                    continue;
                }
                const int w = snprintf(ssids + o, sizeof(ssids) - o, "%s\"%s\"",
                                       (o > 0) ? "," : "", s);
                if (w <= 0 || (size_t)w >= sizeof(ssids) - o) {
                    break;
                }
                o += (size_t)w;
            }
            ssids[o] = '\0';
        }
        (void)snprintf(msg, sizeof(msg), "cred %s -> %s；n=%d last=\"%s\" ssids=[%s]",
                       (what[0] != '\0') ? what : "?",
                       (ce == ESP_OK) ? "ok" : esp_err_to_name(ce),
                       nc_cred_count(), nc_cred_last_good(), ssids);
        cJSON_Delete(root);
        ESP_LOGI(TAG, "STATUS_SET %s", msg);
        ack(ctx, ce == ESP_OK, msg);
        return;
    }

    cJSON *sys = cJSON_GetObjectItemCaseSensitive(root, "System");

    // ── System.fs_format：只寫 NVS 旗標，下一次開機才真的格式化 ──
    // 支援兩種寫法（跟舊版 STATUS_SET 的點分路徑相容）：
    //   {"System":{"fs_format":1}}      / {"System":{"format":1}}（別名）
    //   {"System.fs_format":1}          / {"System.format":1}
    cJSON *fmt = cJSON_IsObject(sys) ? cJSON_GetObjectItemCaseSensitive(sys, "fs_format") : NULL;
    if (fmt == NULL && cJSON_IsObject(sys)) {
        fmt = cJSON_GetObjectItemCaseSensitive(sys, "format");
    }
    if (fmt == NULL) {
        fmt = cJSON_GetObjectItemCaseSensitive(root, "System.fs_format");
    }
    if (fmt == NULL) {
        fmt = cJSON_GetObjectItemCaseSensitive(root, "System.format");
    }
    if (fmt != NULL) {
        bool on;
        if (cJSON_IsBool(fmt)) {
            on = cJSON_IsTrue(fmt);
        } else if (cJSON_IsNumber(fmt)) {
            on = fmt->valueint != 0;
        } else if (cJSON_IsString(fmt) && fmt->valuestring != NULL &&
                   fmt->valuestring[0] != '\0') {
            const char c = fmt->valuestring[0];
            on = (c == '1' || c == 't' || c == 'T');
        } else {
            cJSON_Delete(root);
            ack(ctx, false, "System.fs_format 要 0/1");
            return;
        }
        cJSON_Delete(root);
        // 狀態一律經 state manager：它決定要不要落盤（這裡一定要，否則重開機就冇）。
        nc_boot_request_format(on);
        char msg[96];
        snprintf(msg, sizeof(msg), "fs_format=%d; %s", on ? 1 : 0,
                 on ? "下次開機抹 data 分區並重建 FAT" : "已取消");
        ESP_LOGI(TAG, "STATUS_SET %s → %s", json, msg);
        ack(ctx, true, msg);
        return;
    }

    // ── System.log_debug_mode：0=正常（INFO、2 KB）｜1=除錯（全部、8 KB）──
    cJSON *ll = cJSON_IsObject(sys) ? cJSON_GetObjectItemCaseSensitive(sys, "log_debug_mode") : NULL;
    if (ll != NULL) {
        if (!cJSON_IsNumber(ll) || (ll->valueint != 0 && ll->valueint != 1)) {
            cJSON_Delete(root);
            ack(ctx, false, "log_debug_mode 要 0 或 1");
            return;
        }
        const int v = ll->valueint;
        cJSON_Delete(root);
        (void)nc_log_set_levels((uint8_t)v);
        char msg[80];
        snprintf(msg, sizeof(msg), "log_debug_mode=%d；即時生效，並記住下次開機", v);
        ESP_LOGI(TAG, "STATUS_SET %s → %s", json, msg);
        ack(ctx, true, msg);
        return;
    }

    cJSON *fm = cJSON_IsObject(sys) ? cJSON_GetObjectItemCaseSensitive(sys, "file_mode") : NULL;

    if (!cJSON_IsNumber(fm)) {
        cJSON_Delete(root);
        ack(ctx, false, "only System.file_mode / System.fs_format is supported");
        return;
    }

    const int mode = fm->valueint;
    cJSON_Delete(root);

    const esp_err_t err = (mode == 1) ? nc_store_claim_app() : nc_store_release_usb();
    char msg[96];
    snprintf(msg, sizeof(msg), "file_mode=%d mode=%s%s", mode, nc_store_mode_name(),
             err == ESP_OK ? "" : " (switch failed)");
    ESP_LOGI(TAG, "STATUS_SET %s → %s", json, msg);
    ack(ctx, err == ESP_OK, msg);
}


static const nc_action_t s_actions[] = {
    { NC4_CMD_STATUS_GET, on_status_get, "status" },
    { STATUS_SET,         on_status_set, "status" },
    { NC4_CMD_ROUTE_GET,  on_route_get,  "status" },
};

NC_ACTION_TABLE_DEF(nc_status_action_table, "status", s_actions);
