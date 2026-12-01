# 架構身體檢查（2026-11-29，2026-11-30 更新）

> 理念：Net-Core 把每粒 CPU／每個任務當成**獨立節點**：只經 NC4 協議收指令、
> 只經**緩衝區**（宣告式、固定格式）交換資料；**唔知道對方內部做什麼**。
>
> 判準來源：[component-layout.md](component-layout.md)、[system-model.md](system-model.md)、
> [buffers.md](buffers.md)、[module-buffer-interface.md](module-buffer-interface.md)。

## 0. 一句話現況

**架構層面的違規已經處理完**（A1–A6 全部有定案）；`nce/nct` 契約已收斂到 v2（32 B manifest）
而且舊世代（v1 manifest／no-manifest）已經退役。**未做的只剩可靠性與衞生項**（見 §6）。
（2026-11-30：§6 第 7 項「SD bench 搬 lab」已完成，見 §7。）

> ⚠ **2026-11-30 晚第二輪（§9）推翻了這句的一部分**：今日 70 個 commit 之後，
> 新出現 2 個高風險（D1 係必然 stack overflow）＋5 個中風險。D1／D2 已按用家定案
> 修復（掃描緩衝 → PSRAM；effect stack 最終 4 KB，見 §9.2.1），已上板驗；其餘未改，見 §9。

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
| 7 | **SD bench 搬 lab（drv_sd）** | ✅ **完成** | 見 §7；`driver/drv_sd`（卡 registry＋raw sector＋wrap 計數）＋lab 8 條 handler；main 冇 0xF012–0xF019 |

## 7. 已完成（原「下一步」）：drv_sd ＋ SD bench 搬 lab（2026-11-30）

計劃來源：[handover-2026-11-30.md](../00_pm/handover-2026-11-30.md) §3。實際落地：

| 層 | 做咗咩 |
|---|---|
| production `driver/drv_sd` | 卡 registry（`nc_drv_sd_attach`／`set_drive`／`ready`／`mount`／`drive`）、raw sector 存取、bus 資訊；`-Wl,--wrap=sdmmc_*`＋`__wrap_*` 計數都住呢個 component（`nc_drv_sd_io.c`，同一個 `NC_ENABLE_TESTS` 開關） |
| `main.c` | `sd_boot()` 成功後 attach、掛載後交磁碟號；刪 `#ifdef NC_ENABLE_TESTS` 的 SD bench block（551 行）＋`s_main_test_actions` 表；main 只剩 production（卡／VFS／STATUS） |
| `modules/lab/components/test_action` | 8 條 handler（0xF012–0xF019）＋8 KB 獨立 task＋64 KB 對齊緩衝，經 `nc_drv_sd_*`；表項 `NC_TEST_ALLOW_1`＋`CONFIG_SOC_SDMMC_HOST_SUPPORTED` gate |
| 行為 | 命令號／payload／JSON 欄位／數字語義不變（normalized diff 只剩 handle 替換），§7.16 舊數字仍可直接對比 |

**偏差（有意）**：handover 原本寫 `nc_sd_bench_run()` 放 drv_sd；實際把量測邏輯全部放
lab，drv_sd 只放「卡＋raw sector＋計數」——同 CDC bench 經 `drv_usb` 的做法一致，符合
2026-11-29「測試／量測一律住 modules/lab、firmware 只放產品」定案。

**驗證（2026-11-30，idf=v6.1.1 macOS）**：host 30/30、pytest 295 passed／1 skip、
lab_gate OK；SuperMini-16lane `--tests`／N16R8 release／N16R8 `--tests` 建置綠；
tests ELF 有 `__wrap_sdmmc_*`、release 冇；上板（SuperMini，冇 SD 卡座）8 條指令全部
註冊而且回正確 `sd not mounted`／`state:0`，probe 後板健康。**真 SD 卡資料路徑未驗**
（冇卡座；要 N16R8 類板）。詳見 [status.md §7.459](../00_pm/status.md)。

## 8. 已批核／合理例外（不變）

- `tasks/render_task` → `drv_i80`／`drv_spi_led`：文件寫明後端轉接例外。
- `effects/pixel_effects` → `pixel`（sw）：effects 依賴 sw 契約，正確方向。
- `action/*` → sys／sw：正確方向。

---

## 9. 2026-11-30 第二輪身體檢查（今日 70 個 commit）

> **觸發**：用家要求「今日更新可能違反系統設計（緩衝／核心分離／數據流）→ 做一次身體檢查」。
> **範圍**：`46349b7`（11-29 23:33）→ `697e5fe`（11-30 21:04 HEAD），**70 commits**；
> firmware 28 檔 `+837/−118`，其餘 docs／schema／tools／lab。
> **判準**（與 §1–§8 同一套）：[core-isolation.md](core-isolation.md) I1–I3、
> [buffers.md](buffers.md) C1–C11、[component-layout.md](component-layout.md)、
> [system-model.md](system-model.md)、[tx-path-design.md](tx-path-design.md) §9.2、
> [commands.md](../01_protocol/commands.md) 四條規則、AGENTS 鐵律 4／8／9。
> **方法**：逐檔 diff 對照判準；struct `sizeof`＋ELF 反匯編做實證；host 測試、
> schema `--check`、兩個 content-on build（release／tests）。
> **未上板**（序列埠打唔開，見 §9.6）；凡標「未上板」的 finding 都不可當 runtime 已驗。

### 9.1 發現總表

