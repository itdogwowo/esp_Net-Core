# LVGL UI 框架（page registry／category／boot／cache／command）

> 狀態：2026-12-10 第一批落地（auto registry＋category＋ui.json boot）；cache／command／clock 係下一批。
>
> 2026-12-17：`ui_design/` 已拆成 `firmware/components/ui/lvgl/`（firmware 正式版本；build 唯一來源）＋
> `web_tools/ui_design/`（WebMaster 工具工作區；獨立、唔自動入 build）；本文指 firmware 正式版。

> **2026-12-18 收斂**：`control_panel` 併入 `pixel_controller`；`category` 頁已刪；**`launcher`（主頁／網頁叫 home）保留**，firmware snapshot 現時 **10 頁**、`ui.json.start=launcher`。下面 §3 嘅 Category 描述只係框架（code 仍支援，snapshot 冇用）；Home＝launcher 繼續用 `ui.pages`。見 status §7.802–§7.803。

## 1. 兩個 JSON

| 檔案 | 角色 | 內容 |
|---|---|---|
| `firmware/components/ui/lvgl/ui.json`（runtime `/data/ui/ui.json`） | **全域 LV 設定** | `start`（開機頁）、`refresh_ms`、`page_cache`、`categories[]` |
| `firmware/components/ui/lvgl/pages/<id>.json`（runtime `/data/ui/pages/<id>.json`） | **每頁設定** | `meta`（id/title/icon/desc/order/category）、`root` 版面、`nav`、`update` |
| `actions.json`／`bindings.json` | 全域契約 | 具名 action／data key；page 只引用名 |

- 開機頁優先次序：`/data/ui/start`（dev 熱切頁，最高）→ `ui.json.start` → `project.start` → 第一個 page。
- `ui.json`（FAT `/data/ui/ui.json`）同 pages 一樣 1 秒熱更新（2026-12-23）：parse 成功
  才 commit；壞檔保留上一份並記住壞版本，檔案再改才重試；刪除即回內嵌。成功 commit
  會 gen++，launcher 自動重建；`start` 供下次開機／回首頁用，`on_end` 即時被讀；
  `refresh_ms`／`page_cache` 會更新並可由 getter 讀（現時 runtime 尚未有 consumer）。
  `/data/ui/start` 仍然係 dev 即時切頁。
- 加頁**唔使**改 `project.json.pages[]`：packer 自動 glob `pages/*.json`。

## 2. 自動登記（舊 `@register` 的等價物）

```text
build-time：firmware/components/ui/lvgl/pages/*.json  → packer glob  → embedded meta
runtime：  /data/ui/pages/*.json     → registry scan（1 s）
                    │
                    ├─ FAT 同名覆蓋 embedded；刪 FAT 回復 embedded
                    ├─ page meta 只存 id/title/icon/desc/order/category
                    └─ gen++ → Home／Category 自動重建
```

- 一個 page 檔案本身就是註冊；冇 import 清單、冇中央 page 表。
- 無效 JSON／`meta.id` 與檔名不符／缺 meta → 該頁被跳過，其他頁照常。
- 目前 registry 上限 `NC_UI_REG_MAX=32`、category 上限 8。

## 3. Home／Category

```text
Home（launcher）──items: ui.categories──► Category 頁（category）
                                             └─ items: ui.pages（filter=目前 category）
                                                  └─ page.enter → 獨立頁
```

- `launcher` 用 `ui.categories` provider；每項 id = category id，按 `ui.json.categories[].order` 排。
- `category.enter <id>` action 設 filter，再載入 `category` 模板頁；category 頁 title 綁 `ui.category.title`。
- `category`／`launcher` 係 hidden，不會出現在清單。
- 新 category 由 page meta 自動出現（title 預設 = id）；`ui.json.categories` 可給 title/icon/order。
- registry gen 變時，如果 current page 係 launcher／category，會自動 rebuild 清單。

## 4. Page loader／state（現況）

