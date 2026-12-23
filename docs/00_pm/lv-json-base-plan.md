# LV JSON 基座（自家翻譯器）計劃

> 2026-12-23／branch `feat/lv-json-base`／狀態：Phase 1 code／build／**CP-F 真機驗收完成**；
> Phase 2 `ui.json` 熱更新＋runtime command 引用驗證 code／build／真機驗收完成。
> Phase 3–5 係可選延伸，未做；核心 JSON 翻譯器／現有 8 頁 migration 已有 acceptance audit。
> **2026-12-23 真機 gate 已過**：換 CP-F（COM11 USB-Serial-JTAG）後完成 hot-reload／rollback／
> `ui.json` tests；最終 firmware 自己經 USB NC4 OTA 到 inactive slot 成功（41.2 s），
> 舊資料還原後 18/18 非 cache hash 吻合、pixel `mixed_demo` 仍自動播放。
> **2026-12-23 最終（home 正名＋字型 inspector）**：`fw=lv-json-base-5`、status
> `app=3f5e6a30`；CP-F image 2,028,672 B sha256
> `1b59f2c7c1841c4c4f98adc374b480c639edd3f53ec8bb288e08f18ffaa0ea40`。
> 8 頁＋theme/icons/OSD/fonts 會由 firmware 自動 seed 到 FAT；fresh boot 14/14 檔
> 同 repo 原檔 byte-for-byte 一致，`display.ui.src=fat`、`font=fat/fat`。
>
> **用家定案**：唔要照抄 `lv_binding_micropython`／`lvgl_micropython`，也唔另建一套
> 抽象基座。以現有 `nc_ui_spec`（JSON→LVGL interpreter）直接做我哋自己版本的翻譯器：
> **外部檔係 UI 真相、LVGL 只負責畫；改外部檔即刻生效，唔使改 C／rebuild。**
> 現有 firmware 8 頁 JSON 就係第一批 migration corpus 同 regression baseline。

## 1. 現況（實測／程式碼盤點）

- `firmware/components/ui/lvgl/`：8 頁 JSON（`ui_spec.py check` PASS），theme／icons／
  fonts／OSD／actions／bindings 都係資料；C 只做具名 action／binding provider。
- `nc_ui_spec.c` 已係 runtime translator：JSON→LVGL widgets、nav、binding、定時、
  FAT 熱載入 pages／theme／icons／fonts／OSD，內嵌 pack fallback。
- 所以**唔會再做一次「頁面搬入 JSON」**：8 頁本身已經係 JSON，且 C 已有對應
  action（部分 flow 由 C 提供）。「餘下」係翻譯器 contract 未完整：
  1. FAT 熱更新唔係交易式；壞 spec 可能清咗舊 screen 或偷偷 fallback 去內嵌。
  2. 內嵌 current page 新出現同名 FAT override 時，watch 唔會即時 reload。
  3. FAT override 被刪，唔會即時回內嵌（要切頁／reboot）。
  4. `ui.json` 原本開機讀一次（2026-12-23 已補熱更新，Phase 2）。
  5. 新頁面可以引用現有 primitive actions／bindings，但未做到 mpy 般「頁面自己嘅
     行為」全部由外部資料描述；部分具名 flow 仲綁喺 C（`nc_ui_data.c`／`nc_ui_spec.c`）。
  6. 每次頁面切換都 `lv_obj_clean()` rebuild，冇 mpy `app.build_all` 式 screen 重用／state。

## 2. 分期（每期獨立可驗收）

### Phase 1 — 現頁外部檔即時更新 contract（做緊）

- [x] Baseline：8 頁 `ui_spec.py check` PASS；找出現有 watch 只在 current 已由 FAT
  載入時才觸發、無交易 rollback、FAT 刪除無回內嵌。
- [x] `build_page()` 有任何 spec error 都當失敗，唔接受一半 widget 嘅畫面。
- [x] `load_page_from_fat()` 先保留上一頁 JSON；新頁被拒就 rollback 上一頁（而家 screen
  state 可能被 reset，起碼視覺／binding／action 可回舊頁）。
