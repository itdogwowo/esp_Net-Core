# 計劃（修訂版）：吸收「節點發現／廣播回覆避撞」一批指令（搜尋掃描＋抖動＋重試）— 2026-12-01

> 狀態：**草案 v2，等用家審批**（未開始改 code）
> v2 修正：用家指出「應該有重試邏輯：回覆 retry、裏面有隨機、有超時時間」→ 已按舊項目
> `mp_Net-Core` 真機驗證過嘅設計重寫 §3（唔再用 TDMA 做 default）。

---

## 0. 審計：冇偷加任何新指令（證據）

```text
git status -sb    → 只有 docs/00_pm/status.md（§7.529 驗收記錄）＋新計劃文件
git log origin/main..HEAD --oneline
  44bdd21 feat(lab): accept3.py＋runbook           ← 工具／文件
  83e80f5 fix(nc4): 轉寄 staging 兩段式生命週期     ← 生命週期／txrun
  dbb09cc feat(nc4): 轉寄 staging PSRAM TX queue   ← 同上
  82db930 docs(status): §7.525                     ← 純文件
git diff origin/main..HEAD -- firmware | grep '#define NC4_CMD'  → 無輸出
```

**現有已實作**（節錄）：sys `0x1005/0x1006/0x100F/0x1016`；status `0x1101/0x1102/0x1105/0x1106`；
file/ota `0x1103/0x20xx/0x22xx`；pixel `0x3101–0x3106`；lab `0xF001–0xF036`。
**未實作**：`0x1001/0x1002/0x100D/0x100E`——今次只會吸收呢批（＋可選 0x14xx，Phase C）。

---

## 1. 問題：FF 廣播回覆會撞

- 現有 `nc4_reply_addr()` = `decoder->master_cid`（未設定 = `0xFFFF`）→ 多節點一齊用 FF 回 → 撞。
- 舊項目踩過嘅坑：為咗回 `0x100E` 而暫改 `master_cid` → **掃描 = 認主**（無聲搶奪）。
  教訓：**身分 ≠ 方向；回覆位址只作用於單封**（`_reply(..., addr=reply_cid)`）。
- 舊項目另一個坑：週期公告會 N 台同時回 → 風暴；所以公告係**單向、不回**。

---

## 2. 要吸收嘅一批指令（來源：mp_Net-Core，2026-10 真機定案）

| CMD | 名 | 方向 | Payload（建議） | 回覆 |
|---|---|---|---|---|
| `0x1002` | SLAVE_ANNOUNCE | 節點 → 廣播 | `ver u8, cid u16, mac[6], role u8, fw u32, app u32` | **不回**（單向公告） |
| `0x100D` | IDENTIFY_REQ | 主控 → 廣播 | `reply_cid u16, timeout_ms u16, force u8`（可加 `ver`） | **不回**（觸發節點回 0x100E） |
| `0x100E` | IDENTIFY_RSP | 節點 → **reply_cid** | `ver u8, cid u16, mac[6], role u8, up_s u32, fw u32, app u32` | — |
| `0x1016` | SET_MASTER | 主控 → 單播 | `master_cid u16` | ✅ 已實作，保留（無 ACK，靠 0x1101 回查） |

舊項目 `0x100D` 的兩種模式（**要照抄**）：

| `reply_cid` | 模式 | 行為 |
|---|---|---|
| 具體 cid | 定向點名 | **每次都回**（單播，不吵其他人） |
| `0xFFFF` | 廣播回覆 | 對**同一個問的人**只回第一次；狀態鍵 = **問者 MAC**（唔係 bool），保留最近 4 個；**冇時間窗**（本次開機有效） |
| `0xFFFF` + `force=1` | 強制 | 忽略「回過」紀錄，重新自我介紹 |

> ★ 關鍵：節流狀態鍵係「**對誰回過**」，唔係「有冇回過」——否則第二台遲開機嘅主控永遠收唔到。

---

## 3. 避撞：隨機抖動＋重試＋超時（照舊項目真機設計）

### 3.1 舊項目已驗證的事實（引用）

| 項目 | 實測 |
|---|---|
| 抖動窗口 `timeout_ms=500` | 回覆延遲 `132 79 462 358 219 264 350 169 159 312 429 257 ms`，**12/12 不重複** |
| 隨機源 | `urandom`（唔可以用開機時鐘做隨機源；同時上電會聚埋） |
| 非阻塞 | handler 只排程（deferred send，depth 1）；連發 5 次 `timeout_ms=0` → 5/5 收到 |
| 回覆位址 | 12/12 回覆幀 `addr == reply_cid`，**冇改** master_cid |
| `0x1016` | 冇 ACK，實測送 5 次掉 1 次 → 正確用法「送→0x1101 查→未到再送」 |
| 舊定案 | 掃描**一輪收集**，撞失嘅節點靠人手再按（Q2 定案）；但 probe 用「send→query→retry」 |

