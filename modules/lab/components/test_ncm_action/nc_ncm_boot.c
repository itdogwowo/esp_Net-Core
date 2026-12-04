// nc_ncm_boot.c — ncm 的開機接線（**測試能力**；release 完全唔編）。
//
// 2026-11-28 由 main.c 搬出來（見 docs/00_pm/gap-review.md §6.4.1）：
//   · 插件工具（解碼＋運行）住 `sw/plugin`，完全唔識 main／task；
//   · 載入器政策住 `sys/ncm`（掃描／arena／live／預算／attach）；
//   · 「接去開機框架」這一段（任務登記、arena 宣告、載入時機、status 區塊）
//     就住這裡 —— 全部用「元件自己現身」的方式，所以 main 完全唔知有 ncm：
//       NC_TASK_AUTO_REG      任務登記
//       nc_task_post_register start_all 之後才載入模組
//       nc_status_register    STATUS_GET 的 "ncm" 區塊
//
// 為什麼仍然要另開 8 KB task 載入：main task 棧只有 3,072 B，WAMR 的
// full_init／load／instantiate 會用幾 KB C 棧 → stack overflow → reboot loop。
#include "sdkconfig.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"

#include "nc_mod.h"
#include "nc_ncd.h"
#include "nc_plan.h"
#include "nc_ota_action.h"
#include "nc_plugin.h"
// .nce 只喺 pixel 開啟時有意義（consumer = pixel effect 任務）；pixel 關就唔 link。
#if defined(CONFIG_NETCORE_PIXEL) && CONFIG_NETCORE_PIXEL
#include "nc_px_nce.h"
#include "nc_px_catalog.h"
#include "nc_px_asset.h"
#endif
#if CONFIG_NETCORE_CONTENT
#include "nc_px_effect_hook.h"   // 效果器每圈叫：插件 tick（ncm 只做載入）
#endif
#include "nc_res.h"
#include "nc_status.h"
#include "nc_task.h"
#include "nc_store.h"

static const char *TAG = "ncm";

// ── mode params（2026-12-03）──
// paint 換場時經 hook 交 (effect, key, value)；效果未載入就先排隊，
// ncm_effect_load 之後補套。標準 key 由 nc_mod_set_param() 映射去 slot。
#define NCM_PENDING_PARAMS 8
static struct {
    char eff[24];
    char key[16];
    uint32_t v;
} s_pend[NCM_PENDING_PARAMS];
static int s_npend;

static void ncm_params(const char *eff, const char *key, uint32_t v)
{
    if (eff == NULL || key == NULL) {
        return;
    }
    if (nc_mod_set_param(eff, key, v) == ESP_OK) {
        return;                       // 已載入：即刻套
    }
    for (int i = 0; i < s_npend; i++) {
        if (strcmp(s_pend[i].eff, eff) == 0 && strcmp(s_pend[i].key, key) == 0) {
            s_pend[i].v = v;          // 同一個 eff+key 覆蓋舊值
            return;
        }
    }
    if (s_npend >= NCM_PENDING_PARAMS) {
        ESP_LOGW(TAG, "params 排隊滿（%d）→ 丟棄 %s.%s", NCM_PENDING_PARAMS, eff, key);
        return;
    }
    snprintf(s_pend[s_npend].eff, sizeof(s_pend[0].eff), "%s", eff);
    snprintf(s_pend[s_npend].key, sizeof(s_pend[0].key), "%s", key);
    s_pend[s_npend].v = v;
    s_npend++;
}

static void ncm_params_replay(void)
{
    for (int i = 0; i < s_npend; i++) {
        (void)nc_mod_set_param(s_pend[i].eff, s_pend[i].key, s_pend[i].v);
    }
}