- [x] current page 無時都監察同名 `pages/<id>.json` 出現；FAT 改／刪→即時切換／回內嵌。
- [x] 同一個壞版本只試一次（記住 mtime/size），檔案再改才再試，避免每秒刷 log。
- [x] 驗證：CP-F（`NC_DISPLAY=ON`）IDF v6.1.1 build rc=0（2,373,120 B、含新 rollback
  marker）；`ui_spec.py check` PASS（8 頁、0 error）。
- [ ] 真機（未做）：現時只接住 ESP32-S3-Matrix（冇顯示／`lvgl_task` level=-1），
  未有 display 板可 OTA；壞檔／刪檔／overlay 的實機時序未量，唔當已驗。

**Acceptance**：current page 由內嵌 → 上傳同名 FAT 頁 → 1s 內轉 FAT；改壞 JSON →
舊畫面／舊 binding 保持、只 log 一次；修好或刪檔 → 1s 內回可用 spec。

### Phase 2 — 全域設定都外部化（做緊）

- [x] `ui.json`（start/refresh/categories/on_end）FAT 修改熱更新：temporary parse 成功
  才 commit，壞檔保留上一份並記壞版本；categories gen 變時 launcher 自動重建；
  刪檔回內嵌；`refresh_ms`／`page_cache` 更新 getter（consumer 仍未接）。
- [x] runtime 引用驗證：具名 action／binding key 本身已對 C tables 檢查；補埋 direct
  command data 的 `state:<key>`（string 或 `{from: state:<key>}`）——runtime 用
  `nc_ui_key_known()` 檢查，`tools/ui_spec.py` 同步對 `bindings.json` 檢查；未知 key
  令整頁 reject（配合 Phase 1 rollback）。`from` 其他無效字串亦由 validator 擋。
- 否決原構想：唔將 `actions.json`／`bindings.json` 當 runtime 可覆寫 allowlist。
  佢哋係 build-time 設計契約；runtime 真相係已編譯的 C action/key tables，
  否則外部檔寫一個 C 冇 implement 的 action 會靜靜通過但按落去乜都唔做。
- 不改 C：新增 page+ui.json 的常用 UI 更新流程要成功；文件更新 `lvgl-ui-framework.md`。

### Phase 3 — 行為也外部化（通用 primitive）

- 把 mpy `ui_common`／nav 的常用互動（set local value、toggle、select item、page flow）
  做成穩定 JSON primitive action/binding contract；外部 JSON 可定義新互動而唔改 C。
- 現有具名 action 保留作 compatibility；逐頁 migrate 到 primitive，C 只留硬件／服務
  adapter。

### Phase 4 — Page 生命週期／cache

- 參考 mpy `app.build_all`：screen 重用、保留 page-local state；external 變更只
  invalidate 受影響 screen，reload 失敗保留舊 cached screen；記憶體上限跟 PSRAM 預算。

### Phase 5 — 工具鏈一鍵部署

- WebMaster／UI Studio：驗證→寫 `/data/ui`→自動 reload→讀 `status display ui` 確認；
  失敗 rollback，不用人手抄 repo／rebuild。

## 3. 本輪檔案

- Modify: `firmware/components/tasks/lvgl_task/nc_ui_spec.c`（Phase 1）
- Update: `firmware/components/tasks/lvgl_task/include/nc_ui_spec.h`、
  `docs/00_pm/lvgl-ui-framework.md`、`docs/00_pm/status/page-10.md`（完成後）
- Branch: `feat/lv-json-base`（由 `dve` 開；未 push）

## 4. 驗證限制（本機）

- Windows 原生 ESP-IDF v6.1.1 build 用 `.testenv/idf.cmd`（需要 full access）。
- 現時只有 ESP32-S3-Matrix 接 COM5，冇 TFT／LVGL task；CP-F 只可 build，真機畫面
  驗證要等有 display 板，文件明確標「未上板」。