### 3.2 本計劃設計（抖動 + 重試 + 超時）

**節點端（回覆 0x100E）——預設跟舊項目**
```text
收到 IDENTIFY_REQ：
  if reply_cid == 0xFFFF：若同一問者 MAC 已回過 → 除非 force=1，否則不回
  timeout_ms == 0 → 立即回（舊客戶端兼容）
  timeout_ms > 0  → 排程 k 次回覆（非阻塞，deferred slot）：
                    每次 delay_i = urandom() % (timeout_ms + 1)   // 窗內隨機
                    到期用 reply_cid 單播回 0x100E（k 次內容相同，master 去重）
                    全部重試必須喺同一個 timeout_ms 窗內完成；超時就放棄
```
- `k`（回覆重試次數）預設 **1（照舊項目：單次回覆、漏的靠主控再掃）**；可用 `NC4_DISC_RETRY_K` 調大做統計補償。
- 每次重試獨立抽隨機延遲（唔係固定間隔）→ 兩次都撞嘅概率 ≈ p²。
- **非阻塞**：handler 立即返回；延後發射喺解碼鏈／link 出口排程，唔用 `delay()`/`sleep`。

**主控端（掃描重試）**
```text
一輪掃描：
  廣播 IDENTIFY_REQ{reply_cid=自己, timeout_ms=T, force=round0?1:0}
  等 T + margin（收集 0x100E，按 cid 去重）
  如果本輪冇新增 cid（或仍未收齊）→ 最多重掃 R 輪
  每輪之間隨機退避 backoff ∈ [base, base+rand]（避免兩台 master 同步再撞）
  總 deadline 到 → 停（例如 3 秒）；回報已收集清單
```
- `R` 預設 **1（照舊項目：一輪收集，漏的節點由使用者再掃）**；工具 `--rounds` 可調大做壓力測試。
- 舊項目 probe 另有「送→`0x1101` 查→未到再送」的 master 重試；本工具保留 `--rounds` 做手動重掃。

### 3.3 廣播政策（FF 只有 0x100D 會產生回覆）

`nc_action_t` 加 `flags`（中央化）：

| flag | 行為 | 例子 |
|---|---|---|
| `NC_ACT_BCAST_DROP` | 廣播幀：唔執行、唔回（查詢類預設） | `0x1101 STATUS_GET`、`0x3103 MODE_GET`、`0x1105 ROUTE_GET` |
| `NC_ACT_BCAST_EXEC_SILENT` | 執行、唔回 | `0x3105 MODE_SET`、`0x3106 MODE_STOP`、`0x1002` |
| `NC_ACT_BCAST_REPLY_TARGET` | 執行、以 payload `reply_cid` 單播回；**唯一可以喺 FF 產生回覆嘅 class** | `0x100D` |

> 轉寄（`parser_forward`）仍然先行 —— 轉寄目標唔一定是自己。

### 3.4 實作位置（唔加 task、唔用 timer）

- 喺 `nc4` 層加 **deferred reply**：每條 link 一個小 ring（depth 4）：
  `{deadline_ms, len, frame[]}`；由該 link 所屬解碼迴圈每輪檢查到期就 `nc4_link_send`。
- 捕獲「回覆用邊條 link 出去」＝收到請求嗰條 link（同舊項目捕獲 source 一樣）。
- 唔用 `esp_timer`／新 task：符合「安排階段之後才建 task、runtime 唔亂開」原則。
- host build 用可注入嘅 fake clock／random 做測試。

### 3.5 ESP-NOW 特別處理

- 現有 lab link 已有 hello（每 1.5 s `'L','A'+cid`）學 **MAC↔cid peer 表**；
  `now_link_send(addr)`：有 peer 就 unicast（有 ACK/retry）、冇就 broadcast。
- `0x100E` 目的地係 `reply_cid` → 查 peer 表 unicast；未學到 peer 先 broadcast（靠抖動＋重試避撞）。
- 建議 hello 升級／並存 `0x1002`：節點開機廣播一次（可 2–3 次），peer 表加 TTL。

---

## 4. 改動清單

**firmware**
1. `components/sys/nc4/include/nc_action.h`＋`nc_action.c`：`nc_action_t.flags`＋查詢 API。
2. `components/sys/nc4/nc4.c`：
   - `parser_dispatch` 按 flag 決定 drop／execute-silent／正常。
   - `nc4_reply_to(ctx, addr, …)`；`reply_json` 加 `_to` 變體；**禁止**改 master_cid。
   - per-link deferred reply ring（depth 4）＋到期發射（由解碼迴圈 drain）。
