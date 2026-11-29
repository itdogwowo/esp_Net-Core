# 測試／實驗的「池」＝**建置時**決定；固件唔分辨測試定正式，只跑池入面嘅嘢

> 用家 2026-11-29 修正：呢件事係**建立固件時候嘅行為**。任務已經放咗入附件
> （映像／模組池）之中；**附件唔需要分辨邊個係測試、邊個係正式運行** —— 因為
> 它**已經喺池裏面見到**呢啲東西，照跑就得。

## 1. 原則

| 層 | 責任 |
|---|---|
| **建置（make.py／project profile）** | 決定**邊個池**入映像／附件：production 只放產品；lab 放 `modules/lab/` |
| **固件（runtime）** | **唔分辨**測試／正式；掃描池（附件）→ 見到就開始／冇就唔開始 |
| **池（附件）** | source of truth：有咩喺池，就係今次呢個映像會跑嘅嘢 |

即係：**測試模式唔係 runtime 開關，係建置 profile**。同一個 loader、同一段掃描邏輯；
分別只在「附件入面有咩」。

## 2. 池

| 池 | 內容 | 邊個 build 放 |
|---|---|---|
| 產品池 | 正式任務／效果（firmware components） | production／release |
| lab 池 | `modules/lab/components/*`（test_action、test_ncm_action、effect_bench…） | `--tests`／lab profile |
| lab 資產 | `modules/lab/data/`（diag 模式等） | lab 部署（`/data/lab/…`） |

- 固件啟動：掃描附件／池 → 有 CMakeLists 的組件已編入、模組已部署 → **照跑**。
- **冇「test_mode」旗標**：唔需要 runtime 分辨；池入面冇嘅嘢自然唔會啟動。
- `NC_ENABLE_TESTS`／`NC_TEST_IDS` 只係**建置期**選擇（映像大小／污染），
  唔係 runtime 行為決策。

## 3. 部署（模組池）

- lab 建置嘅 `.nct`／`.nce` 放去 `/data/lab/tasks`、`/data/lab/effects`
  （**唔會**混入正式 `/data/tasks`、`/data/pixel/effects`）。
- loader 照平常掃描；見到就開、見唔到就乜都唔做——唔需要「呢個係測試」嘅標籤。

## 4. 現況

- ✅ firmware 已乾淨（lab 全部住 `modules/lab/`；release 完全唔掃）。
- ✅ 建置 profile：`--tests` 收 `modules/lab/components`；production 唔收。
- ⏳ 未做：**把 lab 池打包／部署去 `/data/lab/`** 嘅工具步驟（現時要手動上傳）；
  loader 對 `/data/lab` 的掃描（如果 pool 要由 loader 掃，而唔係編入映像）。
