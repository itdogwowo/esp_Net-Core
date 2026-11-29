# 架構身體檢查（2026-11-29）

> 理念：Net-Core 把每粒 CPU／每個任務當成**獨立節點**：只經 NC4 協議收指令、
> 只經**緩衝區**（宣告式、固定格式）交換資料；**唔知道對方內部做什麼**。
> 呢份檢查「最近一大批修改之後，邊啲地方違反咗」。
>
> 判準來源：[component-layout.md](component-layout.md)（分層／五條機械規則）、
> [system-model.md](system-model.md)、[buffers.md](buffers.md)、
> [module-buffer-interface.md](module-buffer-interface.md)。

## 1. 檢查方法

1. 逐個 component 抽 `REQUIRES`／include，對照分層表（箭頭只可以向下）。
2. 抽 `sys/ncm`＋`sw/plugin`＋`nc_px_nce` 的資料流（邊個直接讀寫邊個）。
3. 掃資料平面（`ports/*/data`）對 firmware 內建效果名的引用。
4. 掃 `firmware/` 內的測試／示範內容（`test_*`、bench、demo effects）。

## 2. 發現（P0 = 直接違反理念；P3 = 衞生）

| # | 級 | 位置 | 證據 | 為什麼違反 | 建議 |
|---|---|---|---|---|---|
| A1 | **P0** | `sys/ncm` → `sw/plugin` | `sys/ncm/CMakeLists.txt` `REQUIRES … plugin`；`nc_mod.c` include `nc_plugin.h`／`nc_ncd.h` | 分層規則 5／箭頭：sys 只可以依賴 driver／bus／`esp_*`；而家系統層直接 call 共用工具（sw），方向倒轉。**2026-11-29 搬 ncm 入 sys 之後新引入**。 | 兩個做法：(a) 把容器解碼（`nc_ncd`／`nc_meta`，純 C）下沉到 `sys/ncd`，引擎用 ops 表由 `sw/plugin` 開機註冊（依賴反轉）；(b) 正式列為 approved exception（loader 本質上要 call 引擎）並寫入判準。 |
| A2 | 🟡 建議列 approved exception | `sw/plugin` → `driver`／`soc` | `REQUIRES … esp_driver_gpio soc`（`nc_gpio_*` 直接寫 GPIO） | sw 應該經 sys 落 driver，而家跳層直接碰硬體；但呢個係**沙箱白名單 import** 的實作點（每個 call 都要過 validate，多一層只會多 hop／stack） | 列 approved exception；白名單程式碼寫明只准安全腳位 |
| A3 | 🟡 建議列 approved exception | `bus/bus_net` → `sys/nc4` | `REQUIRES nc4`；TCP／UDP／WS link 用 `nc4_bus` 把 bytes 交去 decoder | 箭頭由 sys→bus，反向；但線路要交幀去 decoder 係本質，除非再多一層 callback 登記 | 列 approved exception；只經 `nc4_link_register`／bus API 交 bytes，唔 include nc4 私有 header |
| A4 | ✅ 已核實無問題 | `sys/ncm` → `mod_host.h` | `mod_host.h` 的 include 喺 `#ifdef NC_MOD_HOST_TEST` 裡面（第 13 行開始），device build 唔會見到 | 之前報告誤判為「無條件 include」→ 已更正 | 冇需改 |
| A5 | P3 | 同層互 include（sys 內部：`nc4`→`mem`／`task`，`task_manager`→`config`／`task`／`core`） | 多個 `REQUIRES` | 文件規則 5 寫「同層唔互相 include」，但 sys 係平台層，實際一直咁做。 | 在 component-layout 寫明「sys 內部互相依賴係平台層例外」，免得每次審計再討論。 |

**已批核／合理例外**（文件已有依據）：
- `tasks/render_task` → `drv_i80`／`drv_spi_led`：文件寫明「後端轉接例外」。
- `effects/pixel_effects` → `pixel`（sw）：effects 依賴 sw 契約，正確方向。
- `action/*` → sys／sw：正確方向。

## 3. nce／nct 專項（重點）