| # | 級 | 類 | 位置 | 一句話 |
|---|---|---|---|---|
| **D1** | **★高** | 緩衝（stack） | `modules/lab/.../nc_ncm_boot.c:259,274` | `nc_mod_scan_t` **11.7 KB** 放上 stack；`ncm.boot` 8 KB、effect task 4 KB → **一有模組檔必然 overflow**；✅ 已修（§9.2.1） |
| **D2** | —（已澄清） | 資源／核 | `pixel_effect_task.c` ＋ `nc_ncm_boot.c:290` | WAMR tick 搬入 4 KB stack：**實測 peak 2,792 B（4 KB 剩 1,304 free）**；曾升 8 KB 已回退（更正見 §9.2） |
| D3 | 中 | 數據流／指令歸屬 | `pixel_paint_task.c:1844–1935` | 產品域 `0x31xx` 住 tenant task；mp 住 action 層＋gmode 狀態（見 §9.8） |
| D4 | 中 | 核心分離 | `tasks/hw_gpio/nc_hw_gpio.c:136` | SYSTEM `hw_gpio` 未入 tasks.json → **既非 pin 亦非 config**（mp 對照 §9.8） |
| D5 | 中 | 核心分離／文件 | 四條 pixel loop | C 宣告對 NORMAL 無效；AGENTS §10.1 寫死係測試階段殘留（已改 tasks.json） |
| D6 | 中 | 緩衝區 | `sys/nc4/nc4_link.c:28–135` | 回音表跨核共享無鎖；只覆蓋轉寄幀，本機回覆的回音未處理 |
| D7 | 中 | 緩衝區 | `drv_uart/nc_uart_drv.c:183` | TX「非阻塞」係 check-then-write；查詢失敗靜默落回阻塞 |
| D8 | 低 | 狀態語義 | `pixel_paint_task.c:708` | `MODE_STOP` 借用 error fallback；mp 係 stop state＋action 0/1 |
| D9 | 低 | 協議文件 | `docs/01_protocol/commands.md` | `0x31xx` 未登記；mp 8 條我們 6 條＋brightness／STOP ACK 差異（文件已補） |
| D10 | 低 | 設定註冊 | `schema/state-keys.json` | 5 個 config key 係我們 lab 擴充（mp 冇）；未入 schema |
| D11 | 低 | 衛生 | 多處 | stale 註解、schema 重排 7 KB diff、boot guard 語義 |

> 與 §7.470 的關係：上次列的 8 項待決（ncm 無鎖、SYSTEM 不可 config、ncm 單 arena…）
> 本次**不重開定案**（§7.471 已接受三項）。唯一例外係 **D4**——§7.470 把它當成「修好」，
> 但本次判斷係**修錯方向**（見下）。

### 9.2 ★高風險

#### D1｜`nc_mod_scan_t` 11.7 KB 上 stack：兩個 caller 都細過它

- **位置**：`nc_ncm_boot.c` 今日新增的兩個函式：`ncm_load_tasks()`（:257–268）、
  `ncm_effect_load()`（:272–286）；兩者都宣告 `nc_mod_scan_t sc;`（:259、:274）。
- **實證**：
  - `sizeof(nc_mod_scan_t)` = **11,664 B**（host；target 實機 log **11,660 B**；
    `NC_MOD_MAX_ENTRIES 16` × `nc_mod_entry_t 728 B`）。
  - tests ELF 反匯編：`ncm_load_tasks` 同 `ncm_effect_load` 都係
    `entry a1, 0x2dc0`（**11,712 B** frame）。
  - caller stack：`ncm.boot` **8,192 B**（`xTaskCreate(..., 8192, ...)`，:188）；
    `pixel_effect_task` **4,096 B**（`nc_px_effect_task.c:463`）。
- **觸發條件**：FAT 上**有任何** `.nct` 或 `.nce` → `ncm_declare()` 宣告 arena（>0）
  → `ncm_on_start()` 成功 → WAMR backend 起得到 → post-run 的 `ncm_load_tasks()`
  **必然先爆**（11.7 KB > 8 KB；即使 `.nct` 數量係 0，frame 一樣會 allocate）。
  就算跳過 tasks 路徑，效果器 loop 一叫 load hook（`ncm_effect_load`）就會在 4 KB
  stack 爆第二次。
- **為什麼一直冇發現**：content-off 路徑用 global `s_scan`（:54），唔上 stack；
  content-on 只做過「compile check rc=0」（§7.468／§7.469）；上板時 FAT **冇模組檔**
  → `ncm_on_start` 回 `NOT_FOUND`，兩個函式根本冇被呼叫。
- **影響**：stack overflow 唔係「優雅失敗」——會改寫相鄰 heap／TCB，
  症狀係間歇 panic、`rst=4` 或靜默 corruption；呢個正係「緩衝區貼身」的硬違規。
- **修法（P0，已落地見 §9.2.1）**：兩個 `sc` 移出 stack，改成**動態 PSRAM**
  （用家定案：核心功能照跑，動態掃描緩衝向 PSRAM 申請）；**唔好**只加大 stack
  了事——11.7 KB frame 放 12 KB stack 只剩 300 B。

#### D2｜WAMR tick 搬入 4 KB effect task：原本擔心，實測 4 KB 夠（2026-11-30 更正）

- **背景**：`effect_loop()` 每圈叫 ncm tick hook → `nc_mod_tick()` → WAMR；
  舊 ncm host loop 用 8 KB，並註明「4 KB 對 task_tick + native（print/gpio）太貼」。
