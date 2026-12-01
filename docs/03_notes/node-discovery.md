# 節點發現（搜尋掃描）：0x1002／0x100D／0x100E

> **用途**：唔知邊塊板喺線／空中、唔知 cid，一次過搵晒出嚟。
> **狀態**：✅ 2026-12-01 實作（Phase A）；設計吸收 `mp_Net-Core` 2026-10 真機定案。
> **相關**：`docs/01_protocol/commands.md` §廣播政策、`tools/nc4_identify.py`、
> `docs/03_notes/link-ownership.md`（回覆路徑）、`dist` 對應 commit `83e80f5` 之後。

---

## 0. 一句話

```
主控：廣播 0x100D「你係誰？」（reply_cid = 我，timeout_ms = 抖動窗）
節點：各自抽隨機時刻，單播 0x100E 回「我係 0x0011，MAC …」
主控：按 cid 去重；一輪冇新增就停
```

---

## 1. 為什麼要抖動＋重試

廣播點名會令**射程內所有節點同一瞬間回話**：
- 單線（半雙工）：多個 UART TX 同時拉線 → 碰撞，整批掉；
- ESP-NOW：多個發射同時 → 空中碰撞，整批掉。

所以：
1. **抖動**：`timeout_ms` 視窗內各自抽隨機延遲 `[0, timeout_ms]`，把「同時」攤成「序列」。
2. **重試**：預設 **k=1（照舊項目）**：單次回覆。需要時可調 `NC4_DISC_RETRY_K` 做統計補償。
3. **超時**：k 次重試全部喺同一個 `timeout_ms` 窗內完成；超時就放棄，等下一次掃描。
4. **主控重掃**：預設 **1 輪（照舊項目：漏的節點由使用者再按一次掃描）**；
   `--rounds N` 可做自動重掃壓力測試。

舊項目真機數據（`mp_Net-Core/todo/05_node_pairing.md` §12.1，窗 500 ms）：
`132 79 462 358 219 264 350 169 159 312 429 257 ms`，**12/12 不重複**；
連發 5 次（`timeout_ms=0`）→ 5/5 收到，證明 handler 只排程、不阻塞。

---

## 2. 三條指令

| CMD | 名 | 方向 | payload | 回覆 |
|---|---|---|---|---|
| `0x1002` | SLAVE_ANNOUNCE | 節點 → 廣播 | `ver u8, cid u16, role u8, mac[6], fw u32, app u32`（18 B） | 唔回 |
| `0x100D` | IDENTIFY_REQ | 主控 → 廣播 | `ver u8, reply_cid u16, timeout_ms u16, force u8`（6 B） | 唔回（觸發 0x100E） |
| `0x100E` | IDENTIFY_RSP | 節點 → reply_cid | `ver u8, cid u16, role u8, mac[6], fw u32, app u32, up_s u32, caps u32`（26 B） | — |

`role`：0=unknown、1=master、2=slave。
`caps`：bit0 uart、bit1 espnow、bit2 pixel、bit3 file、bit4 ota。
`fw` = FNV-1a(版本字串)；`app` = ELF sha256 頭 4 bytes（big-endian，同 `status sys` 的 `app` 一致）。

### 0x100D 兩種模式（照舊項目）

| `reply_cid` | 模式 | 行為 |
|---|---|---|
| 具體 cid | 定向點名 | **每次都回**（單播，只吵問的人） |
| `0xFFFF` | 廣播回覆 | 對**同一問者 MAC** 只回第一次（保留最近 4 個、冇時間窗、`force=1` 重發） |

> ★ 節流鍵要係「對邊個回過」；用 bool 會令後開機嘅主控永遠收唔到。

---

## 3. 廣播政策（FF 預設唔回應）

| 政策 | 誰 | 行為 |
|---|---|---|
| DROP（預設） | 所有查詢類、file/ota/lab | 廣播：唔執行、唔回 |
| EXEC_SILENT | `0x3105 MODE_SET`、`0x3106 MODE_STOP`、`0x1002` | 廣播：執行、回覆丟棄 |
| REPLY | **只有 `0x100D`** | 執行；handler 用 `reply_cid` 單播回 |

原因：FF 一問多答一定撞；而且舊項目教訓——**回覆位址唔可以污染 `master_cid`**
（否則「掃描 = 認主」，第二台主控按掃描就搶走所有節點）。

---

## 4. 實作位置

| 位置 | 內容 |
|---|---|
| `firmware/.../nc4/include/nc4_discovery.h`＋`nc4_discovery.c` | payload 編解碼＋抖動延遲（純邏輯、host 可測） |
| `firmware/.../nc4/include/nc4_defer.h`＋`nc4_defer.c` | 延後發射 ring（depth 8、per-core、非阻塞） |
| `firmware/.../nc4/nc4.c` | `parser_dispatch`：FF 政策（DROP／EXEC_SILENT／REPLY）；`nc4_bcast_dropped()` |
| `firmware/.../nc4/nc4_bus.c` | 解碼迴圈每輪 `nc4_defer_poll(core)`；有 pending 時縮短等待 |
| `firmware/main/main.c` | `on_identify_req`／`on_slave_announce`／開機公告；廣播例外表 |
| `tools/nc4_identify.py` | 搜尋掃描工具（表格／JSON、延遲、重複統計） |
| `tools/hosttest/identify_test/` | host 測試 59 項（編解碼、抖動、defer ring） |

**生命週期**：唔開新 task／timer；deferred 只係 memory ring，由 decode 迴圈送。
（符合「安排階段唔建 runtime task」規則。）

---

## 5. 真機驗證

| 項目 | 結果 |
|---|---|
| host | `identify_test` 59/59 PASS；`run_all.sh` 全通過 |
| 單板自掃（master 0x0001） | 定向搜尋掃描 1/1、重複 0（k=1）；FF 模式第一次回、第二次節流、`--force` 再回 ✅ |
| FF 政策 | broadcast `STATUS_GET` → **零回覆**；unicast 照舊 ✅ |
| 三機（ESP-NOW） | 待 Phase B 真機（需要三塊板同時上電） |

---

## 6. 已知限制

- 抖動＋重試係**統計保證**，唔會 100% 冇碰撞；靠重試＋主控重掃收斂。
- FF 節流目前以「來源 link」代替「問者 MAC」（core 未見 MAC）；定向點名不受影響。
- 舊 firmware 節點唔識 0x100D（回 DROP）→ 過渡期用 unicast。
- 抖動精度 = FreeRTOS tick（10 ms）；`timeout_ms` 建議 ≥100。