3. `main/main.c`（core action 表）：
   - `on_slave_announce`（0x1002，EXEC_SILENT）、`on_identify_req`（0x100D，REPLY_TARGET）。
   - 現有查詢 handler 標 DROP；MODE_SET／STOP 標 EXEC_SILENT。
   - 開機公告：B10 尾／`nc_task_boot()` 後用 `nc4_link_send` 送 1–3 次 0x1002（唔開 task）。
   - 隨機源：`esp_random()`（host 用 stub）；禁止用開機 tick。
4. `modules/lab/components/test_action/nc_test_action.c`（ESP-NOW lab）：
   - peer 表 cid→MAC 查詢 API 畀 core 用；hello 加 TTL；STATUS 顯示 peers。
5. host 測試：flags 行為、deferred ring（到期/覆蓋/非阻塞）、jitter 分佈、reply_to 位址、
   0x100E 解析、FF 節流鍵（問者 MAC）＋force。

**tools**
6. 新 `tools/nc4_identify.py`：搜尋掃描（廣播＋抖動＋重試），表格輸出（cid／mac／role／fw／app／up）；
   `--rounds R --timeout-ms T --retry-backoff` 可調；JSON 輸出。
7. `owlab.py scan`、`accept3.py identify` 改用 0x100D 搜尋掃描（保留 `--addr` unicast 舊模式對照）。

**docs**
8. `docs/01_protocol/commands.md`：補 0x1002／0x100D／0x100E＋廣播政策表。
9. 新 `docs/03_notes/node-discovery.md`：吸收舊項目全部教訓（身分≠方向、FF 撞線、
   抖動＋重試＋超時、FF 節流鍵、0x1016 無 ACK）。
10. `status.md` §7.530 記錄；runbook 更新。

---

## 5. 測試計劃

**host（CI）**
- flag：DROP 唔 call handler；EXEC_SILENT call 但零回覆；REPLY_TARGET 用 payload addr 回。
- deferred reply：到期先送；深度 4 覆蓋行為；handler 0 阻塞（量時間）。
- jitter：`[0,T]`、多次取樣不重複（仿舊 §12.1）；`timeout_ms=0` 立即送。
- FF 節流：同一問者第二次不回；`force=1` 回；換問者 MAC 要回。
- `nc4_reply_addr` 不變；`nc4_reply_to` 只影響單封。

**真機（三機 ESP-NOW＋兩機單線）**
1. 搜尋掃描 3 台（事先唔講 cid）→ 10/10 次收齊；平均耗時。
2. 三台同時掃：記錄碰撞／重試次數；k=1 vs k=2 vs k=3 對比。
3. 廣播政策：broadcast `MODE_SET` 三台轉 mode、零回覆；broadcast `STATUS_GET` 零回覆。
4. 掃描後 master_cid 不變；SET_MASTER 只改指定節點。
5. 轉寄兩跳（master→bridge→slave）搜尋掃描 3/3。
6. 回歸：現有 unicast 指令、ota、file、owlab 全部照舊。

---

## 6. 分階段

| Phase | 內容 |
|---|---|
| **A** | flags＋`nc4_reply_to`＋deferred ring；0x1002／0x100D／0x100E（抖動＋k 重試）；master 重掃；tools identify；host 測試 |
| **B** | 真機三機／兩跳／同 cid 驗證；工具切換；k 與 R 參數調優 |
| **C**（可選） | 吸收 `0x1403–0x1408` 提速：**預設跟舊項目**——bus_type=7（UART）、bus_id=0（UART list index）、target=921600、timeout_ms=3000、默認 baud **115200** |

---

## 7. 風險／取捨

- 抖動＋重試係**統計保證**（舊項目 L1）：唔會 100% 冇碰撞；靠重試＋master 重掃收斂。
- k 次重試 → master 會收重複 0x100E（要靠 cid 去重）。
- 查詢類廣播改 DROP → 舊工具要同步改（文件標明：查詢用 unicast 或 0x100D）。
- 所有節點 firmware 要同版本；舊 firmware 唔識 0x100D → 過渡期用 unicast。
- `timeout_ms` 太大會拖慢掃描；太細又攤唔開——由 tools `--timeout-ms` 調，預設 500（照舊項目）。

---

## 8. 要你決定（回覆就開工）

1. **廣播政策**：查詢類（STATUS_GET／MODE_GET…）收到 FF →「drop」定「執行唔回」？
   （我建議：查詢 drop；action 執行唔回。）
2. **節點回覆重試 k**：1（照舊項目）／2（建議）／3？
3. **master 重掃**：R 輪＋隨機退避＋總 deadline（建議 R=3、deadline 3 s）——OK？
4. **payload 兼容**：0x100D／0x100E 要唔要跟舊項目欄位名／順序（舊項目係 MicroPython schema codec）？
   我建議：欄位名照舊、加 `ver`，二進位 layout 由我哋自己定（唔追求 bit 級兼容）。
5. **開機公告**：一次、三次、定收到 0x100D 才回？（舊項目：開機一次、週期公告已關。）
6. **Phase C 提速** 要唔要今次一齊排？