- **原本判斷**：把 8 KB 任務的 call 搬去 4 KB effect task，所以先把 effect stack
  升到 8 KB（§9.2.1）。
- **真機更正**：`status rt` 的 `hwm` 係**剩餘 free bytes**，唔係已用（見
  [core-isolation.md](core-isolation.md) §11 的用法）。
  - stack 8192、`.nce` live：`effect hwm=5400` → peak = 8192−5400 = **2,792 B**
  - stack 8192、冇 `.nce`：`hwm=7112` → peak = **1,080 B**
  - 所以 4 KB 會剩 ~1,304 B；**原本「4 KB 一定爆」係誤讀 hwm**。
- **已回 4,096 並真機驗**：`status ncm live=plugin_v2_lab`、frames 51→72；
  `status rt effect hwm=1304`（free）→ peak 2,792 B；冇 panic、冇 overflow。
- **風險**：peak 會跟模組變（native call／WAMR 路徑）。目前模組 manifest `stack=4096`；
  若將來 native-heavy 模組要更多，應該明示（load 時檢查 manifest stack／量 hwm 後才加），
  唔好預先長期霸 8 KB。
- **結論**：D2 由「高風險」降為「已澄清」；effect stack 保持 **4 KB**。

#### 9.2.1 修復（2026-11-30 晚；按用家定案：掃描緩衝向 PSRAM 申請）

- **`nc_ncm_boot.c`**：
  - `s_scan` 由 `static nc_mod_scan_t`（host 11,664 B／target 11,660 B，內建 .bss）改成
    `static nc_mod_scan_t *`；新增 `scan_alloc()`：
    `heap_caps_calloc(MALLOC_CAP_SPIRAM)` → 失敗退 internal（`W`，明示）→
    再失敗 `E` 並跳過（唔靜默）。同 FILE_SCAN 的 `s_scan`
    （`nc_file_action.c:420/504`：PSRAM → internal）同一個 pattern。
  - B06 的 `s_scan` 長住（`ncm_log_summary` 之後要用）；兩個 loader
    （`ncm_load_tasks`／`ncm_effect_load`）各自配一塊、用完 `heap_caps_free()`。
  - 保留原本「`count==0` 再掃一次」的防禦語義（declare 重入時）。
  - 點解唔用 `nc_plan`：掃描係 **declare 之前**就要做（用嚟計 `ncm.arena`），
    plan 未 commit——屬「declare 前的動態緩衝」，用 heap 係唯一位置。
- **`pixel_effect_task.c`**：`.stack` 曾 **4,096 → 8,192** 做 A/B；量到
  `hwm=5400`（**剩餘 free**）→ peak 2,792 B，4 KB 已足夠 → **最終回 4,096**
  （見 D2 更正；8 KB 只係 A/B，唔係長期配置）。
- **證據（tests ELF 反匯編）**：`ncm_effect_load` frame **48 B**、
  `ncm_boot`（`ncm_load_tasks` 已 inline）**64 B**、`effect_loop` **112 B**、
  `ncm_effect_tick` **64 B**；`s_scan` 符號由 11,660 B（target）變 **4 B**。
  兩個 content-on build 0 warnings、host 30/30。
- **真機驗證（2026-11-30 21:57–22:00，SuperMini `usbmodem1401`，idf=v6.1.1）**：
  OTA tests 映像（`fw=697e5fe-dirty`、`app=d53a6920`）＋
  `/pixel/effects/plugin_v2_lab.nce`（292 B、kind=effect、v2）。
  - boot log：`ncm: ncm_effect_load：掃描表 11660 B @0x3c167868（PSRAM）`
    → **掃描表真係喺 PSRAM**；冇「PSRAM 配唔到 → 退 internal」W。
  - `status ncm`：`arena=32768`、`used=212`、`live=plugin_v2_lab`、
    `backend=wamr`、`modules[0].ok=1/ver=2`；同一 boot 2 s 內 `frames 51→152`
    （effect tick ~50/s）。
  - `status rt`（8 KB A/B）：`effect hwm=5400`（**free**）→ peak 2,792 B；
    冇 `.nce` 時 hwm=7112 → peak 1,080 B。**4 KB 足夠**（見 D2 更正）。
  - 最終 4 KB 真機：`effect hwm=1304`（free）→ peak 2,792 B；plugin live、
    frames 51→72、`h_int=47,935`、`app=6fa1a8fb`；冇 panic／overflow。
  - `status mem`：`ncm.arena 32768 psram ok`；`h_ps` 2,045,452 → 1,932,600
    （Δ ≈ arena 32,768＋scan 11,660＋WAMR 65,536）。
  - 多次 reset／reboot（開 port 會 `rst=11`）全部正常起返，冇 stack overflow／panic。

### 9.3 中風險

#### D3｜`0x31xx MODE_*` 住 tenant task，decode 直接摸 paint 私有狀態

- **位置**：`nc_px_paint_task.c` 新增 `on_mode_list/get/set/stop`（:1844–1935）＋
  `s_actions[]` 登記；`mode_request()`（:151）。
- **先講冇問題的部分**：`0x31xx` 係 [commands.md §1.1](../01_protocol/commands.md)
  已分配的「核心功能域 — pixel」，payload 亦跟 mp `slave/schema/pixel.json`，
  **唔算開新域**；`MODE_SET` 無 ACK 亦同 mp 一致。