// ncm 係「任務管理器同一層」的載入器，唔應該自己揀核心：
//   · loop core = NC_TASK_CORE_ANY → 由 FreeRTOS 排程／任務管理器決定；
//   · 插件任務（kind=normal）嘅核由 tasks.json affinity 決定（管理器收斂）；
//   · 效果插件（kind=effect）唔係獨立 task，跟 ncm task 嗰刻所在嘅核執行，
//     manifest 寫嘅 core 只當提示（CORE_ANY 時唔再硬性拒絕）。
// 2026-11-30：之前寫死 core1；按「全部任務都可調配核心」原則移除。
#define NCM_TASK_CORE NC_TASK_CORE_ANY
// 測試任務的優先級要**低過** UART producer（prio 3）：同級會時間切片（10 ms/tick），
// ncm 每 10 ms 醒一次，剛好把 uart.rx 壓住一個 tick —— 1 KB UART RX 環（11 ms）
// 會因此偶發溢位（實測 15 分鐘 soak 4 次 CRC）。降到 2 之後 uart.rx 永遠先跑。
#define NCM_TASK_PRIO 2

// 掃描結果：declare 時掃一次，載入時用同一份（B06 → B08 之間唔會變）。
//
// 11.6 KB（sizeof(nc_mod_scan_t) = NC_MOD_MAX_ENTRIES 16 × 728 B）：內容跟掃描結果變，
// 屬「動態」——唔放 stack（ncm.boot 8 KB／效果器 4 KB 都裝唔落），亦唔長佔 internal .bss。
// 用家定案（2026-11-30）：核心功能照跑，動態掃描緩衝向 **PSRAM** 申請。
// 同 FILE_SCAN 同一個 pattern（`nc_file_action.c`：heap_caps_calloc → PSRAM，
// 失敗退 internal）；政策見 buffers.md §12.1 規則 2。
static nc_mod_scan_t *s_scan;

static nc_mod_scan_t *scan_alloc(const char *who)
{
    const size_t bytes = sizeof(nc_mod_scan_t);
    bool psram = true;
    nc_mod_scan_t *sc = (nc_mod_scan_t *)heap_caps_calloc(1, bytes, MALLOC_CAP_SPIRAM);
    if (sc == NULL) {
        psram = false;
        ESP_LOGW(TAG, "%s：PSRAM 配唔到 %u B → 退 internal（明示，唔靜默）",
                 who, (unsigned)bytes);
        sc = (nc_mod_scan_t *)heap_caps_calloc(1, bytes, MALLOC_CAP_INTERNAL);
    }
    if (sc == NULL) {
        ESP_LOGE(TAG, "%s：掃描表 %u B 配唔到（PSRAM／internal 都唔夠）→ 唔掃描／唔載入",
                 who, (unsigned)bytes);
        return NULL;
    }
    // 一行證據：掃描表去咗邊個 pool（status 冇 heap 分類帳，boot log 係唯一線索）。
    ESP_LOGI(TAG, "%s：掃描表 %u B @%p（%s）", who, (unsigned)bytes, (void *)sc,
             psram ? "PSRAM" : "internal");
    return sc;
}
static SemaphoreHandle_t s_boot_done;
static int  s_loaded;                 // 成功載入幾個（給 loop 第一 tick 印）
static char s_load_msg[128];          // 最後一個失敗原因（log 會掉失，所以留住）

// 每 tick：效果插件的 framebuffer → pixel 值流信箱（`.nce` 合成）。
// （消費端 wiring 見 gap-review §6.7；呢一步只做「產出」。）
static void ncm_nce_publish(void *plugin)
{
    const uint8_t *fb = NULL;
    uint32_t bytes = 0;
    static uint32_t dbg_n;
    const esp_err_t fe = (plugin == NULL)
                             ? ESP_ERR_INVALID_ARG
                             : nc_plugin_frame((nc_plugin_t)plugin, &fb, &bytes);
    if ((dbg_n++ % 2000u) == 0u) {
#if defined(CONFIG_NETCORE_PIXEL) && CONFIG_NETCORE_PIXEL
        ESP_LOGI(TAG, "pub: err=%s ready=%d p=%p fb=%p bytes=%u px=%u",
                 esp_err_to_name(fe), (int)nc_plugin_ready(), plugin,
                 (const void *)fb, (unsigned)bytes, (unsigned)nc_px_nce_bytes());
#else
        ESP_LOGI(TAG, "pub: err=%s ready=%d p=%p fb=%p bytes=%u（pixel 關，nce 停）",
                 esp_err_to_name(fe), (int)nc_plugin_ready(), plugin,
                 (const void *)fb, (unsigned)bytes);
#endif
    }
    if (fe != ESP_OK) {
        return;
    }
    if (fb == NULL || bytes == 0) {
        return;
    }
#if defined(CONFIG_NETCORE_PIXEL) && CONFIG_NETCORE_PIXEL
    (void)nc_px_nce_init(bytes);           // 冪等：同一個大小唔會重新要記憶體
    (void)nc_px_nce_publish(fb, bytes);
#endif
}