| # | 級 | 發現 | 證據 | 建議 |
|---|---|---|---|---|
| B1 | ✅ **已修（2026-11-29）** | `sys/ncm/nc_mod.c` `attach_module()` 而家俾 task 模組一條 loop（`mod`，`period_ms` 由 fps 算，stack 6 KB、core=ncm core、prio 3）；`nc_mod_tick()` 見到 `self_tick` 就跳過，唔會 double tick。 | 真機：`tm: start [plugin_v2_task_lab] … loops=1`、loop `mod@c1/L3`、`status tasks` `loops=1/started=1`（以前 `loops=0`）。量測／降級（strike→bad）只有一份 `slot_tick()`，effect 同 task 共用。 |
| B2 | P2 | OUT region 係**單一緩衝** | `nc_plugin_region_ptr()` 直接回 guest linear memory 指標；consumer 讀、guest 寫，冇 double-buffer | 現時 effect 值流有雙緩衝（`nc_px_nce_publish` memcpy＋flip，見 `nc_px_nce.c`），所以實際安全；但契約要寫明「consumer 必須喺 tick 之間讀完」或提供 copy API。 |
| B3 | P3 | 契約版本並存 | `nc_mod.c` 有 `decl.ver` 分支、WAMR 有 `is_task`／`v2`、工具同時有 `open`／`open_v2`、status 同時有 px／fps | 遷移期設計，但要有「幾時收 v1」的期限，否則兩套契約長期並存。 |
| B4 | ✅ | 效果值流（資料面） | guest OUT region → `ncm_nce_publish` → `nc_px_nce_publish`（雙緩衝＋seq）→ effect task | 符合「只經緩衝」：consumer 只依賴 bytes 格式，唔知模組內部。 |

## 4. firmware 內的測試／示範內容

| 位置 | 內容 | 現時 gate | 判斷 |
|---|---|---|---|
| `components/effects/pixel_effects/` | ~~`breath`、`zone1`~~（**2026-11-29 已移出** → `modules/lab/native_effects_lab/`）；`wave`、`solid`、`ramp` 仍在 | 永遠編入 | `ports/*/data` **冇任何** 引用這 5 個名（用 `"name"` 掃過）；資料面的效果全部係 `effects.json` 的 JSON 效果 → 引擎示範／遺留。**breath／zone1 已移出主線**（`modules/lab/native_effects_lab/`，唔會 build，只作參考）；`wave`／`solid`／`ramp` 待逐支確認。真正的外掛版用 `.nce`（ABI v2），等 px 由 in region 寫的接線完成再放 `modules/effects/`。 |
| `components/action/test_action`（0xF0xx） | 量測指令 | `test_` 前綴 → 只喺 `NC_ENABLE_TESTS` 編 | 已 gate；長遠可搬 `modules/lab`（但要保留 native 量測能力，屬 approved 例外）。 |
| `components/action/test_ncm_action` | ncm 宿主／boot | 同上 | 同上。 |
| `components/bench/effect_bench` | 效果量測 | 只喺 `NC_PROJECT=EffectPerf` 編 | 已 gate，可留。 |
| `ports/*/data/pixel/modes/diag*.json` | 診斷模式 | DATA 平面（裝置資產） | 屬測試資產，建議標 `_test` 或搬去 `modules/lab` 的資產。 |

## 5. 行動計劃（按優先）

1. **B1**：task 模組 runner（attach 一條 loop，fps 節奏）—— 影響「獨立 CPU」理念最深。
2. **A1**：`sys/ncm` → `sw/plugin` 依賴：先決定 (a) 下沉 `nc_ncd`＋ops 反轉，還是 (b) 列 approved exception；再動手。
3. **第 4 節**：`pixel_effects` 5 支示範效果搬去 `modules/`（先 `breath`，用 `.nce` v2；再 `zone1`／`wave`／`solid`／`ramp` 逐支確認）。
4. **A2／A3**：sw→driver、bus→sys 的跳層，逐個評估（可能係 approved exception）。
5. **A4／B3**：測試 shim 收進 `#ifdef`；文件寫明 v1 契約退役期。

## 6. 追加發現（2026-11-29 晚）

| # | 級 | 發現 | 證據 |
|---|---|---|---|
| A6 | **P0** | **release 建置壞咗**：`make.py build`（NC_ENABLE_TESTS=OFF）configure 失敗 `Failed to resolve component 'plugin' required by component 'ncm'`。成因：`sys/ncm` 喺 `components/sys` 之下，IDF 自動掃描 → release 都會加 ncm，但 `plugin`（sw，tests-only）唔存在。 | `artifacts/logs/..._17_26_20.log`；已在 status §7.397 記錄，嘗試 guard 失敗後 revert。 |