- **問題一（歸屬）**：commands.md 規則 4 寫明「產品域 handler 住
  `components/action/<域>_action/`；`main.c` 只做裝配」。呢四條係**產品域**，
  卻住喺 `tasks/pixel_paint_task`（tenant、可被 tasks.json 關掉）。
  同 `0xF06B`／`0xF06D` 的 test handler 同一個位，但產品域唔應該沿用這個例外。
- **問題二（跨核狀態）**：usb0 → decode0（core0），paint → core1（tasks.json）。
   handler 讀 `s_content.ready`／`s_content.fallback`（plain bool，:1871）——
   `s_content` 的 `lock` 只護 `0xF06B` 的 `last*`（:514–525），**唔係護呢兩個 flag**；
  寫 `s_pending_mode`／`s_pending_start_ms`／`s_cur_mode_id`（volatile，單寫單讀勉強可，
  但兩個 decoder 同時 `MODE_SET` 會交錯成「A 的 id ＋ B 的 start」）。
- **問題三（use-after-free）**：`on_mode_*` 迭代 `nc_px_mode_table()`（回 `&s_modes`）；
  但 `0xF06F` reload 會 `nc_px_layer_load_all()` → `nc_px_layer_clear()` 做
  `free(s_modes.item)` ＋ `memset(&s_modes, 0, …)`（`nc_px_layer_scan.c:184–186`）。
  reload 係 paint task 在 core1 做，decode 在 core0 迭代——中間冇 `s_plan_mtx`
  （該鎖只護 plan swap，唔護 `s_modes`）→ **讀已 free 的 PSRAM**。
- **問題四（共享 scratch）**：`on_mode_list()` 用 `static uint8_t p[2+2*250]`（:1849）。
  `static` 係為咗避開 decode 3 KB stack（鐵律 8 正確），但兩個 decoder（P4 有
  decode0／decode1）同時收到 `MODE_LIST` 會互相覆寫回覆資料。
- **修法（P1）**：① 把 MODE 狀態集中一個 `pixel_mode_state_t`，用 spinlock
  （或 `atomic` snapshot）由 paint 發佈、decode 只讀；② handler 直接寫
  `nc4_decoder_reply_buf()`（`reply_bin` 已有），刪 `static p`；
  ③ mode table 改 immutable＋refcount，或 reload 完先 swap 指標；
  ④ 長遠搬去 `components/action/pixel_action/`（或像 `drv_i80` 後端例外咁明文登記）。

#### D4｜`hw_gpio`（SYSTEM）應該由 `tasks.json` 決定，`CORE_ANY` 係「兩頭唔到岸」

- **位置**：`nc_hw_gpio.c:136`；任務宣告 `.kind = NC_TASK_SYSTEM`。
- **機制**：`load_cfg()` 對 SYSTEM 任務直接 `continue`，`cfg_aff` 永遠 `(-1,-1)`
  （`nc_task.c:536`）；`.core = -1` → `xTaskCreate()`（不 pin）。
  即係：**既唔係 tasks.json 決定，亦唔係 pin 死**，只係交咗俾 FreeRTOS 排。
- **權威對照（mp）**：mp 的 `TaskManager.register_task()` 為**每個** task 記
  `default_affinity`（`slave/lib/sys/task_manager.py:85`），`SYS_TASK_SET 0x1007`
  可執行期改任何 task 的 affinity（`slave/action/sys_actions.py:190`、
  `slave/schema/sys.json:20`）。本專案的等價物係 `tasks.json`（開機讀、affinity
  `[a,b]`）；所以正解係**把 hw_gpio 放入 tasks.json**，唔係留 `CORE_ANY`。
- **證據**：真機 boot log `task: loop [hw_gpio] L2 → core 2147483647`
  （＝tskNO_AFFINITY）；`status rt` 顯示 `core=-1`。
- **判斷**：§7.470 把它列為「修好」係**修錯方向**：若目標係「全部任務可調配」，
  應該令它受 tasks.json 管；`CORE_ANY` 只係拿走 pin，冇令它可配置。
- **修法（P3）**：① 短期 pin 回 core0（避免浮動）；② 正解：`hw_gpio` 加一條
  tasks.json entry（或任務管理器支援 SYSTEM task 的 affinity 覆寫），C 的宣告只做
  預設。見 §9.8。

#### D5｜四條 pixel loop 改 `CORE_ANY`：代碼方向正確，係 AGENTS §10.1 文件未跟上

- **事實**：NORMAL 任務的核一直只由 tasks.json 決定（`load_cfg():536–570`：
  未設定＝`(0,0)`＝唔跑；有 entry 就覆蓋）。所以 `.core` 改 `CORE_ANY` 對行為
  零改變；**tasks.json 才係真相**（用家 2026-11-30 再次定案）。
- **問題在文件**：AGENTS §10.1 之前把 core0／core1 寫成事實（測試階段殘留）；
  已改成「core 由 tasks.json」並加註 `hw_gpio` 待辦。
- **另一個真的行為改變**：`nc_mod.c` `s_task_core` 由 `1` 改 `-1`，
  `nc_mod_load_ex()` 對 EFFECT manifest 的 core 檢查由「唔同就拒絕」降為
  「只當提示」（:596–606）。「效果只能跑 manifest 指定核」契約被放寬，
  要寫入 ncm-contract／module-lifecycle。
- **修法**：文件（已做 §10.1）；manifest core 降級寫入 ncm-contract；
  boot log／`status tasks` 印四任務實際 core（boot log 已有）。唔需要改 code。

#### D6｜link 回音表：跨核共享可變狀態，無鎖