static const nc_task_provide_t s_provides[] = {
    { .name = "ncm.info", .kind = NC_PROVIDE_JSON, .desc = "live 模組 / arena / 每個實例",
      .json = nc_mod_info_json },
};

// ── ① 宣告：掃描＋arena 大小（原本喺 main 的 B06）──
static int ncm_declare(nc_task_res_t *out, int max)
{
    if (max < 1) {
        return 0;
    }
    // 掃描表走 PSRAM（見上面 scan_alloc 的註解）；只掃一次，declare 重入時沿用。
    if (s_scan == NULL) {
        s_scan = scan_alloc("ncm_declare");
        if (s_scan == NULL) {
            return 0;          // 明示失敗：冇掃描表就唔宣告 arena（上面已 LOGE）
        }
    }
    // 防禦性：第一次掃唔到（FS 未就緒）就再試，同舊行為一致。
    if (s_scan->count == 0) {
        nc_mod_scan_all(s_scan);
        nc_res_build();
        nc_mod_declare_res(s_scan);
        nc_res_merge();
        nc_mod_merge_cfg(s_scan);
    }

    // 掃到 N 個模組、檔案合計 B bytes → arena = clamp(B + N×1 KB, 32 KB, 512 KB)。
    const size_t arena = nc_mod_arena_bytes(s_scan);
    if (arena == 0) {
        ESP_LOGI(TAG, "ncm arena：0 個模組 → 唔宣告（省 32 KB PSRAM；加 .nce 後重開機才要）");
        return 0;
    }
    ESP_LOGI(TAG, "ncm arena：掃到 %d 個模組、檔案 %u B → 宣告 %u B（上限 %u B）",
             s_scan->count, (unsigned)s_scan->bytes, (unsigned)arena,
             (unsigned)NC_MOD_ARENA_MAX);
    out[0] = (nc_task_res_t){
        .name = "ncm.arena", .bytes = arena,
        .cls = NC_PLAN_CLS_BULK, .align = 32,
        // 整塊 arena 是「一格」的緩衝區（`.nct` / `.nce` 之後用 nc_buf_carve 由它切）
        .slot_bytes = arena, .n = 1, .flags = 0,
    };
    return 1;
}

// ── ② 載入（start_all 之後；見 nc_task_post_run）──
#if CONFIG_NETCORE_CONTENT
static void ncm_load_tasks(void);    // post-start（任務管理器）叫：掃/載入 .nct
static void ncm_effect_tick(void);   // 效果器每圈叫（見下面定義）
static void ncm_effect_load(void);   // 效果器 loop 開始前叫一次：ncm 掃/載入 .nce
#endif

static void ncm_boot(void)
{
    nc_plugin_set_pause_check(nc_ota_action_paused);   // OTA 期間唔跑插件
    const esp_err_t berr = nc_plugin_set_backend(nc_plugin_wamr_backend());
    if (berr == ESP_OK) {
        // 自己逐個載入：失敗原因要留住，等 loop 第一 tick 印返出嚟
        // （post-start 其實喺 nclog 起來之前，log 會掉失）。
#if CONFIG_NETCORE_CONTENT
        // 任務管理器（post-start）叫 ncm 掃描／載入任務插件（.nct）；
        // 效果插件（.nce）由效果器喺 effect loop 開始前叫 ncm_effect_load()。
        ncm_load_tasks();
#else
        s_loaded = 0;
        for (int i = 0; s_scan != NULL && i < s_scan->count; i++) {
            const nc_mod_entry_t *e = &s_scan->entries[i];
            const esp_err_t le = nc_mod_load_ex(e->path, (e->level >= 0) ? e->level : 5);
            if (le == ESP_OK) {
                s_loaded++;
            } else {
                (void)snprintf(s_load_msg, sizeof(s_load_msg), "%s=%s@%s",
                               e->probe.name, esp_err_to_name(le),
                               nc_plugin_wamr_last_error());
            }
        }
        ESP_LOGI(TAG, "ncm 模組載入：%d 個（%d 個被拒）", s_loaded,
                 (s_scan != NULL) ? s_scan->bad : 0);
#endif
    } else {
        ESP_LOGW(TAG, "WAMR backend 起唔到（%s）→ 模組只登記、唔跑",
                 esp_err_to_name(berr));
        if (s_scan != NULL) {
            (void)nc_mod_load_all(s_scan);
        }
    }
}

