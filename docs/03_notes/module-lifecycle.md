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

## 4. v1 manifest 退役（用家：直接掉棄）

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

## 7. 生命週期指令（設計，未實作）

放喺 `test_ncm_action`（tests-only，已 REQUIRES ncm），用 `NC_ACTION_TABLE_DEF` 加表：

| cmd | 名稱 | payload | 回覆 |
|---|---|---|---|
| `0x2A01` | MOD_START | `name`（str_u16）＋ `core` i8 | `{ok, state}` |
| `0x2A02` | MOD_STOP | `name` ＋ `wait_ms` u16 | `{ok, state}` |
| `0x2A03` | MOD_CLOSE | `name` | `{ok, state}` |
| `0x2A04` | MOD_STATE | `name` | `{state, stack, core, prio}` |

- `core`：-2 = 用模組建議、-1 = 唔改、0／1 = 指定（換核 = stop→改→start）。
- 命令只轉呼叫 `nc_mod_start/stop/close/state`；**唔干涉模組內部**。
- 注意：release 唔含 ncm（`EXCLUDE_COMPONENTS`），所以呢個表只喺 tests 映像。