**兩個入口**
1. **記錄（producer）**：任何一條線收到幀（core X）→ `parser_forward()` →
   `nc4_link_send(dest)` → 成功後 `echo_record(dest)` 寫 `dest->echo_q[echo_n]`、
   `echo_n++`（`nc4_link.c:87`）。
2. **判定（consumer）**：同一條 dest 線收到幀（core Y）→ `parser_dispatch()` →
   `nc4_link_is_echo(dest)` 讀／搜尋／刪除同一組 `echo_q/echo_n`（`nc4_link.c:117`）。

**為什麼要記錄（先答「轉寄就轉寄，為什麼要記」）**：唔係為咗並行污染，係
**半雙工物理事實**——TX／RX 同一條線（或同一支腳 open-drain）時，送出的 bytes
會由自己的 RX 收回來；唔記就認唔出，會重複執行廣播、把回音轉去主機、或把本機
回覆的回音當新幀。全雙工或有 RS485 DE 方向控制就唔需要（`echo=0`）。記錄
fingerprint 係「冇時間常數」的認法（唔使等），但佢**必須由線的 owner 私有**；
擺喺 `parser_dispatch()` 俾兩個核摸係層級錯置。排隊卡只解決 concurrency，
**唔解決物理回音**。

**問題**：如果 X≠Y（例：CDC 在 decode0、UART 在 decode1；或任何 task 呼叫
`nc4_link_send`），兩邊同時改 `echo_n`／陣列，**冇鎖、冇 atomic**（只有
`frames/bytes/drops` 計數器用 atomic）：
- `echo_n++`／`--` 係 read-modify-write → 可以互相覆蓋（漏記錄／重複消耗）；
- `echo_record` 在 `echo_n>=2` 時 shift、`is_echo` 命中時亦 shift＋`echo_n--`；
  交錯會令 index 錯位，最壞 `echo_q[echo_n]` 越界寫（`echo_n` 係 `uint8_t`）
  → 記憶體 corruption。

**第二個問題（覆蓋範圍）**：表只記「經 `nc4_link_send` 轉寄出去」的幀；本機
handler 的回覆走 `ctx->send`（bus send），唔入表。單線半雙工下，**自己回覆的回音**
照樣由 RX 收回 → 會被當新幀（ADDR 過濾／轉寄）。文件只寫「回覆唔會被誤殺」，
冇寫「回覆的回音唔會被抑制」。

**第三個（時序）**：`echo_record()` 在 write 返回之後才寫；極快的 loopback／短幀，
回音可能在記錄前已被 parse → 漏一次。

**可達性**：現時 S3 lab config 兩條 link 都在 decode0；P4 uart0 在 decode1，但
routes 冇「另一核 → uart0」的 out → **今日未觸發**。`nc4_link_send()` 係公開 API，
將來多核 routes 就會中。

**修法（P2；定案見 [link-ownership.md](link-ownership.md)）**：每線一個 owner，
echo 表由 owner 私有，喺 **link RX 入口**過濾；`parser_dispatch()` 唔再查 echo。
Spinlock 只係臨時，唔係目標。**唔好為回覆加 special case**：所有 TX 經同一條
link TX 路徑，echo 偵測係該路徑的副產品（自然覆蓋轉寄＋本機回覆）；表大小係
實作參數，唔好因 single outstanding 就 hardcode 1 格。
mp 冇呢層（mp 冇 NC4 link echo），屬我們自己的 link 實作。

**已落地（2026-11-30 晚，step 1）**：

- `nc4_link` 的 echo 線加 **per-link mutex**：`nc4_link_send()` 同
  `nc4_link_is_echo()` 都喺同一把鎖內做 write／record／consume →
  `echo_q/echo_n` 唔再係無鎖跨核共享；TX 亦自然一次一幀。
- `parser_dispatch()` **唔再直接 call `nc4_link_is_echo`**：新增通用
  `nc4_set_rx_filter()` hook（`nc4.c`），由 main 喺開機裝 `link_rx_filter`。
  parser 只知「有 filter」，唔知 echo／半雙工。
- **所有 UART TX 經同一條 link 路徑**：UART bus 的 `.send` 由
  `nc_uart_drv_send` 改成 `uart_link_send_bus()` → `nc4_link_send()`；
  轉寄同本機回覆都入 echo 表，唔使為回覆加分支。
- **真機（loopback 配置）**：轉寄 1 幀 → `links.uart0.frames=2`、
  `echo_drop=1`、`bus.uart0.frames=2`、冇重複執行／panic。
- **step 2（2026-12-01）**：echo 線改 **owner TX task＋2 格 PSRAM queue**；
  `nc4_link_send()` 只 enqueue，write／echo_record 只由 owner task 做 →
  echo 表**單核私有**、唔再跨核共享；queue 滿回 `ESP_ERR_NO_MEM`。
  per-UART reply 路徑用 bus 自己的 `send_arg` link 名（唔再單一 global）。
- **未做**：多 UART bus 建立迴圈（現時只建第一條 enabled UART）、router 對 queue
  滿的 drop／減速、回覆路徑 runtime 專項測試。

#### D7｜UART TX「零時間常數」係 check-then-write

**背景**：`uart_write_bytes()` 在 TX ring 夠位時只 copy 就返回；唔夠位會 block
到整幀入 ring（19200／4 KB ≈ 2 s）。