static void ncm_boot_task(void *arg)
{
    (void)arg;
    ncm_boot();
    if (s_boot_done != NULL) {
        xSemaphoreGive(s_boot_done);
    }
    vTaskDelete(NULL);
}

static void ncm_post_start(void)
{
    if (!nc_task_started("ncm")) {
        return;                         // 冇 arena（冇模組）→ 任務唔存在
    }
    s_boot_done = xSemaphoreCreateBinary();
    if (s_boot_done != NULL &&
        xTaskCreate(ncm_boot_task, "ncm.boot", 8192, NULL, 3, NULL) == pdPASS) {
        xSemaphoreTake(s_boot_done, portMAX_DELAY);
    } else {
        ESP_LOGW(TAG, "ncm.boot task 開唔到 → 喺呼叫者 task 直接載入（棧風險）");
        ncm_boot();
    }
    vSemaphoreDelete(s_boot_done);
    s_boot_done = NULL;
}

// ── ③ 啟動：arena 交插件工具，登記 post-start 同 status ──
static esp_err_t ncm_on_start(const nc_task_res_view_t *res, int n)
{
    if (n < 1 || res == NULL) {
        ESP_LOGI(TAG, "ncm：冇模組 → 唔啟動（0 B arena；加 .nce／.nct 後重開機）");
        return ESP_ERR_NOT_FOUND;
    }
    if (res[0].ptr == NULL) {
        return ESP_ERR_NO_MEM;
    }
    nc_mod_set_task_placement(NCM_TASK_CORE, NCM_TASK_PRIO);
    const esp_err_t e = nc_mod_init(res[0].ptr, res[0].len);
    if (e != ESP_OK) {
        return e;
    }
    // 兩個註冊都要喺 start_all 之內完成：main 之後才 nc_task_post_run()、
    // 主機之後才問 STATUS_GET。
    nc_mod_set_tick_hook(ncm_nce_publish);
#if CONFIG_NETCORE_CONTENT
    // 有 pixel_effect_task（CONTENT）→ 插件 tick 交效果器驅動：佢喺自己 core 每圈
    // 叫 ncm_effect_tick()；ncm 唔再需要常駐 host loop（s_loops nloops=0）。
    nc_px_effect_set_tick_hook(ncm_effect_tick);
    nc_px_effect_set_load_hook(ncm_effect_load);
    nc_px_effect_set_params_hook(ncm_params);   // mode params → 效果 params block
#endif
    (void)nc_task_post_register(ncm_post_start);
    // ⚠ 契約：nc_status 的 provider 只回「值」，key 由 status_add 補。
    // nc_mod_status_json() 會自帶 "ncm": 前綴（給舊 status_add 用），
    // 所以在這裡註冊的是 nc_mod_info_json()（純物件）。
    (void)nc_status_register("ncm", nc_mod_info_json);
    return ESP_OK;
}

