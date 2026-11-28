# FILE_SCAN（0x200B）：增量掃描設計

> 2026-11-29。這份記「為什麼重建索引要分批、而唔係一次掃完」。

## 1. 為什麼要改

以前 `FILE_SCAN` 喺 decode0 handler 內**一次過**做：
遞歸掃目錄 → 逐檔 PSA SHA-256 → 砌 cJSON 樹 → 寫 `/manifest.json`。

真機（S3 SuperMini、`/data` 27 個檔、138 KB）量到：

| 指標 | 數值 |
|---|---|
| 時間 | **2.1 s**（全程 block decode） |
| 棧峰值 | **~3,084 B**（decode 棧當時只有 3,072 B → 爆棧、rst=4、重啟） |
| heap | 成棵 cJSON 樹（27 節點；200 檔就更大） |

三個上限都隨檔案數／大小線性變差，所以「加大棧」只係買時間，唔係解法。

## 2. 現在的做法（分批，同一條 decode 任務）

- `FILE_SCAN` 只「開始」：配置狀態（**PSRAM**，~2.8 KB：7 個 DIR*、路徑堆疊）＋
  開 `/manifest.json.tmp`，寫入 `{`。
- decode loop 每個 iteration 叫一次 `nc_file_scan_tick()`（`nc4_bus_set_tick_hook`）：
  每輪**最多處理一個檔**（或幾個目錄項），做完即刻返回 → 指令照收。
- 邊行邊寫 JSON（**唔砌 cJSON 樹**）；完成先 `rename(tmp → manifest.json)` →
  舊 manifest 一直有效（atomic；UI 唔會讀到半截）。
- 失敗（寫唔入／opendir 失敗）→ 刪 tmp、保留舊檔、log 寫失敗。
- 兩個 decode 都可能 tick：`s_scan_mtx`（try-lock）＋ `lock_try()`（唔等）保證唔會
  block decode；FAT 操作照舊由 VFS 鎖保護。

### 實測（同一塊板、27 個檔）

```
FILE_SCAN 完成：27 個檔，manifest 已寫入（tick=44、busy=1913 ms、max=145 ms）
wall 2.76 s；decode0 hwm 2,468 B（棧 5,120）→ 峰值 ~2,652 B
manifest 同舊版逐個 hash 一樣（27/27）
掃描期間 status 查詢仍然答（~0.2 s）
```

## 3. 成本喺邊（重要）

總資料只有 138 KB，但 `busy` 有 1.9 s → **每檔 ~43 ms**，唔係 I/O 吞吐，係
**每檔固定開銷**：VFS `fopen/fread/fclose` ＋ PSA hash setup/teardown（`stat` 兩次）。
所以「加大 chunk」只影響總時間，唔會降低單檔成本。

## 4. 下一步（未做，等定案）

| 方案 | 效果 | 代價 |
|---|---|---|
| **A. Hash 重用**：manifest 每筆加 `mt`（FAT mtime）＋ size；rescan 時 stat 一樣就重用舊 hash | rescan 由 ~2.8 s 降到 ~0.1 s（只 stat）；第一次／改過的檔才 hash | manifest 格式加欄位（舊 UI 會忽略未知鍵）；mtime 精度 2 s |
| **B. 位元組級分片 hash**：每個 tick 只 hash 8 KB（記住 FILE*／offset／PSA op） | 單 tick 延遲由 145 ms 降到 <10 ms | 狀態多一個 FILE*／PSA op；實作較複雜 |
| **C. 平價 hash 路徑**：一次 PSA setup 重用／改用 esp_sha | 每檔省幾 ms | 要驗 SHA 正確性 |

建議次序：**A → C → B**（A 的收益最大，而且唔改掃描流程；B 只在「單檔很大」時才需要）。

## 5. 限制

- manifest 上限 200 檔、目錄深度 6（`MANIFEST_MAX_FILES`／`MANIFEST_MAX_DEPTH`）。
- 掃描期間舊 manifest 仍然有效；UI 會同以前一樣 poll 到換檔為止。
- 大檔（例如 1 MB `.nce`）單 tick 仍然會 hash 完整個檔（~50–150 ms）——要更平滑就做 B。
