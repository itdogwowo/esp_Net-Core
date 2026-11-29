# 把「FPS」從系統概念中移除（2026-11-29 用家指示）

> 用家：「固件核心不應該有這東西，他是完全屬於某一個獨立的任務的，甚至不應該存在。
> FPS 只是我方便和你交流時候用的。」→ **核心唔可以有 fps 概念**。
>
> 2026-11-29 補正（用家）：
>   · `tasks/*`（paint／encode／effect）**完全唔需要節拍** —— 只看緩衝，有空間就放。
>   · `render` 例外：需要**非常準確的節拍**，但看的是**系統間隔時間**（µs／DMA），
>     唔係 FPS。
>   · 效果：**一步一步執行**（F = frame；同 S = second 無關）—— 每 tick 前進一格，
>     用 frame 序號，唔用時間、唔用 fps。

## 1. 現況盤點（`grep -rni fps firmware --include=*.c --include=*.h`，113 處）

| 區域 | 處數 | 內容 | 判斷 |
|---|---|---|---|
| `components/tasks/*`（`pixel_*`、`render`） | 47 | 任務 loop 用 fps 計 sleep／節拍 | `paint`／`encode`／`effect`：**完全移除**，只看緩衝（有空間就放／有資料就取）；`render`：改成**系統間隔時間**（`esp_timer` 微秒差／DMA 節點時間），仍然要準，但唔叫 fps |
| `components/sys/*`（ncm、nc4、status） | 26 | manifest fps、`decl.fps`、`slot->fps`、`nc_mod_period_ms()`、status JSON | **移除**：模組節奏交 runtime 表（runner design），核心只認「tick」 |
| `components/sw/pixel/*` | 19 | 效果引擎 `fps`／`fps_x10`／`set_fps`、bench 統計 | **改成時間基準**：效果用 `time_us` 算相位（`phase = f(t)`），唔再用「每幀 +1/fps」；統計改報 `frames`／`frame_us` |
| `components/sw/plugin/*` | 14 | manifest v1 的 `fps`、`NC_NCD_MAX_FPS`、`ERR_FPS`、註解 | v2 已經冇 fps；v1 的欄位只係**wire 遺留** → 解析後丟棄、唔准影響排程，文件標 deprecated |
| `components/action/*` | 7 | status／測試指令回 fps | 移除欄位 |
| `tools/ncm.py`／`ncm_build.py`／`modules/*/build.json` | — | `--fps`、`"fps"` | 移除選項；build.json 的 `fps` 當 legacy 接受但忽略（header 欄位寫 0） |
| 文件／WebMaster | — | 顯示 fps | 改顯示 `period`／`frames`，唔再叫 fps |

## 2. 目標模型

- **核心**：冇 fps。只有「tick」（由 buffer／runner 決定幾時叫）。
- **模組**：v2 契約冇 fps；模組要節奏就自己用 `time_us`（tick 參數）計。
- **效果引擎**：`nc_px_engine_step(frame)` —— **一步一步**（frame 序號）；唔用時間、唔用 fps。
  時間只喺 `render`（輸出節拍）出現，而且係「間隔時間」。
- **任務 loop**：由緩衝事件驅動（ring space、DMA done、pipe 訊號），唔再用 `vTaskDelay(1000/fps)`。
- **容器**：`.ncd` 的 header／manifest v1 仍有一個 fps 欄位（wire 格式），**解析但丟棄**，
  標明 legacy；v2 manifest 已經冇。
- **觀測（唔係系統概念）**：全系統只保留兩個**單調遞增計數器**，用嚟由外面推算 FPS：
  - **效果層**：`eff_frames`（效果產出咗幾多格；每效果＋總計）
  - **渲染層**：`render_frames`（顯示／送出咗幾多格）
  FPS 係「Δcounter / Δt」，由主機／工具自己算（或者用家肉眼對錶），
  **固件唔會存、唔會用、唔會回一個 fps 參數**。
  驗證波動只看呢兩層；其餘層已經做過極端測試，唔應該有波動。

## 3. 執行次序（每步都要 build＋host 測試）

1. **B：sys/ncm + plugin 契約** —— `nc_mod_decl_t.fps`、`slot->fps`、`nc_mod_period_ms()`、
   status JSON、載入 log；module loop period 改固定 tick（runner design 的 runtime 表）。
2. **F：tools + modules** —— `ncm.py --fps` 移除、`ncm_build` 忽略 `fps`、header 寫 0；
   `modules/*/build.json` 的 fps 當 legacy。
3. **E：action／status** —— 移除 fps 欄位（主機／WebMaster 跟住改）。
4. **D：sw/pixel 引擎** —— `fps` → `step(now_us)`；effects／show 的呼叫點同步。
5. **C：tasks** —— pixel 任務改 buffer 事件驅動；render 的 DMA done 已經係事件。
6. 文件全面清一次（`grep -rn fps docs`），只保留歷史記錄（status／evolution）。
7. 加一條 CI／host 閘：`grep -rn "fps" firmware/components --include=*.c --include=*.h`
   只准白名單（bench 統計／legacy 解析）出現。

