// 開機 sync state.ncst：由 config 派生＋對拍（P3 第一步）。
//
// 流程（2026-12-07 定案：**兩層 CRC**，先掃檔再決定要唔要重建）：
//   ① FILE_FP 快路徑：nc_cfg 開機讀 JSON 時累計的 raw bytes hash（＋schema 版本）
//      同 header 的 file_fp 一樣、檔案數又一樣 → **連 build_records 都唔做**，
//      直接讀快取入 RAM store（用家要的「掃描 JSON CRC，一樣就唔重建」）。
//   ② 有 JSON 唔見咗（n_files 變少，包括一個都冇）→ **保留快取**，唔可以用預設重建
//      （否則一拔 SD／暫時讀唔到檔就會清掉所有回寫值）。
//   ③ 正常路徑：由 cfg 造 records，算**值**的 src_hash（nc_state_blob_rec_crc）：
//        - src_hash 一樣 → hit（state 贏：保留 override，只 prune 停用 unit）
//        - src_hash 唔同／冇檔／壞檔 → 由 cfg 重建 → atomic 寫檔（舊檔 → .bak）
//
// 保護層：L0 出廠預設（firmware const）／L1 JSON（權威）／L2 state.ncst（快取）／
//         L2b .bak（last-known-good）。任何一層壞都唔會令設定「靜靜變零」。
#include "nc_state_boot.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "nc_cfg.h"
#include "nc_state_api.h"
#include "nc_state_blob.h"
#include "nc_state_file.h"
#include "nc_state_keys.h"
#include "nc_state_schema.h"
#include "nc_state_store.h"

static const char *TAG = "state";

