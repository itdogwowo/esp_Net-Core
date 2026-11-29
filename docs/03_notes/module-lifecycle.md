# 模組生命週期與自我描述（2026-11-29 用家定案）

> 用家：模組除了「最開頭申請東西」要外部幫手，之後**內部怎樣運行由它自己決定**；
> 外面最多只係叫它停／關閉／調換核心，唔干涉內部執行。
> 狀態：**啟動 → 運行 → 停止 → 關閉**。

## 1. 四個狀態（外部只可以喺呢四個之間轉）

```
DECLARED ──start──► STARTED ──run──► RUNNING ──stop──► STOPPED ──close──► CLOSED
   ▲                    │                                   │
   └──── 重新 start ─────┘                                   └── 可再 start（若 close 未行）
```

| 狀態 | 外部做什麼 | 模組做什麼 |
|---|---|---|
| **啟動（STARTED）** | 由啟動器（launcher）決定核心、stack、優先權；交 runtime 表 | guest `nc_init()` 回 0 |
| **運行（RUNNING）** | **唔干涉**；最多讀它的 out region | 自己的節奏（tick 由啟動器叫，但幾時做幾多由它自己決定） |
| **停止（STOPPED）** | 唔再叫 tick；保留資源 | 保留狀態（可再 run） |
| **關閉（CLOSED）** | 釋放 arena／stack／handle | `nc_close()`（可選 export） |

## 2. 模組自我描述（除了 buffers，仲要講 stack）

- **buffers**：v2 region 表（`nc_declare` → host bind），已有。
  - **OUT region 係單一緩衝**：consumer（host）只可以喺「guest 下一次 tick 之前」讀完；
    host 側（`nc_px_nce_publish`）已有 double-buffer＋flip，所以值流安全。
    如果將來 consumer 要直接讀 region，必須加 copy API 或 double-buffer 契約。
- **stack**：模組應該可以自己講要幾多（guest 遞歸深度／wasm 呼叫棧）。
  做法：v2 manifest 加 `stack` 欄位（u32，0 = 用預設 6 KB），launcher 照它開 task。
- **核心偏好（可選）**：v2 manifest 的 `core` 只有三個合法值：
  **-2 = 唔講、0 = 建議 core0、1 = 建議 core1**（冇「-1 不限」—— 系統唔接受兩個核）。
  只係「要求」；掃描時寫入 tasks.json 的 `affinity`（0→[1,0]、1→[0,1]、-2→[0,0]），
  用家改 level／affinity 有最終決定權。
- **FreeRTOS 優先權**：tasks.json 每個模組都寫 `"prio"`（預設 3），用家可改；
  **合法範圍 1..NC_CFG_TASK_PRIO_MAX（= 1..6）** —— 呢個係「租戶頻帶」，
  永遠低過 `NC_PRIO_PRODUCER`（7）、`NC_PRIO_DECODE`（8）同 system 任務，
  避免模組同底層撞。權威定義：`nc_cfg_types.h`（`NC_CFG_TASK_PRIO_MAX 6`，
  同 `nc_task.c` 的 `_Static_assert` 釘死）。模組 manifest 不再帶 prio。
- **period／fps：唔再存在**。之前 `period_ms = 10` 係我硬加嘅 host 節奏；
  應該由模組自己決定（例如 tick 入面自己計 time_us，或者 buffer 滿就早退）。

## 3. 啟動器（launcher）

- **註冊**：boot 掃描 → 解 `.nct`／`.nce` → 開插件（declare→bind→init）→ 寫 runtime 表
  （ops、handle、stack、core 偏好、狀態）。
- **啟動**：喺「註冊的同一個地方」按 runtime 表 start（同 nc4 `link_register` 一樣：
  邊度註冊、邊度啟動）；核心由啟動器設定，**唔係插件自己**。
- 外部 API 只有四個：`start`／`run`（叫 tick）／`stop`／`close`；冇「set period」。
- 若果啟動器需要，可以照 nc4 decode 模式做**一條中央 runner**；但佢只負責
  「按 runtime 表叫 tick」，唔改變模組內部行為。

## 4. 退役進度（2026-11-29）

| 項目 | 狀態 |
|---|---|
| v1 manifest（40 B） | ✅ 已退役：loader 直接拒絕（`ERR_NOT_SUPPORTED`） |
| v2 manifest（32 B） | ✅ 使用中（stack/core） |
| **no-manifest 容器** | ⏳ **未退役**：loader 仍然接受（測試 `pluginTask`／`pluginEffect` 未遷移 v2，改動會令測試失敗；已加 TODO） |
| 舊 payload（task_tick／nce_render） | 跟 no-manifest 一併處理 |

## 4b. v1 manifest 退役（用家：直接掉棄）

- 冇真實案例；v1 manifest（40 B，含 core/layer/prio/fps/px/stack/budget/cmds）**直接移除**。
- 只收 v2（24 B）；v1 → 明示 `ERR_VERSION`（唔再嘗試相容）。
- 冇 manifest 的舊容器（header-only）→ 都拒絕（同屬 v1 世代）。
- 工具：`ncm.py` 預設 `--abi 2`；`ncm_build` 預設 `abi: 2`；`build.json` 的 `"fps"`
  已經是 legacy 忽略。

## 5. boot-loop guard —— 先放緩（未來跟進）

- 用家以前喺 `mp_Net-Core/slave` 有類似設計，可以參考：
  - `boot.py` 的 `boot_strict`（嚴格模式）＋ `lib/sys/soft_reboot.reclaim_all`
  （soft reboot 資源回收）；
  - `Core_Manager.py` 的看門狗 **lazy-arm**（全部 on_start 完成後才建狗）＋
    統一 start/stop。
- 本專案現況：RTC 計數的 boot-loop guard 已寫但**未證實觸發**；NVS 版先唔做，
  未來跟進（計劃 §5）。

## 6. 下一步（實作次序）

1. v1 manifest 退役（parser／loader／工具／host 測試遷移）。
2. v2 manifest 加 `stack`、`core`（可選）→ launcher 照用。
3. 拿掉模組 loop 的固定 10 ms `period_ms`（改 0，由模組自己決定）。
4. 生命週期 API：`start/run/stop/close` + 核心切換。

## 7. 外部控制：用設定（tasks.json），唔加新指令

用家定案（2026-11-29）：「我應該是透過設置狀態來設定的；如果沒有就不要輕易添加。」
所以**唔新增 0x2Axx 指令**；外部控制一律經現有設定：

| 動作 | 做法 |
|---|---|
| 開／關模組 | `tasks.json` 的 `level`（-1 = 關；>=0 = 開） |
| 用哪個核 | `tasks.json` 的 `affinity`（`[1,0]` core0、`[0,1]` core1；`[0,0]` 唔跑） |
| FreeRTOS 優先權 | `tasks.json` 的 `prio`（1..6 租戶頻帶） |
| 掃描／載入 | 開機掃描；新模組預設 `level: -1`，用家改設定後重啟生效 |

- 模組內部的 `nc_mod_start／stop／close／state` 只係**內部 API**（loader／測試用），
  唔對外開新指令。
- 如果將來真係要 runtime 起停，應該經**狀態管理**（STATE_SET）加 key，
  而唔係逐條新指令。