- **2026-12-23 Round 4 host-test fallback**：本機 MinGW gcc 仍缺 `cc1.exe`。喺
  `artifacts/build/_tmp/zigpkg` pip 安裝 portable Zig 0.17.1，並用 ignored 的 wrapper
  `artifacts/build/_tmp/gitbin/cc`（`zig cc -include zig-compat.h`）＋ workspace 內
  Zig TMP/cache。該 compat header 只補 windows-gnu 的 `fsync`→`_commit` 同
  2-arg `mkdir`→`_mkdir`，唔改 firmware。
  - `tools/hosttest/run_all.sh` 結果：**34 OK、13 FAIL（unique）**，比之前 MinGW
    幾乎完全 compile 唔到好。失敗：`task_test mod_test hub_test buf_test
    pxEngine_test pxScan_test pxLayout_test stateFile_test ncStore_test ncManif_test
    hw_action_test cacheFile_test cacheDict_test`。
  - 餘下原因：Windows Zig headers 冇 `posix_memalign`（buf/hub）、`mkdtemp`
    （stateFile/ncStore/cacheFile）、tests 硬編 `/tmp` 路徑（ncManif/cacheDict 等）、
    LLD 想寫 AppData temp 被拒（hw_action）同部分 platform assertion。**未齊 47、
    host tests 唔可以報全過**。Python gates 仍全跑；CP-F build 已綠。

### 2026-12-23 真機驗收（Round 5 後 resume）

- 新板：COM11、VID 303A:1001 USB-Serial-JTAG、舊 `9da5816e-dirty`／app `711941e0`，
  NC4 STATUS 要單播 CID `0xEAB4`（broadcast/0 唔答）。舊 `/data` 22 個存在檔案逐個
  NC4 FILE_READ 備份，manifest 有 per-file SHA-256；FILE_SCAN/manifest 舊 firmware
  本身 build 唔到（boot log SHA scan error），所以用已知路徑＋runtime registry 列舉。
- 舊 firmware USB NC4 OTA 試 4 次（4096／1024／10 ms／20 ms throttle）都 WRITE 100%、
  SHA-256 software check 過但 `esp_ota_end: ESP_ERR_OTA_VALIDATE_FAILED`；未 apply。
  用 USB-Serial-JTAG 的 esptool fallback 寫 ota_0（hash verified）→ initial otadata →
  新 firmware；舊 app 留 ota_1，partition/table/otadata 有備份。之後新 firmware
  自己用 NC4 OTA final image 到 inactive slot：**WRITE 35.2 s、54.6 KB/s、END ok、
  APPLY，41.2 s 成功**。舊 dirty firmware 的 OTA failure 未修（唔屬 UI translator）。
- 真機捉到 hotfix：registry parse_page_meta 失敗原本會清 FAT metadata→
  `nc_ui_tick` fallback embedded；valid JSON 但有 widget error 時 registry gen 又用
  `load_page_any()` fallback 洗走 rollback 的舊 FAT。已修成 registry 保留上次 valid
  metadata（只記壞 mtime/size）＋current FAT 在 registry gen 只行 `load_page_from_fat()`。
- Final build 要保留舊板 runtime capabilities：暫用舊板備份 tasks（pixel tasks level4）
  build、`CONFIG_NETCORE_PIXEL=y`/`CONTENT=y`、`PIXEL_RING_PSRAM=y`、
  `CONFIG_NETCORE_WIFI=n`（同舊 boot）；tracked 預設 tasks 已還原，冇 commit build config。
  WiFi 關返後 pixel+LVGL link 過（否則 432 B DRAM overflow）。
