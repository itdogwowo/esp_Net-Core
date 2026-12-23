# LV JSON 基座（自家翻譯器）計劃

> 2026-12-23／branch `feat/lv-json-base`／狀態：Phase 1 code／build／**CP-F 真機驗收完成**；
> Phase 2 `ui.json` 熱更新＋runtime command 引用驗證 code／build／真機驗收完成。
> Phase 3–5 係可選延伸，未做；核心 JSON 翻譯器／現有 8 頁 migration 已有 acceptance audit。
> **2026-12-23 真機 gate 已過**：換 CP-F（COM11 USB-Serial-JTAG）後完成 hot-reload／rollback／
> `ui.json` tests；最終 firmware 自己經 USB NC4 OTA 到 inactive slot 成功（41.2 s），
> 舊資料還原後 18/18 非 cache hash 吻合、pixel `mixed_demo` 仍自動播放。
> Final：`fw=lv-json-base-2`、status `app=cbcc5516`，CP-F image 1,969,312 B
> sha256 `60ad125bb2eb4b2e4fb4e8f6f856772b4c4d5e81206722ee695a0198cde66bf3`（ignored build artifact）。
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