- `load_page_any(id)`：FAT `pages/<id>.json` → 舊 `page.json`（settings）→ embedded pack。
- 每次 page 切換仍然 `lv_obj_clean()` rebuild（state 唔保留）；這是下一批「page cache」要處理的。
- 現階段 page JSON 要有 `nav`（可空 array）同 `update`（可 `{"every":20}`）；否則 runtime 可能只載入到部分頁。
- **2026-12-23（dve 後／`feat/lv-json-base` Phase 1）current page 熱更新 contract**：
  - 無論 current 由 embedded 定 FAT 供應，每秒都睇同名 `pages/<id>.json`。內嵌頁
    一有同名 FAT 檔（合法）就 1 秒內套用；FAT 有變就重載；FAT 刪除就即時回內嵌。
  - `build_page()` 有任何 spec error 當失敗，唔接受半完成畫面。`load_page_from_fat()`
    喺 destruct 前抄低上一頁 JSON；新頁被拒就重建上一頁 rollback（page-local
    focus／edit 等狀態會 reset，但 widget／binding／action 保持可用）。
  - 同一個壞檔案版本（mtime＋size）只試一次；檔案再改才重試。唔會每秒清畫面／刷 log。
  - 限制：舊 `page.json` settings dev 覆蓋仍然係舊 fallback 路徑；其他資產
    theme／icons／fonts／OSD 已各自熱載入；`ui.json` 已於 2026-12-23 加入 1 s 熱更新。
  - **2026-12-23 熱載入分層（真機 root cause）**：`nc_ui_tick` 1 s watcher 原本
    theme／icons 共用同一個 `struct stat`：先 stat theme、再 stat icons 覆蓋同一個
    `tst`，跟住 theme 攞 icons 的 mtime／size 比較 → theme 每秒都「有變」→
    theme→icons→OSD→page 全層 rebuild／洗版。現在每層一個
    `nc_ui_file_stamp_t`（`nc_ui_watch.h`）：只有真變（或出現／消失）的 layer
    才 reload；theme 成功才重算 OSD 顏色；theme／icons／fonts 有成功變更才用
    記憶體入面的 page JSON rebuild 一次；OSD 自己 watch。theme／icons parse
    先寫 temporary、通過驗證才一次過 commit；同一個壞版本記住 mtime＋size，
    只試一次／warn 一次。
  - **log 分層**：default INFO 只留「實際 commit 的圖層」一行摘要
    （例：`UI 熱載入：theme.json → page home 已重建`）、page 切換、生命週期同
    WARN／ERROR。theme 色數、icons、binfont、OSD 幾何、page widgets、每秒
    計時／倒數、mode mirror，以及 pixel per-pass plan／pool／重播 log 改為
    `ESP_LOGD`。`firmware/sdkconfig.defaults` 開
    `CONFIG_LOG_MAXIMUM_LEVEL_DEBUG=y`（image +33,664 B），把 DEBUG 編入；
    `nc_log.c` 的 runtime gate 跟 `system.json:log_debug_mode`：
    0 = `ESP_LOG_INFO`＋mask E/W/I（2 KB／512 B，`ESP_LOGD` 連 hook 都唔入、
    冇變更時 0 UI／pixel routine log）；1 = `ESP_LOG_VERBOSE`＋mask ALL
    （8 KB／1 KB，即時顯示已編入的 DEBUG detail）。0↔1 經 `0x1103` 即時生效，
    並存 NVS／下次開機沿用。唔係 build-time 剪走，亦唔需要 rebuild 才切。

  - **2027-01-02 文字／字型**：三顆 `.bin`（zh／zh_s／icon）FAT 熱載入（zh_s 已補 1 s
    watch）；`ui_spec.py check` 改用 LVGL 9.6 cmap lookup 擋「union 有但真機 lookup=0」
    的遮蔽，並掃 lvgl_task C runtime 非 log 中文字串要求 zh／zh_s 都覆蓋。
    動態文字（mode 名、頁面 title／desc 等）仍由 mode catalog／page meta provider 提供，
    字型只負責 glyph；`ui_registry.ncst` 係可由 `/data/ui/pages/*.json` 重建的 cache，
    唔係字型註冊表。詳見 [`02_guides/ui-design.md`](../02_guides/ui-design.md) §11 與
    status §7.1004。

  - **真機 hotfix（2026-12-23，CP-F COM11）**：FAT page 有壞 syntax 時，
    `nc_ui_registry.c parse_page_meta()` 唔可以清走上次 valid FAT metadata（只更新
    壞版本 mtime/size，保留 seen）；否則 registry gen++／find 會令 `nc_ui_tick`
    自動重建並 fallback embed，壞畫面會洗走舊 FAT。至於 semantic error（valid JSON、
    未知 widget）會令 registry mtime gen++：current launcher／category 若本身係 FAT，
    `nc_ui_tick` 只准叫 `load_page_from_fat()` 的 transaction reload，唔可以叫
    `load_page_any()`（失敗 fallback embed）。真機 bad-syntax／bad-spec 後
    status 都保持 `src=fat, widgets=10, errors+1, reloads 不變`，2.4 s 冇重試。

## 5. Command（已落地第一批）

- JSON 直接寫指令 descriptor，不是先包 action 名：
  ```jsonc
  "on_press": { "cmd": "0x3105", "data": [0, 3, 0, 0, 255] }
  "on_press": [
    { "cmd": "0x3105", "data": [0, 3] },
    { "cmd": "0x3106", "data": [1] }
  ]
  ```
