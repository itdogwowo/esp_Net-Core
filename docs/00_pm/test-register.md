# 測試冊（test register）

> **用途**：追蹤每一個功能／測試而家喺邊個「收納層級」、用咩證據驗證、性能數字係
> 幾多、下一步係咩。收納入正式固件之前，呢度一定要有一行、並且引用 test id。
>
> 規則：**只追加、不覆蓋**（狀態可以更新，但歷史數字留住）。ID 一旦發出唔改。
> 層級定義見 [module-adoption.md](../03_notes/module-adoption.md)：
> **L0** 外掛 wasm 直譯 → **L1** 外掛 AOT → **L2** 原生 C 固件 → **L3** 硬件加速。

## 1. 目前條目

| ID | 測試／項目 | 類型 | 層級 | 位置 | 驗證證據（可重跑） | 性能／資源 | 狀態 |
|---|---|---|---|---|---|---|---|
| T-NCM-001 | 外掛任務載入鏈：掃描 → 建表 → attach → WAMR instantiate → tick | 加載 | L0 | `nc_mod.c`／`nc_mod_engine.c` | `status ncm`：`backend:"wamr"`、模組 `ok:1`、`attached:1`、`frames` 增長；`status tasks` 見租戶 | 每模組 linear memory 64 KB（PSRAM） | ✅ 2026-11-17 驗證 |
| T-NCM-002 | `test_hello_tasks`：列印＋讀 GPIO21＋反轉 GPIO21（1 Hz） | 功能 | L0 | [modules/tasks/test_hello_tasks/test_hello_tasks.wat](../../modules/tasks/test_hello_tasks/test_hello_tasks.wat) | CDC log 每秒 `[test_hello_tasks] tick pin21 read=1 toggle=0`／`read=0 toggle=1` 交替 | 每 tick ≪ budget 20 ms | ✅ 驗證（保留作 L0 golden） |
| T-NCM-003 | wasm 直譯 vs 原生 C 同 workload（50,000 LCG） | 性能 | L0／L2 對照 | [bench_compare_lab.wat](../../modules/lab/bench_compare_lab/bench_compare_lab.wat)＋`0xF050 CPU_BURN` | checksum 一致 `1919499729`；C 1,683 µs、wasm 24,887 µs → **14.8×** | flash +92 KB（WAMR；僅 tests 建置）；內部 heap ~15 KB | ✅ 2026-11-17 量測 |
| T-NCM-004 | 外掛任務運行中做 NC4 OTA（OTA pause） | 穩定性 | L0 | `nc_ota_action_paused()` | BEGIN 4.9 s、WRITE 6.1 s（209 KB/s）、END ok、APPLY 後 `rst=3`；無 TASK_WDT | — | ✅ 驗證 |
| T-NCM-005 | `resources.json` seed＋project preset | 配置 | L0 | `main.c seed_presets()` | `cfg.res.miss=0`；刪檔再開機重 seed 出 519 B preset | — | ✅ 驗證 |
| T-NCM-006 | WAMR × IDF 6 啟動安全（qsort const／pthread_self／memmap） | 移植 | L0 | [tools/patch_wamr.py](../../tools/patch_wamr.py)＋`firmware/CMakeLists.txt` | 冷開機 B01–B11 全 ok、`backend:"wamr"`、無 panic；`patch_wamr.py --check` = 0 | 補丁 4 個位 | ✅ 驗證 |
| T-NCM-007 | `NC_PLAN_CLS_BULK` 實際 class（reply 幀在 PSRAM） | 記憶體 | L2 | `nc_plan.c`／`main.c` | `status mem.plan`：`ok:true`、`nc4.reply0/1 cls:"psram"`；release 內部 heap 174,015 B | — | ✅ 驗證 |
| T-NCM-008 | 惡意／壞 `.nct` 容器防護（fuzz：截斷、超長 count、錯 meta size） | 安全 | L1-待 | loader + PC fuzz | **未做** | — | ⬜ 下一步 |
| T-NCM-009 | AOT 外掛（`fmt=aot`，S3 xtensa） | 性能 | L1 | 未接（`CONFIG_WAMR_ENABLE_AOT=n`） | **未做**（wamrc、PSRAM dual-bus 執行路徑） | 預期 2–4× 慢 vs C（待測） | ⬜ P3 |
| T-NCM-010 | LED pattern 任務外掛化（`nc_led_show/info`，driver 留 host） | 功能 | L0→L2 | 未做（先加 `nc_cap_led`） | **未做** | 邊界 copy 2.7 KB ≈68 µs（既有數據） | ⬜ 下一步 |
| T-NCM-011 | 每模組獨立 loop／prio／core／period（真任務調度） | 架構 | L0→L2 | loader 已 attach、未調度 | **未做** | — | ⬜ 下一步 |
| T-NCM-012 | TCP 吞吐外掛化 | 功能 | L2-保留 | 安全政策未開 network 能力 | 唔搬：測 host lwIP | — | ⏸ 決定不開放 |
| T-NCM-013 | Native ELF 外掛（`espressif/elf_loader`，trusted only） | 可選 L1.5 | 未做 | 官方 component；S3 可在 PSRAM 執行 ELF | **未做** | ≈1× C（PSRAM 取指待量）；**無沙箱** | ⬜ 可選 PoC（簽名＋ABI 白名單齊備先做） |
| T-NCM-014 | L3：S3 RMT LED matrix（DMA→RMT） | 硬件加速 | L3 | 未做（現有 `test_rgb_led_matrix` 為 CPU 波形） | **未做** | 目標 60 fps＋、CPU <10%、零 bit-bang | ⬜ M4 第一條 pipeline |
| T-NCM-015 | L3：P4 CAM→ISP→PPA→JPEG pipeline | 硬件加速 | L3 | 未做（`esp_driver_cam/isp/ppa/jpeg`） | **未做** | 目標 640×480@30 fps、CPU 只做控制 | ⬜ M4（要接線） |
| T-NCM-016 | L3：LCD/顯示（PPA/DMA2D→LCD_CAM） | 硬件加速 | L3 | 未做 | **未做** | 全屏刷新 CPU ~0、無 tearing | ⬜ M4/M5 |
| T-NCM-017 | API 呼叫成本（`nc_now_us`／`nc_gpio_read`） | 性能 | L0 | [api_cost_lab.wat](../../modules/lab/api_cost_lab/api_cost_lab.wat) | 空迴圈 725 µs／2000；now 4805 µs；gpio 5440 µs；LCG 993 µs（N=2000，多次中位數） | **約 2.0–2.4 µs／call**（其餘係迴圈本身 0.36 µs/iter） | ✅ 2026-11-17 量測 |
| T-NCM-018 | 任務模組獨立編譯工具 | 工具 | — | [tools/ncm_build.py](../../tools/ncm_build.py)＋每個模組的 `build.json` | `test_hello_tasks`（tasks）＋`bench_compare_lab`／`api_cost_lab`（lab）由工具建出；輸出 887／872／519 B | — | ✅ 2026-11-17 驗證 |
| T-NCM-019 | 外掛 GPIO 經 owner＋claim（現時直寫 gpio_set_level） | 安全／架構 | L0→L2 | `nc_mod_engine.c`（host_gpio_*）／`hw_gpio` | **未做**：模組寫 GPIO 繞過 `hw_gpio` owner、唔入 snapshot、無 claim | — | ⬜ 下一步（能力＋claim＋狀態一致） |
| T-NCM-020 | `tasks.json` 的 `prio` 覆寫（租戶 loop 優先級） | 配置 | L2 | `nc_cfg_types.h`／`nc_cfg_load.c`／`nc_task.c` | 解析 **1–6**（7 以上視為無效，唔准搶核心保留區）；loop 用 override；runtime 再夾 ≤6 | 上板：`bench_a` `prio:3` → loop `prio:3`；`prio:10`（無效）→ 回落 `prio:2`；`prio:5` → `prio:5`；租戶 runtime 仍夾 ≤6 | ✅ 2026-11-18 驗證 |
| T-NET-001 | 網絡／通道緩衝預設＝量測最優（CDC／UART／TCP／UDP／WS） | 配置 | L2 | `nc_cfg_defaults.c`／`nc4_line_net.c`／`nc4_ws.c`／`nc4_udp.c`／project `system.json` | 與 [net-results §6](../03_notes/net-results-2026-11-15.md) 對照；Matrix 過期 override 移除；legacy 對齊 | CDC 4,128×4×256；UART 1,024×4×256；TCP 2×8,205；UDP 1×8,205；WS 2×16,384 | ✅ 2026-11-18 審核 |
| T-SD-001 | SD 卡吞吐＋sector 計數（真卡；0xF012–0xF019） | 性能 | L2 | [`modules/lab/components/test_action`](../../modules/lab/components/test_action)＋[`tools/sd_bench.py`](../../tools/sd_bench.py) | Control-Panel-F（S3 N16R8 module、microSD 4-bit 40 MHz、30,436 MB 卡）標準協議 `prepare --yes`→`run`：FAT 覆寫 2 MB 9,932 KB/s、建立 9,666、FAT 讀 15,597、raw 讀 15,976、raw 寫（erase 區）10,096；FATFS 81 calls／2 MB（基準 83）。對 §7.16：覆寫 −3～4.5%、建立 −4.6～6%、讀 −1.4%～0、raw 寫 −1.8%，4K/16K FAT 讀同 raw 讀反而 +2～17%；4 KB chunk 寫 −18.5%（卡 raw 4 KB 上限 2,131 < 基準 2,317，硬件）。見 [status §7.461](../00_pm/status.md) | 舊專案驗收 raw read ≥5 MB/s → **15.98 MB/s（3.2×）PASS**；量測 protocol 要 64 KB cluster＋4 KB data 對齊＋fresh format（TRIM） | ✅ 2026-11-29 修正後重測 |