// 開機摘要（scan／load 結果）留到 nclog 起來後才印，唔會喺 B06 掉失。
static void ncm_log_summary(void)
{
    static bool logged;
    if (logged) {
        return;
    }
    logged = true;
    const int host_core = (int)xPortGetCoreID();
    ESP_LOGI(TAG, "open: %s", nc_plugin_wamr_open_info());
    const int scan_n = (s_scan != NULL) ? s_scan->count : 0;
    ESP_LOGI(TAG, "ncm boot：scan n=%d bad=%d bytes=%u loaded=%d msg=%s",
             scan_n, (s_scan != NULL) ? s_scan->bad : 0,
             (s_scan != NULL) ? (unsigned)s_scan->bytes : 0u,
             s_loaded, s_load_msg[0] ? s_load_msg : nc_plugin_wamr_last_error());
    for (int i = 0; i < scan_n; i++) {
        const nc_mod_entry_t *e = &s_scan->entries[i];
        if (e->probe.decl.kind == NC_NCD_KIND_EFFECT &&
            e->probe.decl.core >= 0 && e->probe.decl.core != host_core) {
            ESP_LOGW(TAG, "%s 宣告 core=%d，但效果器 tick 喺 core %d"
                          "（改 tasks.json 或 manifest 對齊）",
                     e->probe.name, e->probe.decl.core, host_core);
        }
    }
}

#if CONFIG_NETCORE_CONTENT
// 任務管理器（post-start）叫：掃描＋載入任務插件（.nct）。load_all 會經
// nc_task_attach 登記佢哋嘅 loop，之後佢哋自己獨立運作（唔經 ncm）。
static void ncm_load_tasks(void)
{
    nc_mod_scan_t *sc = scan_alloc("ncm_load_tasks");
    if (sc == NULL) {
        return;
    }
    nc_mod_scan_tasks(sc);
    if (sc->count > 0) {
        nc_mod_merge_cfg(sc);               // tasks.json level／affinity
    }
    const int n = nc_mod_load_all(sc);
    s_loaded = n;
    ESP_LOGI(TAG, "ncm 任務插件（.nct）：掃到 %d（bad=%d）、載入 %d",
             sc->count, sc->bad, n);
    heap_caps_free(sc);
}

#if defined(CONFIG_NETCORE_PIXEL) && CONFIG_NETCORE_PIXEL
// ── 開機目錄（effects.json 的 "catalog"）──
// 目錄 = 「有咩效果、各自食咩 key」：paint 的資產表（掃描結果）＋ ncm 載入後的
// `.nce` 自述。寫返 effects.json 讓主機讀一份檔就知（見 nc_px_catalog.h）。
// 呢度只做接線：ncm 的 nc_mod_param_t → pixel 層的 nc_px_cat_param_t
// （避免 sw/pixel 依賴 ncm）。slot 數可變（最多 255），所以逐個問。
static bool cat_lookup(const char *name, nc_px_cat_head_t *head,
                       nc_px_cat_param_t *param, uint8_t cap)
{
    uint32_t px = 0;
    bool ok = false;
    uint8_t n = 0;
    if (!nc_mod_param_head(name, &px, &ok, &n)) {
        return false;
    }
    if (head != NULL) {
        head->ok = ok;
        head->px = (uint16_t)((px > 0xFFFFu) ? 0xFFFFu : px);
        head->nparam = n;
    }
    if (param == NULL || cap == 0) {
        return true;                    // 只問數目
    }
    for (uint8_t i = 0; i < n && i < cap; i++) {
        nc_mod_param_t p;
        if (!nc_mod_param_at(name, i, &p)) {
            break;
        }
        param[i].slot = i;
        param[i].type = (p.type == NC_PX_CAT_TYPE_COLOR || p.type <= NC_PX_CAT_TYPE_BOOL)
                            ? p.type
                            : NC_PX_CAT_TYPE_U16;
        param[i].min = p.min;
        param[i].max = p.max;
        param[i].def = p.def;
        memcpy(param[i].key, p.key, sizeof(param[i].key));
    }
    return true;
}

// 回 true = 已處理（唔使再試）；false = 資產表未就緒（下次 tick 再試）。
static bool catalog_update(void)
{
    if (nc_px_asset_count() <= 0) {
        return false;               // paint 未掃完：下次再試，唔好寫空目錄
    }
    const char *base = nc_store_fs_base();
    if (base == NULL || base[0] == '\0') {
        ESP_LOGI(TAG, "目錄：/data 未掛載 → 跳過");
        return true;
    }
    if (!nc_store_app_ready()) {
        ESP_LOGI(TAG, "目錄：FAT 唔喺 APP（%s）→ 跳過", nc_store_mode_name());
        return true;
    }
    char dir[96];
    const int k = snprintf(dir, sizeof(dir), "%s/pixel/effects", base);
    if (k < 0 || (size_t)k >= sizeof(dir)) {
        return true;
    }
    const esp_err_t e = nc_px_catalog_write(dir, cat_lookup);
    ESP_LOGI(TAG, "目錄：assets=%d → %s", nc_px_asset_count(), esp_err_to_name(e));
    return true;
}
#endif

