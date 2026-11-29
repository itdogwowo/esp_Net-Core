# 測試模式（runtime）＝掃描池 → 執行；唔係編譯期硬塞

> 用家 2026-11-29：「我大多數是喜歡動態執行的；如果有測試模式標籤，啟動測試模式就讓
> 系統掃描測試分區有什麼行為需要測試，進入那個；掃描池裏邊沒有的東西就不用啟動、不用執行。」

## 1. 原則

| 層 | 責任 |
|---|---|
| **firmware（產品）** | 永遠乾淨：冇測試組件、冇 lab 邏輯（`NC_ENABLE_TESTS=OFF` 連目錄都唔掃） |
| **lab 建置（`--tests`）** | 有 loader／WAMR／lab 組件；**但唔自動跑任何測試行為** |
| **runtime 測試模式** | 一個開關（`System.test_mode`）；**開咗才掃描池、只跑掃到的東西** |

「測試模式」唔等於「編譯期把所有測試都塞進去」—— 編譯期只提供**能力**（loader、
lab 指令）；**要不要跑什麼**由 runtime 掃描決定。

## 2. 池（pool）

| 池 | 路徑 | 內容 |
|---|---|---|
| tasks | `/data/lab/tasks/*.nct` | 測試任務（.nct，ABI v2） |
| effects | `/data/lab/effects/*.nce` | 測試效果（.nce，ABI v2） |
| assets | `/data/lab/data/…` | 測試資產（diag 模式等） |

- 來源：`modules/lab/` 的建置產物；部署去 `/data/lab/`（**唔會**混入 `/data/tasks`
  或 `/data/pixel/effects`，所以正常模式完全唔會見到）。
- 正常模式（`test_mode = false`）：**唔掃 `/data/lab`**，池入面嘅嘢唔會啟動。
- 測試模式（`test_mode = true`）：開機掃 `/data/lab/tasks`＋`/data/lab/effects`；
  掃到嘅模組 **自動 enable**（level 3、affinity 按 manifest 建議、prio 3），
  runtime 表照常；掃唔到 → 唔跑、唔報錯。

## 3. 開關

- 設定：`config/tasks.json` 或 `config/system.json` 的 `System.test_mode`（bool，預設 false）；
  亦可以經 `STATUS_SET`（0x1103）改，**下次開機生效**（掃描係 boot 行為）。
- 掃描結果寫入 `status ncm`（`"pool":1`、`"test_mode":1`），方便確認。

## 4. 為什麼唔用「編譯期 ID」做執行決定

`NC_TEST_IDS`（test-ids.md）解決嘅係**映像大小／污染**（唔想 release 有 bench）；
唔應該再用嚟決定「呢次開機跑邊個測試」。runtime 決策交返測試模式＋池。

## 5. 實作狀態（2026-11-29）

- ✅ 設計（本頁）；firmware 已乾淨（lab 全部在 `modules/lab/`，release 唔掃）。
- ⏳ **未實作**：
  1. `nc_mod_scan_pool(dir)`：掃描＋自動 enable＋標 `pool=1`；
  2. ncm boot 讀 `System.test_mode`（`nc_cfg`），開咗才掃 `/data/lab/…`；
  3. `status ncm` 顯示 `test_mode`／`pool`；
  4. 部署工具：`make.py`／`ncm_build` 把 lab 產物放去 `/data/lab/`。
- 長遠：native 測試（`test_action` 0xF0xx）逐步變 `.nct` 測試模組，最終連 lab
  組件都唔需要（全部掃描池）。