## 2. Host 測試（完全唔入固件，L2 工具）

`tools/hosttest/run_all.sh`：**12/12 全過**（2026-11-17）：
`cfg`、`cfgstruct`（含 resources 層）、`ncd`、`task`、`router`、`link`、`mod`、
`hub`、`plan`、`buf`、`portgen`、`ncm`。

## 3. 固件內測試／工具任務處置（2026-11-19 歸位：名字＝分類）

規則：**功能測試用外掛模組（動態加載）；效能測試留測試固件**（要 native 基準）；
測試 host 內部的東西留 hosttest／測試固件。
效能測試**唔另開資料夾**：名字 `test_*` 就係測試，後綴決定住邊層
（`test_*_action` → `action/`、`test_*_tasks` → `tasks/`）。

| 組件 | 位置 | 處置 |
|---|---|---|
| `hw_gpio` | `components/tasks/hw_gpio` | 正式（留固件） |
| ncm（前 `test_mod_tasks`：loader／WAMR engine） | `components/sys/ncm` | 外掛宿主；`NC_ENABLE_NCM` 開關（tests 自動開；release 預設冇、亦唔 fetch WAMR） |
| `test_action`（0xF0xx 55 條＋0xF050） | `components/action/test_action` | 留測試固件（開發／量測工具，唔係任務） |
| `test_bench_a/b/c` | **已刪（2026-11-19）** | 預設 `(0,0)` 從來唔跑；native 基準對照由 `0xF050 CPU_BURN`／`0xF0xx` 指令提供 |
| `test_rgb_led_matrix` | **已刪（2026-11-18）** | 由 pixel 生產者／渲染器取代（`components/sw/pixel`＋`tasks/render_task`；量測走 `0xF060`／`0xF061`） |
| `test_tcp`（`tcp_sink0/3`、`tcp_src0/1`） | **已刪（2026-11-19）** | 同 `components/bus/bus_net/nc_net_raw.c`（`rawbench`，:5000／:5001）重疊；吞吐量測走 rawbench 或指令 |
| `test_hello_tasks` | **已刪（2026-11-17）** | 功能測試改用外掛 `test_hello_tasks.nct` |
| `test_probe` | **已刪（2026-11-17）** | 測 host hub 內部；由 hosttest `hub_test` ＋ `0xF003 HUB_BENCH` 覆蓋 |