**歷史（避免再改返）**：`21d681f` 先加 200 ms bounded wait（環滿等最多 200 ms
再 drop）；同日 `2c9b2df` 已改成「環滿立即 −1」（下面代碼）。但 check-then-write
race 仍在，而且根因係上層（router／forward）生產快過線路，唔係缺一個 timeout。

**新代碼**（`nc_uart_drv.c:183`）：
```c
free = uart_get_tx_buffer_free_size();
if (free < len) return -1;          // 環滿：drop
return uart_write_bytes(...);       // 呢度仍然可能 block
```

**Race**：check 同 write 唔 atomic。兩個 writer 同時見到 `free ≥ len`（例：
decode0 轉寄 USB→uart0，decode1 在同一 uart0 回覆；或任何 task 叫
`nc4_link_send`）→ 第二個入到 `uart_write_bytes()` 仍然等，正正係要避免的 WDT
路徑；而且佢係「等」唔係「drop」，link 的 `drops` 亦唔會計。

**靜默 fallback**：如果 `uart_get_tx_buffer_free_size()` 回非 `ESP_OK`
（driver 未裝／ring 關閉），`if` 條件 false → 直接 call blocking
`uart_write_bytes()`，**冇 W、冇 drop 計數**（鐵律 9）。

**已落地（2026-11-30 晚，step 1）**：

- UART 回覆改經 link（`uart_link_send_bus`），同轉寄同一條 TX 路徑；
  半雙工線的 link mutex 令 `free check + write` 對所有 link writer 序列化，
  check-then-write race 喺 UART 半雙工線消失。
- `uart_get_tx_buffer_free_size()` 失敗 → `ESP_LOGW`＋回 −1，**唔再靜默落
  blocking `uart_write_bytes()`**。
- 半雙工 TX 鎖改 **非阻塞**（`xSemaphoreTake(..., 0)`）：busy 回
  `ESP_ERR_INVALID_STATE`＋`drops++`，唔 block decode；protocol 上第二個送
  唔應該存在，所以明示拒絕而唔係等。
- **未做**：有界 TX queue＋backpressure（step 2）；上層 router 仍可以過量
  生產，queue 滿／傳輸失敗的 policy 要喺上層落地。

**可達性**：現時每條 UART link 只有一個 decoder core 寫（S3 全部 decode0；
P4 uart0→decode1 但冇第二個 writer）→ **今日未觸發**。

**修法（P2；定案見 [link-ownership.md](link-ownership.md)）**：每線一個 owner＋
**有界 queue（4–8；半雙工 1–4）＋一次一幀**：指令一幀一幀、FIFO、唔會 byte 交錯；
queue 滿明示 drop／錯誤，由 router 決定重試／丟。**Queue 係允許的實作，唔係協議
錯誤**。Protocol 的「master 發 → 等回覆／查 status → 才發下一個」係**上層
（router／master）責任**；router 要自己防環／防重複／防無限灌，唔應該由 transport
用等待補。Owner 單一 writer 落 driver（check 安全）；**唔准再加時間常數／等待**；
per-port mutex 只係臨時。查詢失敗要 −1＋`ESP_LOGW`，唔准靜默落 blocking。
mp 冇對應。

### 9.4 低風險／文件


#### D8｜`MODE_STOP` 用 error fallback；mp 係 first-class stop state

- **mp 權威**：`GlobalMode.stop_mode()`（`slave/lib/sys/global_mode.py:144`）設
  `mode_id=0`、`mode_seq++`、`mode_start_at=0`；像素端見到 `mode_id=0` 就停／黑。
  `04_pixel_protocol.md §2.5`：action `0`＝暫停（保留模式狀態、`running=0`）、
  `1`＝全關閉（停＋清燈＋省電）；單播執行後回 `0x3104` 作 ACK、廣播不回。
- **我們**：`s_pending_stop` → `content_set_fallback("MODE_STOP")`（:704–709）；
  fallback 本來係「資產壞／切 mode 失敗」的錯誤狀態（`ready=false`、
  `fallback=true`、`fallback_why`）。結果：MODE_GET 分不清「用戶叫停」同「壞機」、
  pause 狀態冇保留、action 忽略、冇 ACK。
- **修法**：獨立 stopped 狀態（最少 `mode_id=0`＋reason code；有 seq 更好），
  action 0／1 分開，單播 STOP 回 `0x3104`（廣播不回）。見 §9.8。

#### D9｜`0x31xx` 協議權威：mp schema＋文件；我們 commands.md 未登記，且有行為差異

- **權威**：mp `slave/schema/pixel.json`（8 條）＋
  `doc/01_protocol/02_command_index.md`、`04_pixel_protocol.md`。
- **mp 參考實現**：`pixel_actions.py` 有 list／set／stop／detail；
  **`0x3103/0x3104` 文件話「2026-10 已補 handler」，但 code 冇 `on_mode_get`
  （04 §0 亦寫「尚未實作」）** → mp 文件自身矛盾；schema 有定義。
- **我們**：`commands.md` §2 本來冇 0x31xx；現已補 §1.1.3。實作 `0x3101–0x3106`；
  `0x3107/0x3108` 未做。
- **行為差異（mp 權威）**：brightness 0–254／255=不改（我們忽略）；
  MODE_STOP action 0/1＋單播 ACK（我們忽略＋冇）；MODE_SET type=0 應拒絕
  （我們接受）；MODE_LIST count 255（我們 250）；DEV 模式（10 s 無通訊 →
  type0/id1）未做；廣播規則（SET/STOP 不回、GET/LIST/DETAIL 單播必回）。