// 效果器 loop 開始前叫一次：掃描＋載入效果插件（.nce），揀第一個做 live。
// 之後效果器每圈叫 ncm_effect_tick()；ncm 唔再做常駐 host。
static void ncm_effect_load(void)
{
    nc_mod_scan_t *sc = scan_alloc("ncm_effect_load");
    if (sc == NULL) {
        return;
    }
    nc_mod_scan_effects(sc);
    const int n = nc_mod_load_all(sc);
    for (int i = 0; i < sc->count; i++) {
        const nc_mod_entry_t *e = &sc->entries[i];
        if (e->probe.decl.kind == NC_NCD_KIND_EFFECT &&
            nc_mod_select(e->probe.name) == ESP_OK) {
            break;
        }
    }
    ESP_LOGI(TAG, "ncm 效果插件（.nce）：掃到 %d（bad=%d）、載入 %d",
             sc->count, sc->bad, n);
    ncm_params_replay();          // 開機時 paint 交落嘅 params，載入後補套
    heap_caps_free(sc);
}

// 效果器每圈叫：按 manifest fps rate-limit 之後 tick live effect 模組。
// 執行 context = pixel_effect_task（effect 自己嘅 core），nce publish 都喺同一 core。
static void ncm_effect_tick(void)
{
    const int64_t now = esp_timer_get_time();
    // 目錄要等 paint 掃完資產表＋ncm 載入完才寫；兩者都可能喺 start_all 內完成，
    // 所以第一次 tick 之後才做。資產表未就緒（paint on_start 較遲）就每 250 ms 再試。
#if defined(CONFIG_NETCORE_PIXEL) && CONFIG_NETCORE_PIXEL
    static bool cat_done;
    static int64_t cat_retry_us;
    if (!cat_done && now >= cat_retry_us) {
        cat_retry_us = now + 250 * 1000;
        cat_done = catalog_update();
    }
#endif
    static int64_t next_us;
    if (now < next_us) {
        return;
    }
    uint32_t period = nc_mod_period_ms();
    if (period == 0) {
        period = 10;
    }
    next_us = now + (int64_t)period * 1000;
    ncm_log_summary();
    (void)nc_mod_tick();
}
#else
// 冇 pixel_effect_task（CONTENT 關）→ 保持舊行為：ncm 自己開 loop tick。
static void ncm_loop(void *arg)
{
    ncm_log_summary();
    nc_mod_task(arg);
}
#endif

#if CONFIG_NETCORE_CONTENT
#define NCM_LOOP_N 0u
static const nc_task_loop_t s_loops[] = { { 0 } };   // 佔位：nloops=0
#else
#define NCM_LOOP_N 1u
static const nc_task_loop_t s_loops[] = {
    { .name = "ncm", .fn = ncm_loop, .arg = NULL,
      // 8 KB：tick 會經 wasm_runtime_call_wasm 入 WAMR 直譯器（C 棧），
      // 4 KB 對 task_tick + native（print/gpio）太貼。exec env 自己的 operand
      // stack 另計（WAMR_CALL_STACK）。
      .stack = 8192, .prio = NCM_TASK_PRIO, .core = NCM_TASK_CORE,
      .layer = 3, .period_ms = 0 },
};
#endif

static const nc_task_t s_task = {
    // ncm 係載入器／服務（唔係租戶、唔常駐；effect 由效果器叫、task 由管理器叫）。
    .name = "ncm", .kind = NC_TASK_SYSTEM, .level = 4, .order = 30,
    .declare = ncm_declare, .on_start = ncm_on_start,
    .loops = s_loops, .nloops = NCM_LOOP_N,
    .provides = s_provides, .nprovides = sizeof(s_provides) / sizeof(s_provides[0]),
};
NC_TASK_AUTO_REG(ncm, &s_task);