## 4. 風險

- 效果畫面會變：由「每幀 +1/fps」變成「按真實時間」→ golden（pxEngine_test）要重影，
  而且要肉眼確認（用家之前要求視覺驗收）。
- 任務節奏改事件驅動：paint／encode 的 CPU 佔用曲線會變，要重量 `status` 的 frames／frame_us。
- 容器 header 的 fps 欄位唔可以即刻刪（wire 相容），只能標 legacy＋寫 0。

## 5. 用家補正（2026-11-29 晚）—— 緩衝驅動、無 period、全域 frame 序號

1. **唔係固定 tick**：模組自己申請的緩衝**填滿就停**、被消費就返嚟繼續排隊。
   → module loop **唔用 `period_ms`**（= 0，自己阻塞）；loop 內容係
   `等緩衝有空間 → 生產一格 → 通知消費者`，即 module-buffer-interface 的生產者模型。
   （現時 `.period_ms = MOD_DEFAULT_PERIOD_MS` 只係臨時；要換成 buffer 等待。）
2. **`period_ms` 未必需要**：task 模組 loop 唔應該有節奏參數；排程由緩衝狀態決定。
3. **frame 序號係全域值**：所有層（效果／render／計數器）都讀；**只有一個 writer
   —— 效果引擎**每步 +1。其他層只讀，唔可以自己推進。
   → `nc_px_engine_frame_seq()`（read-only）＋引擎內部 `step()` 時 +1；
   `eff_frames` 就係「引擎推進了幾多步」，`render_frames` 係「硬件真的送出了幾多幀」。

## 6. 餘下的根：`CONFIG_NETCORE_PIXEL_FPS`

`grep -rn CONFIG_NETCORE_PIXEL_FPS firmware` → 只剩兩個用家：

| 檔案 | 行 | 用途 | 要改成 |
|---|---|---|---|
| `tasks/pixel_effect_task/nc_px_effect_task.c` | 342–343 | `period = pdMS_TO_TICKS(1000/fps)`，loop 尾 `vTaskDelayUntil` | **等消費者拿走上一格**（double-buffer 的 slot 被讀完）才生產下一格；冇 fps、冇 delay |
| `tasks/render_task/nc_render_task.c` | 113 | `.fps = CONFIG_NETCORE_PIXEL_FPS` → 計 `period_us` | **系統間隔時間**：由 DMA/timer 的實際完成時間決定下一拍的 deadline（唔再由 fps 換算） |

呢兩個係 pixel 管線的**行為核心**，改動會影響畫面／CPU 曲線（要重影 golden＋肉眼驗收），
所以留到最後一步，而且要連埋：
- effect task 的 slot 消費訊號（paint task 讀完 → give semaphore）；
- render 的 period 由 `esp_timer` 的 interval 統計（`s_px.st.frame_us`／DMA done）推導，
  而唔係 `1000000 / fps`。

## 7. 收尾：`grep fps` 白名單（2026-11-29）

firmware 內剩下的 `fps`（非註解）只准呢幾類：

| 位置 | 為何留 | 類別 |
|---|---|---|
| `nc_ncd.h/.c`：`fps` 欄位、`NC_NCD_MAX_FPS`、`ERR_FPS`、`out->fps` | manifest **v1 wire 格式**（舊模組解析用；v2 冇）。解析後丟棄，唔影響排程 | legacy 相容 |
| `nc_px_engine_*`：`set_fps`／`cfg.fps` | 效果引擎的**相位步進**（「F = frame」）；下一步改成純 frame 步進、刪 `set_fps` | 待辦（④b） |
| `nc_pixel_bench.c`：`fps10`／`max_fps_x10` | bench 一次性量測（觀測值，唔係系統概念） | 觀測 |

`CONFIG_NETCORE_PIXEL_FPS` 已經冇 C 用家（Kconfig 定義可留，等下一次 sdkconfig 清理）。

## 8. v1 wire 退役（A3）—— 待用家定日期

- 現況：v1 manifest／payload 仍然可載入（相容期）；loader 第一次見到 v1 會 log 一次
  「v1 manifest 已棄用」。
- 建議退役日：**2026-12-31**（或下一個 major 版本）。
- 退役清單（到時一次過做）：
  1. `nc_ncd` v1 解析、`NC_NCD_MAX_FPS`、`NC_NCD_ERR_FPS` 刪除；
  2. `nc_mod.c` 的 `decl.ver` 分支、header `fps` 欄位標記移除；
  3. `nc_plugin_open`（v1）與 WAMR 舊 export 分支刪除；
  4. `ncm.py` 的 `--abi 1` 預設改 2、`ncm_build` 預設 `"abi": 2`；
  5. gate 收緊：`fps` 只准 bench 觀測。