- **「超出設計」判定**：冇新號碼；唯一「超出 mp 參考實現」係 `0x3103/0x3104`
  （schema 有、mp code 冇，我們補做）。其餘係未達語義。
- **修法**：文件已補；代碼按 mp 修 brightness／STOP action＋ACK／list 255／DEV／
  `0x3107-08`（優先次序見 §9.8）。

#### D10｜5 個 config key 未入 schema；而且 mp 冇呢啲 key（係我們 lab 擴充）

- mp `slave/config.json` 的 `UART` 只有 `id/baudrate/rxbuf/txbuf/en_settle_ms/GPIO`；
  **冇 `invert_tx/invert_rx/open_drain/loopback`**；mp 亦冇 NC4 link echo
  （它的 echo 係 UI 顯示 echo）。呢 5 個係本專案為 AO3400 單線／半雙工加的
  **extension**，唔可以引用 mp 做權威。
- 現時只出現在 parser（`nc_cfg_load.c:346,852–854`）；`schema/state-keys.json`
  冇 uart unit、links 亦冇 echo → `status cfg`／state API／`config-schema.md`
  見唔到；`gen_state_keys --check` 只驗生成檔 vs schema，唔會反向抓 parser。
- **修法**：schema 加 UART unit＋`LINKx_ECHO`（生成後跑 gen）；文件標明
  「本專案 extension，mp 冇」。

#### D11｜衛生（mp 冇對應；純我們自己的文件／代碼一致性）

- `nc_bus_uart.c:21` 仍寫「drv 會阻塞到整幀排入環」——今日已改「環滿即丟」。
- `main.c:1996` 的 nce 註解仍寫「單 writer（ncm 模組任務）」——今日 writer 已變成
  effect task（`ncm_effect_tick` 內 publish）。
- `schema/state-keys.json` 由 2-space 重排成 4-space：`git diff` 7,084 行，
  `--ignore-all-space` 只 16/8 行（8 個 enum 值）。建議用固定 formatter 重生成，
  唔好讓格式噪音蓋住真改動。
- boot guard 改「只計真早死」係好事，但「連續 3 次**20 s 內**早死」的 20 s 只存在
  程式碼（`boot_guard_ok`），文件仍寫「連續 3 次早崩」；要補一句。

### 9.5 已核實符合設計（今日改動）

- **回音抑制的位置正確**：`parser_dispatch()` 在轉寄／ADDR 過濾**之前**查
  （`nc4.c:488`），命中即整幀丟；指紋只讀尾 4 B CRC、不重算；counters 用 atomic；
  `link_test` 覆蓋「只算一次／CRC 不同／長度不同／NULL／未登記」。
- **UART 環滿明示失敗**：`nc_uart_drv_write()` 回 −1 → `nc4_link_send()` 計入
  `drops` 並記 `last_err`；`status net` 見得到（唔係靜默丟）。
- **`status_put_nce` 唔 copy payload**：保住「單 writer／單 reader」雙緩衝契約
  （`main.c:1996` 的註解雖然 stale，但改動方向正確）。
- **PULL poll 修正**：`last_data_us` 移出 `for(;;)`（`nc4_bus.c:631`），
  1 ms 快速輪詢真正生效；busy／ready 分支每 256／64 輪 `vTaskDelay(1)` 讓 IDLE
  餵 WDT（有真機 `rst=6` 對照）。
- **未型別 hardware 段 enable=1 大聲 W**（`nc_cfg_load.c:1119`）：唔再靜默失效。
- **`NC_LINK_ESPNOW` 唔建 ghost transport**：config 只做 route 佔位，driver 自己
  `nc4_link_register()`；`link_audit()` 對 routes 出口缺失有 W。
- **`nc_state_file` 自建父目錄**：`/data/cache` 唔再靜默寫失敗。
- **移除死 Kconfig `NETCORE_PIXEL_CORE`**：避免「改了 config 但冇效」的假旋鈕。

### 9.6 建議次序與驗證

| 次序 | 做什麼 | 驗收 |
|---|---|---|
| ~~**P0**~~ ✅ | D1＋D2：掃描 buffer 移出 stack（PSRAM）；effect stack **4 KB**（8 KB 只做 A/B） | **已上板驗**（§9.2.1／D2）：scan @PSRAM、`live=plugin_v2_lab`、`frames` 51→72、`effect hwm=1304`（free）→ peak 2,792 |
| P1 | D3：MODE 狀態集中＋鎖；handler 用 reply buffer；mode table 唔好 free 住 | host test（新增併發／reload 測試）＋真機 0x3101–0x3106 |
| P2 | D6／D7：echo 表鎖或同核 assert；UART per-port mutex | 多核 config（P4）壓力測試；`drops` 計數 |
| P3 | D4（hw_gpio pin 回 0）、D5（AGENTS §10.1）、D9／D10（docs／schema） | board check、`gen_state_keys --check`、文件 diff |

**本次已做（靜態／build／上板）**

- `bash tools/hosttest/run_all.sh`：**30/30 通過**（HEAD `697e5fe`）。
- `python3 tools/gen_state_keys.py --check`：OK（v2、286 key、16 unit、
  crc `0x09970283`、doc 同步）。
- `python3 make.py build ESP32-S3-SuperMini --project ESP32-S3-SuperMini-16lane`：
  rc=0、**0 warnings**、789.9 KB。
- 同上 `--project ...-16lane-espnow --tests`：rc=0、**0 warnings**、1.4 MB；
  修復前 ELF 反匯編係 `0x2dc0`（11,712 B），修復後 `ncm_boot` 64 B／
  `ncm_effect_load` 48 B／`effect_loop` 112 B。
