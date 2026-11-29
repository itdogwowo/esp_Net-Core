# 架構身體檢查（2026-11-29，晚上更新）

> 理念：Net-Core 把每粒 CPU／每個任務當成**獨立節點**：只經 NC4 協議收指令、
> 只經**緩衝區**（宣告式、固定格式）交換資料；**唔知道對方內部做什麼**。
>
> 判準來源：[component-layout.md](component-layout.md)、[system-model.md](system-model.md)、
> [buffers.md](buffers.md)、[module-buffer-interface.md](module-buffer-interface.md)。

## 0. 一句話現況

**架構層面的違規已經處理完**（A1–A6 全部有定案）；`nce/nct` 契約已收斂到 v2（32 B manifest）
而且舊世代（v1 manifest／no-manifest）已經退役。**未做的只剩可靠性與衞生項**（見 §6）。

## 1. 檢查方法

1. 逐個 component 抽 `REQUIRES`／include，對照分層表（箭頭只可以向下）。
2. 抽 `sys/ncm`＋`sw/plugin`＋`nc_px_nce` 的資料流。
3. 掃資料平面（`ports/*/data`）對 firmware 內建效果名的引用。
4. 掃 `firmware/` 內的測試／示範內容。

## 2. 發現（A1–A6）

| # | 級 | 位置 | 結論（2026-11-29） |
|---|---|---|---|
| A1 | ✅ 定案：接受 | `sys/ncm` → `sw/plugin` | 開機註冊（同 transport 登記 link 同性質），唔係 runtime 資料路徑；runtime 只認 ops／表 |
| A2 | ✅ 定案：接受 | `sw/plugin` → `driver`／`soc` | 沙箱白名單 import 實作點；只准 `nc_gpio_*` 安全腳位 |
| A3 | ✅ 定案：接受 | `bus_net` → `sys/nc4` | 線路交 bytes 係本質；只經 `nc4_link_register`／bus API |
| A4 | ✅ 已核實 | `sys/ncm` → `mod_host.h` | 只在 `#ifdef NC_MOD_HOST_TEST`；device build 唔會見到 |
| A5 | ✅ **已修** | sys 同層互 include | `component-layout.md` 規則 5 已加註「sys 內部互相依賴係平台層例外」；status §7.440 |
| A6 | ✅ **已修** | release 建置 | `EXCLUDE_COMPONENTS ncm`（release）；tests／release 都綠 |

## 3. nce／nct 專項（B1–B4）

| # | 級 | 結論（2026-11-29） |
|---|---|---|
| B1 | ✅ **按用家定案完成** | 每模組一條 loop，**`period_ms = 0`**（唔再由 host 定 10 ms 節奏），tick 完 `taskYIELD()`。用家定案：外部只可以「啟動／運行／停止／關閉／換核」，唔干涉內部執行；「中央 runner」= 啟動器＋註冊（照 nc4 link），**唔係中央 ticker**。生命週期 API 在 `nc_mod`（內部），外部控制經 `tasks.json`。 |
| B2 | ✅ **文件已寫** | OUT region 單一緩衝契約寫入 `module-lifecycle.md` §2：consumer 只可喺 tick 之間讀完；host 值流已有 double-buffer＋flip。 |
| B3 | ✅ **已收斂** | **v1 manifest 退役**（loader 拒絕）、**no-manifest 退役**（拒絕，舊 pluginTask／pluginEffect 測試已刪）；只收 v2 32 B（kind/abi/mem/stack/core）。v1 parser 只留工具／診斷。 |
| B4 | ✅ | 效果值流：guest OUT → `nc_px_nce_publish`（雙緩衝＋seq）→ effect task；只依賴 bytes。 |

## 4. firmware 內的測試／示範內容

| 位置 | 現況 | 判斷 |
|---|---|---|
| `effects/pixel_effects` | `breath`／`zone1` 已移出（`modules/lab/native_effects_lab/`）；`wave`／`solid`／`ramp` 仍在 | 引擎 primitive（唔對外名字）；資料面冇引用 → 可留 |
| `action/test_action`（0xF0xx） | 只喺 `NC_ENABLE_TESTS` 編 | 已 gate；長遠可搬 `modules/lab`（保留 native 量測） |
| `action/test_ncm_action` | 同上 | 同上 |
| `bench/effect_bench` | 只喺 `EffectPerf` project 編 | 已 gate |
| `ports/*/data/pixel/modes/diag*.json` | DATA 平面 | 測試資產；建議標 `_test` |
| `tools/hosttest/pluginTask_test`／`pluginEffect_test` | **已刪除**（只覆蓋 v1 payload ABI） | v2 由 `mod_test`＋`pluginUnified_test` 覆蓋 |