- 最終真機數字：valid overlay 2.242 s（src fat、reloads1）；bad syntax 0.682 s
  （errors+1，仍 fat/widgets10）；semantic bad 2.268 s rollback（仍 fat/widgets10）；
  delete 2.329 s 回 embed；ui.json logs：valid 33 ms/2/0、bad 保留上一份、undo 回
  33/2/0、delete 回內嵌、restore 16/3/2（全部 live serial log，非 reset 捕獲）。
  OTA 後 status：panel ST7789、draws21、fail0、mixed_demo `steps133/144 state0`、
  UI embed launcher 8 pages widgets10 errors0 reloads0、heap internal 46,479 B；
  18/18 非 cache 舊檔 hash 吻合。最新 1.5 s live log 仍見 1 條 display timing warning
  （唔報 warning-free）。host suite 仍 34/47 partial。

### 2026-12-23 用家 correction：現有頁面要真正喺 `/data/ui`（唔止 embed）

- 用家指「ui 下面仍然係空」。查 WebMaster `/api/manifest`：`/ui/pages` 真係得
  README，/ui 只 ui.json＋fonts README；之前係「FAT override optional」，8 頁只放
  embedded pack。呢個係 migration 未完成。
- 改 `nc_ui_spec.c`：`seed_fat_file_if_missing()`＋`seed_fat_ui_files()`，喺
  `nc_ui_init()` 最早（registry_init／load_fonts 前）將 build 內嵌 8 頁同
  theme.json/icons.json/osd.json/3 fonts 寫去 `/data/ui`。只寫 missing 或 0-byte，
  已有 external 檔（用戶改過）唔覆蓋。Fresh boot 即 registry 見 FAT page，
  startup page 直接由 FAT 讀。
- 改 `tools/ui_page_pack.py`：內嵌 page pack 改保留 original raw text（唔再 minify；
  `\r` 保留），所以 FAT seed 出嚟同 `firmware/components/ui/lvgl/pages/*.json`
  原文 byte-for-byte 一致（包括縮排／CRLF）。Theme/icons/OSD/fonts 用 existing
  binary embed arrays。
- OTA `lv-json-base-3` 先驗到 auto-seed 成功但 pages 係 compact 6499 B；改 generator
  後 build/OTA `lv-json-base-4`：1,969,968→**2,028,656 B**、sha256 `377767c3…6071689`。
  OTA WRITE 35.1 s 56.5 KB/s、END ok、APPLY；app hash 變 → factory reset →
  **冇人手 upload 下** 14/14 新 seed 檔逐個 SHA 同 repo 原檔 match（8 pages：
  launcher 16,311 B … settings 9,488 B；theme/icons/OSD；3 fonts），status
  `fw=lv-json-base-4 app=30535984 ui.src=fat page=launcher pages=8 widgets=10
  reloads=3 errors=0 font=fat/fat`、panel draws23 fail0。
- 其後還原 18 個舊非 cache config/pixel 檔（README/ui.json 同原檔相同），唔覆蓋
  已被 seed 嘅 pages/assets、唔還原舊 cache。Reboot final：sys app30535984，
  display mode `steps80/144 state0`（舊 pixel mixed_demo 播放中）、draws25 fail0，
  UI `src=fat launcher pages=8 widgets10 nav7 reloads5 errors0 theme=traework
  font=fat/fat`。WebMaster `/api/port/reclaim` 成功，UI manifest 見齊 8 pages＋
  theme/icons/OSD/3 fonts＋README/ui.json；COM11 active。
- 中途試 WebMaster API upload 時 page 上傳會 504 timeout→30 s err_busy，但 retry
  後成功；最終唔靠嗰個 partial upload（OTA factory reset 已清走），fresh boot
  證明係 firmware seeder 自己出齊。

### 2026-12-23 熱載入 log 分層（CP-F 真機）

- 用家真機 log：`ui_spec` 每秒 `熱載入：theme.json 有變`，之後 theme／icons／
  OSD／page 全層 rebuild；status `reloads=1237 / up_s=1243` 證明係每秒循環。
- 根因：`nc_ui_tick` 的 1 s watcher 先用同一個 `struct stat tst` stat theme，
  再 stat icons 覆蓋 `tst`，theme 比較實際攞咗 icons 的 mtime／size → 永遠
  「有變」；該 branch 每次再重讀 icons／OSD＋full page。