- **上板**（SuperMini `usbmodem1401`、idf=v6.1.1、最終 `app=6fa1a8fb`）：
  見 §9.2.1——boot log `掃描表 11660 B @0x3c167868（PSRAM）`、`status ncm`
  `live=plugin_v2_lab`／frames 51→72、`status rt effect hwm=1304`（4 KB，free）
  → peak 2,792；`h_int=47,935`；多次 reset 冇 panic。
- **已改**：D1／D2（`nc_ncm_boot.c`、`nc_px_effect_task.c`），見 §9.2.1；
  其餘 D3–D11 **未改**（等用家決定）。

### 9.7 限制與不重開的項目

- 今日 70 個 commit 之中，`tools/`（`ota.py` 容錯、`nc4_file.py --addr`、
  `sd_bench.py`）同 lab 流程改動**唔在**本次三條軸的範圍；只確認冇改 NC4 frame 格式。
- §7.471 已定案的三項（ncm 單 arena、冇模組仍宣告一輪、dead component 編譯）
  **不重開**；`nc_mod` 冇鎖（§7.470 B3）仍然存在，係 D3／D6 的同類風險，
  但屬已知項，唔重複計數。
- `nc4_bus` 今日加的 `vTaskDelay(1)`（WDT 修正）：如果 decode1 在 core1
  （P4 的 uart0 就是），這是「非 core0 的定時等待」→ 觸碰 I1／I3；屬 core-isolation
  §3 V1／V2 同一類既有違反，唔算今日新增類別，但應在該節補一筆（decode 路徑
  正式有定時等待，之前只有 sleep/poll）。
- 真機 runtime（效果插件、`.nct` attach、MODE_* 三機同步）今日已有部分驗證；
  本次**冇**重跑，因為板不可達。

### 9.8 mp_Net-Core 權威對照（2026-11-30；用家指示）

> 用家定案：mp_Net-Core 係權威；D3／D8–D11 去 mp 找答案；D4／D5 核心一律由
> `tasks.json` 決定（AGENTS §10.1 舊寫法係測試階段殘留，已改）。

**A. 指令（0x31xx）** — 完整表：[commands.md §1.1.3](../01_protocol/commands.md)

- mp schema 8 條（`slave/schema/pixel.json`）；我們做 6 條，`0x3107/0x3108` 未做。
- **冇新指令**超出 mp；唯一「超出 mp 參考實現」＝ `0x3103/0x3104`：schema 有、
  `pixel_actions.py` 冇 `on_mode_get`（mp 文件 `02_command_index.md` 話「已補」，
  `04_pixel_protocol.md` §0 話「尚未實作」——文件自身矛盾），我們按 schema 補。
- 未達 mp 語義：`MODE_SET.brightness`（0–254／255=不改，我們忽略）；
  `MODE_STOP.action`（0=暫停、1=全關閉）＋單播 ACK（我們忽略＋冇）；
  `MODE_LIST.count` 255（我們 250）；`MODE_SET` type=0 應拒絕（我們接受）；
  DEV 模式（10 s 無通訊 → `type0/id1`）未做。

**B. 行為（mp 依據）**

- **D3**：mp 的 `0x31xx` handler 住 action 層
  （`slave/action/pixel_actions.py`，中央 `registry.py`／`app.py` 註冊）；
  狀態住 `gmode`（`mode_id`／`mode_seq`／`mode_start_at`，
  `slave/lib/sys/global_mode.py:98,144`），consumer（PixelTask）自己讀。
  我們住 paint task、decode 直接摸私有 state → 應搬 action 層＋shared service。
- **D8**：mp `stop_mode()` ＝ `mode_id=0`、`mode_seq++`；文件再分 action 0／1
  （暫停保留狀態／全關）→ 我們借用 error fallback 係錯語義，應改 stopped state。
- **D4／D5**：mp `TaskManager.register_task()` 每個 task 都有 `default_affinity`
  （`slave/lib/sys/task_manager.py:85`），`SYS_TASK_SET 0x1007` 可改任何 task
  （`slave/action/sys_actions.py:190`、`slave/schema/sys.json:20`）。
  本專案等價物＝`tasks.json`；所以 pixel 四任務由 tasks.json 決定係正確，
  `hw_gpio` 應該入 tasks.json（而唔係 `CORE_ANY` unpinned）。
- **D10**：mp `UART` config 冇 `invert_tx/invert_rx/open_drain/loopback`；mp 亦冇
  NC4 link echo（它的 echo 係 UI 顯示）→ 呢 5 個 key 係我們 extension，要入我們
  schema，唔可以引用 mp。
- **D6／D7**：mp 冇對應（mp 冇 NC4 link echo／我們的 UART TX drop policy）；
  屬我們自己的 link／driver 層，維持原判定。

**C. 已改文件**

- [AGENTS.md §10.1](../../AGENTS.md)：core 由 `tasks.json`（圖中 core 只係示例；
  `hw_gpio` 待辦）。
- [commands.md §1.1.3](../01_protocol/commands.md)：0x31xx 對照表＋偏差。
- 本節／D4／D5／D8–D10 判定更新。

**D. 未改代碼（等用家決定）**

- `0x31xx`：brightness、STOP action＋ACK、`0x3107/08`、list 255、DEV；
- `hw_gpio` 入 tasks.json；
- D6／D7 的鎖／assert。