## 5. 本輪追加（2026-11-29 晚）

| # | 主題 | 結果 |
|---|---|---|
| C1 | **manifest v2 32 B** | `+24 stack u32`（0＝預設）、`+28 core i8`（-2 不講／0／1 建議；**冇 -1**）；parser 驗證、loader 使用、tools 帶 `--stack/--core`、模組重 build |
| C2 | **tasks.json 規則** | 新條目 `{"name","level":-1,"affinity":[...],"prio":3}`；level -1＝預設關閉；affinity 反映模組建議（`[1,0]`／`[0,1]`／`[0,0]`）；prio 1..6 租戶頻帶（`NC_CFG_TASK_PRIO_MAX`）；用家設定為準 |
| C3 | **生命週期** | 內部 API `nc_mod_start/stop/close/state`（DECLARED→STARTED→RUNNING→STOPPED→CLOSED）；**唔加 0x2Axx 指令**（用家：用設定／狀態）；外部用 `tasks.json` |
| C4 | **WebMaster** | `container.py` 支援 v2 32 B；`96-mode.js` 顯示 `eff_frames` |
| C5 | **state.ncst** | `/data/config` → **`/data/cache/state.ncst`**（同 `.ncc` 一齊放 derived cache） |
| C6 | **真機驗證** | 292 B v2 模組載入（ver=2、ok=1）；`tasks.json` 新格式（level -1／affinity／prio 3）；`status ncm` 有 state／stack |

## 6. 狀態總表（2026-11-30 更新）

| # | 項目 | 狀態 | 證據／備註 |
|---|---|---|---|
| 1 | **安全模式復原體驗** | ⚠️ **部分**（NVS 版未做） | RTC 版**實測會觸發**（log「安全模式（連續 3 次早崩）」）；但安全模式跳 FS 任務 → FILE_* 不可用，要等 20 s uptime 或斷電。待做：安全模式保留 file／store；或 NVS 版＋明確清除路徑 |
| 2 | **測試內容搬 modules** | ✅ **完成框架** | lab 分家＋`lab_gate`＋`FILE_MKDIR`＋`lab_pool`；真機驗證 lab 模組載入。**main 只剩 SD bench**（見 7） |
| 3 | **v1 parser 清理** | ✅ **完成** | `nc_ncd_parse` 只收 v2；`NC_NCD_MAX_FPS`／`ERR_FPS` 已刪；`ncd_test` 遷移（status §7.452） |
| 4 | **板上舊 state 檔** | ✅ **已清** | 已刪 `/data/config/state.ncst`、`/data/state.ncst`（status §7.445） |
| 5 | **新 image 上板** | ✅ **已上** | 多次 OTA（最近含 `FILE_MKDIR`／lab 池）；`status ok` |
| 6 | **WebMaster 全面核對** | ✅ **完成** | 掃過所有 `static/js/*.js`：只有 `96-mode.js` 用 `render_frames`／`eff_frames`，冇殘留 fps；container 支援 v2；pytest 295 過 1 skip |
| 7 | **SD bench 搬 lab（drv_sd）** | ⏳ **下一步** | 見 §7；CDC 部分已完成（`drv_usb`，main 無 CDC） |

## 7. 下一步（drv_sd）詳細計劃

見 [handover-2026-11-30.md](../00_pm/handover-2026-11-30.md) §3：開 `driver/drv_sd`，
把 `__wrap_sdmmc_*`＋`-Wl,--wrap=…` 由 main/CMake 搬去 component，bench handlers 搬
`modules/lab/components/test_action`，最後真機驗 SD 寫入／讀取／format／raw。

## 8. 已批核／合理例外（不變）

- `tasks/render_task` → `drv_i80`／`drv_spi_led`：文件寫明後端轉接例外。
- `effects/pixel_effects` → `pixel`（sw）：effects 依賴 sw 契約，正確方向。
- `action/*` → sys／sw：正確方向。