- `data` 可含動態引用（事件當下解析）：
  - 數字 = byte literal
  - `"self.value"` = slider 當前值
  - `"item.id"` = list row 的 item id（數字字串）
  - `"state:<key>"` = 已註冊 data key
  - `"var:<name>"` = **NCSTATE store 的 class=value 變量**（2026-12-25）：名可以係
    `NC_KEY_SYS_FRAME_MS`、`0x00000002`、或 alias `sys.frame_interval_ms`
    （unit＋schema path 最後一段）。經 `nc_state_var_get_*` 讀 store；讀唔到就 warn
    並 skip 該 step，唔會靜靜變 0。
  - `{"from":"..."}` 同義
- 同一個 `var:<name>` 亦接受於 **named action `arg`、page timer `arg`、
  bind `state:<key>` 字串／`fmt.args`**（事件／tick 當下解析）。
- `ui_spec.py` validate 時會讀 `schema/state-keys.json` 對 class=value 名單；
  未知 variable 令 page reject。`state:<key>` 舊 UI data key 不變。
- 上限：1–4 steps／8 args；值夾成 byte（0–255）。
- Runtime：`nc4_bus_local_send(cmd,payload,len)` → pack NC4 幀 → `nctx` PUSH bus；
  main 建好 nctx 後 `nc4_bus_set_local()`。
- 現時未用 `to` 欄位；所有 UI 指令都入 nctx，由 config 的 route 決定出口。
- 白名單／payload schema 仲係 TODO（現時只驗 cmd 型別／args 型別）。

舊式具名 action（`"on_press":"brightness.set"`）仍然支援。

## 6. Cache（已落地第一批）

- 「遮罩壓縮」= **representation compression**（`names.ncst` 字串池＋ID、`modes.ncst` 欄位表），不是 zlib。
- 新 `nc_cache` 通用 library：32 B header（magic／ver／codec／src_size／src_mtime／payload_len／payload_crc／hdr_crc）；
  `nc_cache_load/save/drop`；atomic tmp→rename＋.bak；CRC 壞自動刪。
- 已接入 **page registry metadata cache** `/data/cache/ui_registry.ncst`（NCRED；舊 `.ncr` 已退役）：
  - fingerprint = 目錄內每個 page JSON 的 name/mtime/size ＋ ui.json（FAT 或 embedded）；
  - hit → 直接 decode meta（12 頁 2.5 KB，vs JSON ~100 KB）；miss → scan＋重建；
  - 加／刪 page／ui.json 改 → 自動重建；corrupt → 刪＋scan；
  - 只 cache meta，不 cache 頁面 LVGL widgets。
- 現有 schedule／pixel layout／names／modes 保留自己格式；未重寫。
- 下一步：UI compiled page representation（widget/command table）＋RAM page cache。

## 7. Clock（已落地第一批）

- 新 `nc_clock`：`nc_clock_now_us()`（read-only `esp_timer_get_time()`，精確 elapsed）＋
  `nc_clock_beat_read()`（render beat snapshot）。
- Render 的 beat timer（`render_tick`，20 ms）呼叫 `nc_clock_publish_beat(period_us)`；
  seqlock：單 writer、多 reader、無 mutex。
- `status clock`：`now_us／tick／beat_ms／beat_age_ms／interval_us`。
- 真機：tick 378→521 / 2.87 s ≈50 Hz、beat_age 0–10 ms、interval 20,000 us。
- **Timer 表（已落地第一批）**：
  - `nc_timer_add(due_us, period_us, repeat, tag)`／`nc_timer_cancel(id)`；
  - render `render_tick` 每個 beat 呼叫 `nc_timer_tick(now_us)`：只比較 absolute due，
    到期寫入 event ring（`nc_timer_take_due`），不執行；
  - repeat 用 `due += period`，落後太多就重設 `now+period`（不爆追）；
  - 上限 24 timers／32 events；event ring 滿會記 drops；
  - `status clock.timer`：active／events／drops。
  - **JSON `timers` 已接**（page-scoped）：
    ```jsonc
    "timers": [
      { "after": 1000, "action": "page.home" },
      { "every": 1000, "action": "ui.refresh" }
    ]
    ```
    載入 page 時註冊；page reset 自動 cancel；render 到期後由 UI tick
    `nc_timer_take_due()` → `nc_ui_action_call()`；上限 8／頁、最小 50 ms。
  - 仍未做：動態 interval（JSON 只做固定 housekeeping）、per-page timer 的
    dynamic arg／條件。