// 開機 sync 的 records 暫存（32 筆 × 24 B = 768 B）。
// **只在 B02 用一次**，之後完全唔會再讀 → 冇理由長佔 SRAM：
//   有 PSRAM 的板 → 開機一次性由 PSRAM 拿（失敗就明示跳過 state sync，cfg 仍然權威）
//   冇 PSRAM 的板（C3 等）→ compile-time 用 internal 靜態陣列
#define NC_STATE_RECS_MAX 32
#if CONFIG_SPIRAM
static nc_state_rec_t *s_recs;          // 指向 PSRAM（4 B pointer）
static nc_state_rec_t *recs_buf(void)
{
    if (s_recs == NULL) {
        s_recs = (nc_state_rec_t *)heap_caps_malloc(
            sizeof(nc_state_rec_t) * NC_STATE_RECS_MAX, MALLOC_CAP_SPIRAM);
        if (s_recs == NULL) {
            ESP_LOGW(TAG, "PSRAM 唔夠 → 跳過 state sync（cfg／JSON 仍然權威，唔會靜默）");
        }
    }
    return s_recs;
}
#else
static nc_state_rec_t s_recs[NC_STATE_RECS_MAX];
static nc_state_rec_t *recs_buf(void) { return s_recs; }
#endif
static nc_state_store_t s_store;          // 常駐 store（pointer＋len＋cap；entries 開機配置）
static nc_state_ent_t  *s_store_buf;      // 開機掃描後一次配置的 entries（internal；永不釋放）
// 2026-11-28（用家要求）：開機先掃描「有幾多筆值」，再精確配置 store。
//   · 仍然守鐵律：開機一次配置、永不釋放、runtime 唔租。
//   · need = max(cfg records, 舊 blob 筆數) + 熱插拔 reserve；上限 NC_STATE_STORE_MAX。
//   · 配置失敗 → 明示 log；state sync 跳過，cfg／JSON 仍然權威。
static bool store_ensure(uint16_t need)
{
    if (s_store.e != NULL) {
        return s_store.cap >= need;
    }
    uint16_t cap = need;
    if (cap < 4) {
        cap = 4;
    }
    if (cap > NC_STATE_STORE_MAX) {
        cap = NC_STATE_STORE_MAX;   // 超出上限要明示（呼叫端 log）
    }
    s_store_buf = (nc_state_ent_t *)heap_caps_malloc(
        sizeof(nc_state_ent_t) * cap, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (s_store_buf == NULL) {
        ESP_LOGW(TAG, "state store：內部 RAM 唔夠（要 %u B）→ 跳過 state sync",
                 (unsigned)(sizeof(nc_state_ent_t) * cap));
        return false;
    }
    if (!nc_state_store_bind(&s_store, s_store_buf, cap)) {
        ESP_LOGW(TAG, "state store：bind 失敗（cap=%u）", (unsigned)cap);
        return false;
    }
    ESP_LOGI(TAG, "state store：掃到 %u 筆 → 開機配置 %u 格（%u B internal）",
             (unsigned)need, (unsigned)cap, (unsigned)(sizeof(nc_state_ent_t) * cap));
    return true;
}

static nc_state_boot_result_t s_result;
static bool s_result_valid;
static uint32_t s_src_hash;      // 值集 hash（commit 沿用）
static uint32_t s_file_fp;       // config bytes hash＋schema 版本（commit 沿用）
static uint16_t s_n_files;       // 造檔時讀到幾個 config 檔（commit 沿用）

static size_t put_u(nc_state_rec_t *recs, size_t n, uint32_t key, uint32_t v)
{
    recs[n] = (nc_state_rec_t){ .key = key, .type = NC_STATE_T_UINT, .u = v };
    return n + 1;
}

static size_t put_i(nc_state_rec_t *recs, size_t n, uint32_t key, int32_t v)
{
    recs[n] = (nc_state_rec_t){ .key = key, .type = NC_STATE_T_SINT, .i = v };
    return n + 1;
}

static size_t put_b(nc_state_rec_t *recs, size_t n, uint32_t key, bool v)
{
    recs[n] = (nc_state_rec_t){ .key = key, .type = NC_STATE_T_BOOL, .u = v ? 1u : 0u };
    return n + 1;
}

// 由已 parse 的 cfg 造 record（sparse：只寫真的值；default 留給 schema／L0）
static size_t build_records(nc_state_rec_t *recs)
{
    size_t n = 0;

    const nc_system_cfg_t *sys = nc_cfg_system();
    if (sys != NULL) {
        n = put_u(recs, n, NC_KEY_SYS_FRAME_MS, sys->frame_interval_ms);
        n = put_u(recs, n, NC_KEY_SYS_NUM_PIXELS, sys->num_pixels);
        n = put_u(recs, n, NC_KEY_SYS_LOG_DEBUG, sys->log_debug_mode);
    }

    if (sys != NULL && sys->cid[0] != '\0') {
        // cID：JSON 寫 4 個 hex 字（"F5F9"）；0 或空 = 由 MAC 推導（唔寫 record）。
        char *end = NULL;
        const unsigned long v = strtoul(sys->cid, &end, 16);
        if (end != NULL && *end == '\0' && v > 0 && v <= 0xFFFFul) {
            n = put_u(recs, n, NC_KEY_SYS_CID, (uint32_t)v);
        } else {
            ESP_LOGW(TAG, "system.json cID '%s' 唔係合法 hex → 跳過", sys->cid);
        }
    }

    const nc_hardware_cfg_t *hw = nc_cfg_hardware();
    if (hw != NULL && hw->n_i80 > 0 && nc_state_unit_active(NC_UNIT_I80)) {
        const nc_i80_cfg_t *b = &hw->i80[0];
        n = put_u(recs, n, NC_KEY_I80_COUNT, b->n_used);
        n = put_i(recs, n, NC_KEY_I80_WR, b->wr);
        n = put_i(recs, n, NC_KEY_I80_DC, b->dc);
        n = put_i(recs, n, NC_KEY_I80_CS, b->cs);
        n = put_u(recs, n, NC_KEY_I80_FREQ, b->freq_hz);
    }
    if (hw != NULL && hw->n_spi > 0 && nc_state_unit_active(NC_UNIT_SPI)) {
        const nc_spi_cfg_t *s = &hw->spi[0];
        n = put_b(recs, n, NC_KEY_SPI_ENABLE, s->enable);
        n = put_u(recs, n, NC_KEY_SPI_BAUD, s->baud);
        n = put_u(recs, n, NC_KEY_SPI_PHASE, s->phase);
        n = put_u(recs, n, NC_KEY_SPI_POL, s->polarity);
        n = put_i(recs, n, NC_KEY_SPI_SCK, s->sck);
        n = put_i(recs, n, NC_KEY_SPI_MOSI, s->mosi);
        n = put_i(recs, n, NC_KEY_SPI_MISO, s->miso);
    }

    const nc_devices_cfg_t *dv = nc_cfg_devices();
    if (dv != NULL && dv->present && nc_state_unit_active(NC_UNIT_LED)) {
        const nc_led_cfg_t *led = &dv->led;
        n = put_b(recs, n, NC_KEY_LED_ENABLE, led->enable);
        n = put_u(recs, n, NC_KEY_LED_BACKEND, led->backend);
        if (dv->led_decl) {
            n = put_i(recs, n, NC_KEY_LED_BUS, led->bus);
            n = put_u(recs, n, NC_KEY_LED_LANES, led->lanes);
            n = put_u(recs, n, NC_KEY_LED_PX, led->px);
            if (led->fmt[0] != '\0') {
                // JSON 寫人讀名（"ws2812"），state 只存 index（enum）：
                // 名字留喺 schema 字典（flash），唔入 store／blob。
                const int fid = nc_state_enum_id(nc_state_key(NC_KEY_LED_FMT), led->fmt);
                if (fid >= 0) {
                    n = put_u(recs, n, NC_KEY_LED_FMT, (uint32_t)fid);
                } else {
                    ESP_LOGW(TAG, "LED format '%s' 唔在 schema enum 內 → 跳過呢個 key",
                             led->fmt);
                }
            }
            n = put_u(recs, n, NC_KEY_LED_CLK, led->clk_hz);
            n = put_u(recs, n, NC_KEY_LED_BIT_CELLS, led->bit_cells);
            n = put_u(recs, n, NC_KEY_LED_T0H, led->t0h);
            n = put_u(recs, n, NC_KEY_LED_T1H, led->t1h);
        }
    }
    return n;
}

static const char *miss_reason(esp_err_t e)
{
    switch (e) {
    case ESP_OK:                return "config 改咗（src_hash 唔同）";
    case ESP_ERR_NOT_FOUND:     return "未有檔";
    case ESP_ERR_INVALID_STATE: return "magic／ver 唔夾";
    case ESP_ERR_INVALID_SIZE:  return "截斷／長度唔夾";
    case ESP_FAIL:              return "CRC 壞";
    default:                    return "讀取失敗";
    }
}

static bool save_records(const nc_state_meta_t *meta, const nc_state_rec_t *recs, size_t nrec)
{
    const esp_err_t se = nc_state_file_save(NC_STATE_PATH, meta, recs, nrec);
    if (se != ESP_OK) {
        ESP_LOGE(TAG, "NCSTATE 寫檔失敗（%s）；L1 JSON／L0 預設仍然有效",
                 esp_err_to_name(se));
        return false;
    }
    (void)nc_state_store_from_recs(&s_store, recs, nrec);
    return true;
}

// ── 兩個指紋 ────────────────────────────────────────────────────
// FILE_FP：config 檔案 bytes 的 hash（nc_cfg 開機讀檔時順便累計，唔使再讀一次）
//          ＋ schema 版本。混版本的原因：加／改 key 之後 cfg bytes 冇變，
//          但舊快取少咗新 key，一定要重建（同 NCLAYOUT 的 cache ver 同一個道理）。
static uint32_t state_file_fp(void)
{
    uint32_t h = nc_cfg_raw_hash();
    h ^= (uint32_t)NC_STATE_KEYS_VERSION * 2654435761u;
    h *= 16777619u;
    return (h != 0) ? h : 1u;    // 0 留給「未算過」
}

// 啟動中的 unit（開機由 cfg 決定；未啟動 = 唔造 record、set 回 not_active）。
static void apply_active_units(void)
{
    uint16_t mask = (uint16_t)((1u << NC_UNIT_SYS) | (1u << NC_UNIT_NET));
    const nc_hardware_cfg_t *hw0 = nc_cfg_hardware();
    if (hw0 != NULL) {
        if (hw0->n_i80 > 0 && hw0->i80[0].enable) mask |= (uint16_t)(1u << NC_UNIT_I80);
        if (hw0->n_spi > 0 && hw0->spi[0].enable) mask |= (uint16_t)(1u << NC_UNIT_SPI);
    }
    const nc_devices_cfg_t *dv0 = nc_cfg_devices();
    if (dv0 != NULL && dv0->present && dv0->led_decl && dv0->led.enable) {
        mask |= (uint16_t)(1u << NC_UNIT_LED);
    }
    nc_state_active_units_set(mask);
    s_result.n_inactive = 0;
    for (uint32_t i = 0; i < nc_state_key_count(); i++) {
        const nc_state_keydef_t *d = nc_state_key_at(i);
        if (d != NULL && d->cls == NC_STATE_CLS_VALUE && !nc_state_unit_active(d->unit)) {
            s_result.n_inactive++;
        }
    }
}

// 把快取讀入 RAM store（唔重建）。fast = 走 FILE_FP 快路徑（config bytes 冇變）。
// buf/len 係呼叫端已經讀好的檔案內容（唔再開檔）。
static bool load_cache(const uint8_t *buf, size_t len, const nc_state_info_t *info, bool fast)
{
    if (!store_ensure((uint16_t)(info->n_records + NC_STATE_DYN_RESERVE))) {
        return false;
    }
    nc_state_info_t li;
    nc_state_store_clear(&s_store);
    const esp_err_t le = nc_state_blob_decode(buf, len, nc_state_store_cb, &s_store, &li);
    if (le != ESP_OK) {
        ESP_LOGW(TAG, "NCSTATE 快取讀入失敗（%s）→ 準備重建", esp_err_to_name(le));
        return false;
    }
    s_src_hash = li.src_hash;
    s_file_fp = li.file_fp;
    s_n_files = NC_STATE_FLAG_NFILES(li.flags);
    s_result.hit = true;
    s_result.fast_path = fast;
    s_result.cmp_ok = fast;          // 快路徑＝cache 就係真相（config bytes 一樣）
    s_result.bytes = len;
    s_result.src_hash = li.src_hash;
    s_result.n_records = li.n_records;
    s_result.n_skipped = li.n_skipped;
    return true;
}

esp_err_t nc_state_boot_sync(nc_state_boot_result_t *out)
{
    memset(&s_result, 0, sizeof(s_result));
    memset(&s_store, 0, sizeof(s_store));

    const uint16_t n_files = nc_cfg_raw_hash_files();
    const uint32_t file_fp = state_file_fp();
    apply_active_units();           // 三條路都要（apply_to_cfg 睇 unit_active）

    // 一次過讀成個檔（幾十至幾百 B）：header 同 payload 都用同一份 buffer。
    // FAT 開檔實測 3–7 ms／次，唔想為咗「睇 header」再開一次檔。
    uint8_t *fbuf = NULL;
    size_t flen = 0;
    const esp_err_t re = nc_state_file_read(NC_STATE_PATH, &fbuf, &flen);
    nc_state_info_t info;
    const bool peek_ok = (re == ESP_OK) &&
                         (nc_state_blob_peek_hdr(fbuf, flen, &info) == ESP_OK);
    const uint16_t cached_files = peek_ok ? NC_STATE_FLAG_NFILES(info.flags) : 0;

    // ── ① 快路徑：config 檔案 bytes 冇變（＋schema 版本／檔案數一樣）──
    //   build_records（~32 ms）／store 對拍／寫盤全部跳過，直接載入快取。
    if (peek_ok && info.file_fp == file_fp && cached_files == n_files) {
        const bool ok = load_cache(fbuf, flen, &info, true);
        free(fbuf);
        if (ok) {
            s_result_valid = true;
            ESP_LOGI(TAG, "NCSTATE fast：file_fp=0x%08x 冇變、%u 筆、%u B（跳過重建）",
                     (unsigned)file_fp, (unsigned)s_result.n_records,
                     (unsigned)s_result.bytes);
            if (out != NULL) {
                *out = s_result;
            }
            return ESP_OK;
        }
    }

    // ── ② 有 JSON 唔見咗（n_files 變少，包括一個都冇）──
    //   缺檔重建＝用出廠預設蓋掉回寫值；寧願用舊快取，等檔案回來再講。
    if (peek_ok && n_files < cached_files) {
        const bool ok = load_cache(fbuf, flen, &info, false);
        free(fbuf);
        if (ok) {
            s_result.why = "config 檔案少了（保留快取）";
            s_result_valid = true;
            ESP_LOGW(TAG, "NCSTATE：config 檔 %u → %u 個（少咗）→ 保留快取 %u 筆，唔重建",
                     (unsigned)cached_files, (unsigned)n_files, (unsigned)s_result.n_records);
            if (out != NULL) {
                *out = s_result;
            }
            return ESP_OK;
        }
    }

    // ── ③ 正常路徑：由 cfg 造 records → 比值集 CRC → 決定要唔要寫 ──
    if (n_files == 0 && !peek_ok) {
        free(fbuf);
        ESP_LOGW(TAG, "NCSTATE：cfg 未 boot（0 個檔）而且冇快取 → 跳過 state sync");
        if (out != NULL) {
            *out = s_result;
        }
        return ESP_ERR_INVALID_STATE;
    }

    nc_state_rec_t *const recs = recs_buf();
    if (recs == NULL) {
        free(fbuf);
        if (out != NULL) {
            *out = s_result;
        }
        return ESP_ERR_NO_MEM;      // 明示失敗；state 係快取，cfg／JSON 仍然權威
    }
    s_result.n_records = (uint32_t)build_records(recs);

    // src_hash = **值**的 CRC（2026-11-27 由「JSON 檔案 bytes 的 hash」改過來）：
    // 改一句 _comment／排版／唔關事嘅檔，唔應該令所有回寫值失效。
    // 真係改咗值 → hash 變 → 重建（呢個正是 cache 失效的條件）。
    const uint32_t src_hash = nc_state_blob_rec_crc(recs, s_result.n_records);
    if (src_hash == 0) {
        free(fbuf);
        ESP_LOGW(TAG, "NCSTATE：由 cfg 造出的 record 值唔合法 → 跳過 state sync");
        if (out != NULL) {
            *out = s_result;
        }
        return ESP_ERR_INVALID_STATE;
    }
    s_result.src_hash = src_hash;
    s_src_hash = src_hash;
    s_file_fp = file_fp;
    s_n_files = n_files;

    // schema 係唯一名單：由 cfg 造出的 record 一定要同 schema 對得上（型別／範圍）。
    // 對唔上唔會靜靜收貨：計數＋逐筆 log（最常見 = 加咗 key 但 schema 未加）。
    for (uint32_t i = 0; i < s_result.n_records; i++) {
        const uint8_t chk = nc_state_schema_check(&recs[i]);
        if (chk != NC_STATE_CHK_OK) {
            s_result.n_schema_bad++;
            ESP_LOGW(TAG, "state record 0x%08x 同 schema 唔一致（%s）",
                     (unsigned)recs[i].key, nc_state_schema_check_name(chk));
        }
    }

    const nc_state_meta_t meta = {
        .ver = NC_STATE_BLOB_VER,
        .flags = n_files,
        .src_hash = src_hash,
        .file_fp = file_fp,
    };

    const bool hash_match = (peek_ok && info.src_hash == src_hash);

    // 2026-11-28：掃描筆數（cfg records／舊 blob）→ 精確配置 store（唔再固定 96 格 standby）。
    {
        uint32_t need = s_result.n_records;
        if (peek_ok && info.n_records > need) {
            need = info.n_records;       // 舊 blob 可能有更多筆（未啟動 unit 的孤兒）
        }
        need += NC_STATE_DYN_RESERVE;
        if (need > NC_STATE_STORE_MAX) {
            ESP_LOGW(TAG, "state store：掃到 %u 筆（＋reserve）> 上限 %u → 夾到上限",
                     (unsigned)need, (unsigned)NC_STATE_STORE_MAX);
        }
        if (!store_ensure((uint16_t)need)) {
            free(fbuf);
            if (out != NULL) {
                *out = s_result;
            }
            return ESP_ERR_NO_MEM;       // 明示失敗；cfg／JSON 仍然權威
        }
    }

    // 無論 hash 是否對得上，都試載入舊 blob 對拍：
    //   - hash 對 + 值全中 → 真 hit；
    //   - hash 唔對但值一樣 → **唔重寫**（WL FAT 寫 124 B 實測要 ~762 ms，避免無謂寫盤）；
    //   - 值有唔同／舊檔壞 → 先寫（唯一必要的一次性成本）。
    bool cache_ok = false;
    uint32_t diff = 0xFFFFFFFFu;
    uint32_t first = 0;
    if (peek_ok) {
        nc_state_info_t li;
        nc_state_store_clear(&s_store);
        const esp_err_t le = nc_state_blob_decode(fbuf, flen, nc_state_store_cb,
                                                 &s_store, &li);
        if (le == ESP_OK) {
            cache_ok = true;
            diff = nc_state_store_cmp(&s_store, recs, s_result.n_records, &first);
            s_result.n_skipped = li.n_skipped;
        }
    }
    free(fbuf);

    // 定案（S3，2026-11-27）：
    //   hash 對得上 ＝ 「config 冇改過」→ **state（override）贏**：保留 blob 裡的值，
    //     只 prune 走停用 unit 的舊記錄。唔可以用「值同 cfg 唔同」做重建條件，
    //     否則回寫值一 reboot 就冇（實測 frame_ms=25 重啟變回 20）。
    //   hash 唔對 ＝ config 改過 → **JSON 贏**：由 cfg 重建（回寫值清掉，可預期）。
    //   冇檔／壞檔 → 由 cfg 重建。
    if (cache_ok && hash_match) {
        s_result.hit = true;
        s_result.cmp_ok = (diff == 0);
        s_result.n_mismatch = (diff == 0) ? 0 : diff;
        s_result.first_diff = first;
        s_result.bytes = nc_state_file_size(NC_STATE_PATH);
        const uint16_t dropped = nc_state_store_prune(&s_store, recs, s_result.n_records);
        if (diff == 0) {
            ESP_LOGI(TAG, "NCSTATE hit：src=0x%08x、%u 筆、%u B（同 cfg 一致）",
                     (unsigned)src_hash, (unsigned)s_result.n_records, (unsigned)s_result.bytes);
        } else {
            ESP_LOGW(TAG, "NCSTATE hit（state 贏）：%u 筆 override（first=0x%08x）、"
                     "prune %u 筆舊記錄、%u B",
                     (unsigned)diff, (unsigned)first, (unsigned)dropped,
                     (unsigned)s_result.bytes);
        }
    } else {
        s_result.n_mismatch = diff;
        s_result.first_diff = first;
        s_result.why = (!peek_ok) ? miss_reason(re)
                       : "config 改過（src_hash 唔同）";
        if (save_records(&meta, recs, s_result.n_records)) {
            s_result.rebuilt = true;
            s_result.bytes = nc_state_file_size(NC_STATE_PATH);
            ESP_LOGW(TAG, "NCSTATE miss（%s）→ 重建：src=0x%08x、%u 筆、%u B（舊檔 → .bak）",
                     s_result.why, (unsigned)src_hash, (unsigned)s_result.n_records,
                     (unsigned)s_result.bytes);
        }
    }

    s_result_valid = true;
    if (out != NULL) {
        *out = s_result;
    }
    return ESP_OK;
}

const nc_state_boot_result_t *nc_state_boot_last(void)
{
    return s_result_valid ? &s_result : NULL;
}

uint32_t nc_state_boot_src_hash(void)
{
    return s_src_hash;
}

uint32_t nc_state_boot_file_fp(void)
{
    return s_file_fp;
}

uint16_t nc_state_boot_n_files(void)
{
    return s_n_files;
}

// ── S2：store → cfg（B02 之後、B05 之前）──────────────────────────
static bool get_u(uint32_t key, uint32_t *v)
{
    nc_state_rec_t r;
    if (!nc_state_store_get(nc_state_boot_store(), key, &r) || r.type != NC_STATE_T_UINT) {
        return false;
    }
    *v = r.u;
    return true;
}

static bool get_i(uint32_t key, int32_t *v)
{
    nc_state_rec_t r;
    if (!nc_state_store_get(nc_state_boot_store(), key, &r) || r.type != NC_STATE_T_SINT) {
        return false;
    }
    *v = r.i;
    return true;
}

static bool get_b(uint32_t key, bool *v)
{
    nc_state_rec_t r;
    if (!nc_state_store_get(nc_state_boot_store(), key, &r) || r.type != NC_STATE_T_BOOL) {
        return false;
    }
    *v = r.u != 0;
    return true;
}

uint32_t nc_state_apply_to_cfg(void)
{
    uint32_t n = 0;
    uint32_t u = 0;
    int32_t iv = 0;
    bool bv = false;

    nc_system_cfg_t *sys = nc_cfg_system_mut();
    if (sys != NULL) {
        if (get_u(NC_KEY_SYS_FRAME_MS, &u)) { sys->frame_interval_ms = (uint16_t)u; n++; }
        if (get_u(NC_KEY_SYS_NUM_PIXELS, &u)) { sys->num_pixels = (uint16_t)u; n++; }
        if (get_u(NC_KEY_SYS_LOG_DEBUG, &u)) { sys->log_debug_mode = (uint8_t)u; n++; }
        if (get_u(NC_KEY_SYS_CID, &u)) {
            (void)snprintf(sys->cid, sizeof(sys->cid), "%04X", (unsigned)u);
            n++;
        }
    }

    nc_hardware_cfg_t *hw = nc_cfg_hardware_mut();
    if (hw != NULL && hw->n_i80 > 0 && nc_state_unit_active(NC_UNIT_I80)) {
        nc_i80_cfg_t *b = &hw->i80[0];
        if (get_u(NC_KEY_I80_COUNT, &u)) { b->n_used = (uint8_t)u; n++; }
        if (get_i(NC_KEY_I80_WR, &iv)) { b->wr = (int8_t)iv; n++; }
        if (get_i(NC_KEY_I80_DC, &iv)) { b->dc = (int8_t)iv; n++; }
        if (get_i(NC_KEY_I80_CS, &iv)) { b->cs = (int8_t)iv; n++; }
        if (get_u(NC_KEY_I80_FREQ, &u)) { b->freq_hz = u; n++; }
    }
    if (hw != NULL && hw->n_spi > 0 && nc_state_unit_active(NC_UNIT_SPI)) {
        nc_spi_cfg_t *sp = &hw->spi[0];
        if (get_b(NC_KEY_SPI_ENABLE, &bv)) { sp->enable = bv; n++; }
        if (get_u(NC_KEY_SPI_BAUD, &u)) { sp->baud = u; n++; }
        if (get_u(NC_KEY_SPI_PHASE, &u)) { sp->phase = (uint8_t)u; n++; }
        if (get_u(NC_KEY_SPI_POL, &u)) { sp->polarity = (uint8_t)u; n++; }
        if (get_i(NC_KEY_SPI_SCK, &iv)) { sp->sck = (int8_t)iv; n++; }
        if (get_i(NC_KEY_SPI_MOSI, &iv)) { sp->mosi = (int8_t)iv; n++; }
        if (get_i(NC_KEY_SPI_MISO, &iv)) { sp->miso = (int8_t)iv; n++; }
    }
    // RMT（2026-12-03 型別化）：同 I80／SPI 一樣只套 index 0 —— 大表有 rmt0..7，
    // 但「一個欄位一個 key」的 store 只處理第一個；其餘通道照 hardware.json。
    if (hw != NULL && hw->n_rmt > 0 && nc_state_unit_active(NC_UNIT_RMT)) {
        nc_rmt_cfg_t *rm = &hw->rmt[0];
        if (get_b(NC_KEY_RMT0_ENABLE, &bv)) { rm->enable = bv; n++; }
        if (get_i(NC_KEY_RMT0_GPIO, &iv)) { rm->gpio = (int8_t)iv; n++; }
        if (get_u(NC_KEY_RMT0_MODE, &u)) {
            rm->mode = (u == (uint32_t)NC_RMT_MODE_RX) ? NC_RMT_MODE_RX : NC_RMT_MODE_TX;
            n++;
        }
        if (get_b(NC_KEY_RMT0_DMA, &bv)) { rm->dma = bv ? 1 : 0; n++; }
    }
    nc_devices_cfg_t *dv = nc_cfg_devices_mut();
    if (dv != NULL && dv->present && dv->led_decl && nc_state_unit_active(NC_UNIT_LED)) {
        nc_led_cfg_t *led = &dv->led;
        if (get_b(NC_KEY_LED_ENABLE, &bv)) { led->enable = bv; n++; }
        if (get_u(NC_KEY_LED_BACKEND, &u)) { led->backend = (uint8_t)u; n++; }
        if (get_i(NC_KEY_LED_BUS, &iv)) { led->bus = (int8_t)iv; n++; }
        if (get_u(NC_KEY_LED_LANES, &u)) { led->lanes = (uint8_t)u; n++; }
        if (get_u(NC_KEY_LED_PX, &u)) { led->px = (uint16_t)u; n++; }
        if (get_u(NC_KEY_LED_FMT, &u)) {
            const char *nm = nc_state_enum_name(nc_state_key(NC_KEY_LED_FMT), u);
            if (nm != NULL) {
                (void)snprintf(led->fmt, sizeof(led->fmt), "%s", nm);
                n++;
            }
        }
        if (get_u(NC_KEY_LED_CLK, &u)) { led->clk_hz = u; n++; }
        if (get_u(NC_KEY_LED_BIT_CELLS, &u)) { led->bit_cells = (uint8_t)u; n++; }
        if (get_u(NC_KEY_LED_T0H, &u)) { led->t0h = (uint8_t)u; n++; }
        if (get_u(NC_KEY_LED_T1H, &u)) { led->t1h = (uint8_t)u; n++; }
    }
    return n;
}

const nc_state_store_t *nc_state_boot_store(void)
{
    return (s_store.n > 0) ? &s_store : NULL;
}

nc_state_store_t *nc_state_boot_store_mut(void)
{
    // 用 s_result_valid 而唔係 n：sync 跑過但 0 筆（全部用預設）都算「準備好」，
    // 之後 nc_state_set_* 仍然可以寫入。
    return s_result_valid ? &s_store : NULL;
}