> 舊的 `components/dev/`（2026-11-17 引入）已取消：測試同正式碼同層，
> 只用名字區分。`NC_ENABLE_TESTS=OFF` 時 CMake 唔會收 `components/*/test_*`。

## 3.1 任務模組編譯工具

`tools/ncm_build.py`（2026-11-17）：
- `python3 tools/ncm_build.py` → 編譯 `modules/` 全部；
- `python3 tools/ncm_build.py test_hello_tasks --device` → 編譯＋複製到 MSC `tasks/`；
- 每個任務用 `<name>.build.json` 描述 fps／budget／mem／stack…，`<name>.meta.json` 描述名稱；
- WAT 用 `wat2wasm`；C 路徑預留（clang wasm32＋wasm-ld）；
- 取代舊 `tools/ncm_samples/build.sh`；2026-11-17 外掛任務源碼搬到 repo 根 `modules/tasks/<name>/`（唔屬於 firmware 樹），工具預設讀 `modules/`，`--dir` 可指向外部專案。

## 4. 更新方式

1. 每次驗證完，喺 §1 追加或更新一行（保留舊數字）。
2. 升層要引用「module-adoption §5」的量測門檻，並記錄升層原因。
3. 收納入固件（L2）要同時更新 ABI／文件／owner，並保留 L0 版本作 golden。
