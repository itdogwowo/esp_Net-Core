# State manager 檔案目錄計劃（Phase 1）

> 2026-12-11 定案：不再加 resource manager。所有 FAT resource metadata 由
> **state manager** 統一索引；JSON domain 自己 parse；`.nce`／`.nct` 只 index，
> effect／task manager 拿 path 後自己 open／validate／load。
> State manager 只存最輕 metadata，不存 payload／parsed object／handle。

## 1. 邊界

| 做 | 不做 |
|---|---|
| 掃描 resource roots、建 file index | parse JSON／container |
| path／kind／size／mtime／gen | content hash、CRC、ABI |
| 檔案新增／修改／刪除通知 | load / instantiate / task start |
| `.json`／`.nce`／`.nct` kind 分類 | 決定 domain 優先次序／cache 格式 |
| `/data/cache` 排除在 resource walk 外 | 把 cache 當 resource 掃 |

State manager 自己的 index cache 可以讀（如果將來有），但唔會 opendir `/data/cache`。

## 2. Phase 1 範圍

- 新 `nc_state_files` API（住 `sys/state`）。
- Boot scan 以下 roots：
  - `/data/config`
  - `/data/ui`（top-level JSON）
  - `/data/ui/pages`
  - `/data/ui/fonts`
  - `/data/pixel/effects`
  - `/data/pixel/map`
  - `/data/pixel/modes`
  - `/data/pixel/registry.json`
  - `/data/tasks`
- 每 2 s tick：重新 stat，對比 path／size／mtime／kind；有變 `gen++`。
- `.json`／`.nce`／`.nct` 都 index；container 內容不讀。
- `mode catalog` 改用 `nc_state_files` 的 `/pixel/modes` 清單，不再自己 walk；
  local watcher 語義保持：有檔 local 贏、刪光 source none、feed 可再入。
- `nc_state_files_notify(path)` 給 file action／task manager 寫檔後用。

## 3. API

```c
typedef enum {
    NC_STATE_FILE_JSON = 0,
    NC_STATE_FILE_NCE,
    NC_STATE_FILE_NCT,
    NC_STATE_FILE_BIN,
    NC_STATE_FILE_OTHER,
} nc_state_file_kind_t;

typedef struct {
    char     path[80];   // /data/...
    uint32_t size;
    uint32_t mtime;
    uint8_t  kind;
} nc_state_file_t;

esp_err_t nc_state_files_boot(void);
void      nc_state_files_tick(void);
uint32_t  nc_state_files_gen(void);
size_t    nc_state_files_count(void);
const nc_state_file_t *nc_state_files_at(size_t i);
const nc_state_file_t *nc_state_files_find(const char *path);
size_t    nc_state_files_count_kind(nc_state_file_kind_t kind);
esp_err_t nc_state_files_notify(const char *path);   // NULL = rescan all
```

- 上限：96 個檔、path 80 B；fixed array，冇 dynamic allocation。
- 每次 tick 只做一次 `opendir/stat`；冇 content hash。
- 新增／修改／刪除同一路徑以 path 為 key；gen 只在實際差異時 +1。
- 隱藏檔／`.tmp`／`.part`／`.bak` 跳過。

## 4. 接入次序

1. `main` B02：storage 掛載後、`nc_mode_catalog_boot()` 之前叫
   `nc_state_files_boot()`。
2. `file_action` tick：`nc_state_files_tick()` → `nc_mode_catalog_tick()`。
3. `mode catalog`：local scan 改讀 `nc_state_files` 的 JSON entries。
4. Phase 2（未做）：UI registry／pixel effects／map 逐步改讀同一份 index。
5. Phase 3（未做）：effect／task manager 用 `nc_state_files_count_kind` /
   `at` 拿 `.nce`／`.nct`；task manager 寫檔後 `notify`。

## 5. 驗收

- 開機 log：`state files: N（json=…, nce=…, nct=…, bin=…）`。
- 上傳 `/pixel/modes/lab.json`：`state files gen` 變，mode catalog 自動 local。
- 刪除 lab.json：local modes 清空，source none；remote feed 可再入。
- 上傳 `.nce`／`.nct`：state files 計數增加；不會 parse／load。
- `docs/00_pm/boot.svg` 的 S1/S3 描述同 implementation 一致。
- Host build／firmware build／production／bare 全過；真機 OTA 後 log 對得上。

## 6. 實作進度

- ✅ Phase 1（2026-12-11）：`nc_state_files` boot/tick/gen/notify；
  mode catalog local scan 已改讀 index，不再自己 opendir／fingerprint；
  `.json`／`.nce`／`.nct` 都 index；host `stateFiles_test`。
- ✅ Phase 2a（2026-12-11）：UI registry 改讀 state index；FAT page 熱加減
  已由 state gen 推動（12→13→12）。pixel effects／map 仍然自己掃，未接。
- ✅ Phase 2b-1（2026-12-11）：pixel `effects` 清單由 state index 提供
  （`nc_px_asset_scan_names`／`nc_px_layer_load_all_effects`）；
  map／modes 仍然由 pixel scan 自己掃。
- ✅ Phase 2b-2（2026-12-11）：pixel map／modes 也由 state index 的
  basename 清單提供（`nc_px_map_scan_names`／`nc_px_mode_scan_names`／
  `nc_px_layer_load_all_files`）；pixel_paint caller 已接三層。
- ✅ Phase 3a（2026-12-11）：`nc_mod_scan_paths()` 可由 caller 提供
  `.nce`／`.nct` path 清單，ncm 不再自己 opendir；`mod_test` 已驗。
- 🟡 Phase 3b（2026-12-11）：test build（`NC_ENABLE_TESTS=1`）加 boot shape probe：
  state index `.nce`／`.nct` paths → `nc_mod_scan_paths()`，只 probe／log，
  不 load／start。production／bare 不編 ncm。實際 task/effect activation 仍未接。