- 修：每層一個 `nc_ui_file_stamp_t`（`nc_ui_watch.h`）＋ `ui_watch_poll`；
  只 reload 真變的 layer，theme 成功才重算 OSD 顏色；icons／fonts 成功 →
  同一個 tick 只 rebuild page 一次（用記憶體 page JSON，唔重讀／唔 fallback
  embed）；OSD 獨立 watch。theme／icons parse 先 temporary 全量驗證才 commit；
  壞版本（mtime＋size）記住只試一次。
- Log tier：routine parse／per-pass（theme 色數、icons、binfont、OSD 幾何、
  page widgets、每秒計時／倒數、mode mirror、pixel plan／pool／重播、mode
  步數）改 `ESP_LOGD`；INFO 只留實際 commit 的一行摘要
  `UI 熱載入：theme.json → page home 已重建`、page 切換、生命週期、WARN／
  ERROR。`CONFIG_LOG_MAXIMUM_LEVEL=3` 時 DEBUG 全部 compile 走。
- 驗證：新 host regression `uiWatch_test` PASS（獨立 stamp、mtime／size／
  存在性、壞版本只一次）；full suite portable Zig 35 OK／13 FAIL（同之前
  baseline 34/47 的 13 個 Windows portability fail 相同，加新 test = +1 OK）。
  CP-F `lv-json-base-6`（app `c5f394ab`，image 2,028,672 B，sha256
  `d19c1533…3bca`）build rc=0、USB NC4 OTA 40.24 s success。真機 10 s quiet
  window：ui_spec／px_effect／px_content **0 行、total 0 行**，`reloads=1→1`、
  draws 21→21，mixed_demo `steps 74/144` 有前進；強制改一次 `/ui/theme.json`
  後 3 s 內只有 **1** 行 `ui_spec: UI 熱載入：theme.json → page home 已重建`，
  draws 21→22、errors=0，之後 5 s UI／pixel **0 行**、reloads 1→1。

### 2026-12-23 follow-up：用家提醒既有 `log_debug_mode`，讓它真正控制 DEBUG 層

- 既有設定：`system.json:log_debug_mode` 0=簡（E/W/I、2 KB／512 B）、
  1=詳（全部等級、8 KB／1 KB），可經 `0x1103 STATUS_SET` 即時切。之前
  `CONFIG_LOG_MAXIMUM_LEVEL=3` 把 `ESP_LOGD` compile 走，所以把細節降到
  DEBUG 後，設 1 都見唔到細節（只有 ring size／early capture 變）。
- 修：`firmware/sdkconfig.defaults` 加 `CONFIG_LOG_MAXIMUM_LEVEL_DEBUG=y`
  （default runtime level 仍 INFO）；`nc_log.c apply_level()`（以及
  `nc_log_capture()`）同時設 IDF global runtime level：quiet=INFO＋mask
  E/W/I、full=VERBOSE＋mask ALL。quiet 時 `ESP_LOGD` 在 runtime gate 已擋、
  連 hook 都唔入；full 時即時見已編入 DEBUG detail。0↔1 即時生效並記 NVS。
- 驗證：final CP-F **`lv-json-base-8`**（app `959e3098`，image 2,062,336 B，
  sha256 `595df6cdf1277d2015a26a8b7ccbb8502c6c35436fb46a91fc290f9dbe64378e`；
  v6→v8 +33,664 B），USB NC4 OTA 40.8 s success；pre-OTA backup 還原
  32/32 非 cache 檔。真機 `status log`：default `lvl=0 mask=7 buf=2048/512`，
  8 s quiet **0 行**；設 `log_debug_mode=1` → `lvl=1 mask=31 buf=8192/1024`，
  3 s 收到 186 行（D 級包括 `ui_spec mode mirror`／`px_effect plan gen`／
  `值流 pool`／`px_content 重播 mode` 等）；設返 0 後 6 s **0 行**、
  `errors=0`、draws=22、mixed_demo steps 46/144。
