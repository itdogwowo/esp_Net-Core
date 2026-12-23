# 任務模型：房東與租戶

> **用途**：講清楚「核心」與「任務」的分界、開機時 tasks.json 怎麼被讀／補寫、
> `.nct` 怎麼變成任務。這份是**現況**（已上板驗證），不是提案。
>
> 相關：[task-lifecycle.md](task-lifecycle.md)（建立／啟動／停止的完整流程與歸還規則）、
> [task-mod-open-questions.md](task-mod-open-questions.md)（未定問題）、
> [system-model.md](system-model.md)（在上層：System 組件與核心組——任務是組的一部分）、
> [routing.md](routing.md)（解碼路由）、[writing-a-task.md](writing-a-task.md)（怎麼寫任務）

---

## 1. 兩層：核心（房東）與任務（租戶）

| | 核心 | 任務 |
|---|---|---|
| 是什麼 | `nc4`（解碼）、`net`（傳輸緩衝）、`core`（慢工作）、**NCM 引擎**（載入器） | 一般任務、`.nct` 載入的模組 |
| `kind` | `NC_TASK_SYSTEM` | `NC_TASK_NORMAL` / `NC_TASK_EFFECT` |
| config 管不管 | **不管**：照 C 宣告跑，唔會寫入 `tasks.json` | 管 `level` / `affinity` / `prio`（1..6） |
| 跑幾核 | 照宣告（`nc4` 天生兩核各一個 loop） | 一個任務一個核，`(1,1)` 禁止 |

**為什麼要分**：核心要保證「就算用戶一個 config 都冇，板子仍然開得機、收得到指令」。
所以 config 只能管租戶，管不到房東。

> **名字對齊上游**：`net` 上游叫 `net_bus`（`slave/lib/sys/net_bus.py`，class `NetBus`，
> 「純傳輸層」）；`core` 上游冇對應（自創）；`ncm` 應拆成 NCM 引擎 + pixel 渲染器。
> 完整對照與建議見 [naming.md](naming.md) §6。

---

## 2. 兩個角色：模型（model）與管理器（manager）

> 2026-12-18：`sys/task` 同 `sys/task_manager` 收成同一個 `sys/task` component
> （型別／loop＋管理器）；`sys/core` 保持獨立（main、wifi、任務管理器共用）。

| 目錄 | 對應上游 | 角色 | 裡面有什麼 |
|---|---|---|---|
| `sys/task/`（`nc_task.h`、`nc_task_loop.c`） | `lib/sys/task.py`（`class Task`） | **模型** | `nc_task_t` 型別、五個生命週期階段的契約、loop 執行層（`xTaskCreate` / 量測 / 停止） |
| `sys/task/`（`nc_task.c`） | `lib/sys/task_manager.py` | **管理器** | 登記 → 宣告 → 啟動 → 開 loop → 停止 → 卸載，全部任務的次序與記憶體 |
| `sys/core/`（`nc_core.c`、`nc_core.h`） | 自創 | **核數／派送（共用低階）** | 探測核數、`nc_core_clamp()`、開機 `nc_core_run_on()` 喺指定核初始化 |
| `app/tasks/<name>/` | `slave/tasks/*.py` | **一個任務** | 只放宣告與 loop 本體，回傳 `const nc_task_t *` |

**每個任務都是「模型的實例」**：不管它是核心、租戶、還是 `.nct` 載入的模組，
都必須走同一組五個階段 —— 這就是「其他所有子任務都模仿 `task`」的意思：

| 階段 | 上游 `Task` | 我們（C） | 誰呼叫 |
|---|---|---|---|
| ① **宣告** | class 屬性 `log_schema` / `hw`；`register_task(layer, affinity)` | `mem[]` / `declare()` / `claims[]` / `provides[]` / `level` / `kind` | 管理器（`declare_all`） |
| ② **啟動** | `on_start()` | `on_start(res, n)` | 管理器（`start_all`） |
| ③ **迴圈** | `loop()` | `loops[].fn(arg)` | 管理器（`boot`）+ FreeRTOS |
| ④ **停止** | `on_stop()` | `on_stop()` | 管理器（`shutdown_slot`） |
| ⑤ **卸載** | 管理器移除實例 | `nc_task_detach()`（**只有 runtime 任務**） | 管理器 |

差別只有一處：上游的 `Task` 是 Python class（有方法）；我們的 `nc_task_t` 是**純資料 + 函式指標**，
五個階段由管理器驅動。**語義一樣，實作方式不同**（C 沒有繼承，就把「子類」變成「一個 struct 實例」）。

> **「記憶體」＝ 緩衝區**：`mem[]` / `declare()` 宣告的每一項都是一條 `nc_buf`。
> 誰建立、幾時拿到、停止之後還在不在 —— 契約 C1–C11 在
> [buffers.md §9](buffers.md)，怎麼搭配在 [buffer-patterns.md](buffer-patterns.md)。

任務**不碰** `xTaskCreate`、不碰 registry —— 只回傳一個 `const nc_task_t *`。


---

## 3. 開機流程

```
① 格式化 data（第一次）+ 寫入基礎 data（system / network / tasks）
② 登記核心任務（nc4 / net / core / ncm）
③ nc_task_declare_all()
     ├─ 讀 tasks.json
     ├─ 核心任務（kind=SYSTEM）：唔套用 config，照 C 宣告；非 is_task 唔入清單
     ├─ 租戶：cfg 有 → level / affinity 用 cfg；冇 → 用 C 預設
     ├─ level = -1 → 唔 declare、唔啟動；-2 → build gate 用（runtime 當負數→唔啟動）
     └─ 冇寫的任何 is_task 任務（component tasks／runtime .nct）→ 自動補寫入 tasks.json
④ 資源 commit → start_all → boot（按 layer 開 loop）
⑤ 掃 .nct / .nce：/data/pixel/effects/（效果）+ /data/tasks/（任務）
     └─ 掃到的 .nct attach 成任務 → nc_task_attach() 自動 nc_task_sync_cfg()
        （tm_slot_t.cfg_listed 去重；nc_mod_merge_cfg 只讀 config，唔再自己 append）
```

---

## 4. `tasks.json`

只列**明確標記 `nc_task_t.is_task == true` 嘅任務**：
`firmware/components/tasks/<name>_task/` 嘅 task component（`lvgl_task`、`pixel_encode_task`、
`pixel_effect_task`、`pixel_paint_task`、`render_task`、`schedule_task`、`trigger_task`）
＋ runtime 掃到 `.nct` attach 嘅任務（`nc_mod.c` 設 `is_task=true`）。
`nc4`／`net`（main.c 核心）、`ncm`（tests 載入器）、lab 工具（例如 `effect_bench`）
**唔係 task，唔會自動入呢個檔**。`.nce` 唔係任務。`tasks.json` 缺任何 `is_task` 任務 →
開機／attach 後自動補寫。

```jsonc
{
  "version": 1,
  "tasks": [
    { "name": "hello", "level": 6, "affinity": [1, 0], "prio": 2 }
  ]
}
```

| 欄位 | 意思 |
|---|---|
| `name` | 任務名（固件宣告或 `.nct` manifest 的名字） |
| `level` | `-1` = runtime 唔啟動（已編入）；`-2` = project tasks.json build gate（該 task 唔編入；runtime 只當負數→唔跑）；同一 level 內按**註冊次序** |
| `affinity` | `[core0, core1]`；只可以 `[0,0]`（唔跑）或者一個 `1`。**`[1,1]` 非法**：parser `invalid++` 並把整條 affinity 設回 `(0,0)`，唔會幫佢揀一核 |
| `prio` | 每個條目都有，1–6（＝宣告 loop 預設）；0／7–15 一律 `invalid`，唔會套用 |

**未設定 = `[0,0]`**：租戶任務冇寫 `affinity`（或者成條條目都冇）就當 `(0,0)` →
`on_start` 照跑、`loops` 唔開（`started = 1`、`running = 0`）。
核心（`kind = system`）唔受影響，照 C 宣告跑。
`null` 或缺格一樣當 `0`（唔係 `1`）：`[null, 1]` = 只准 core 1。

**補寫規則**（用戶冇機會知道嘅嘢才補）：`is_task` task component 或 runtime `.nct`、
`tasks.json` 冇 → 開機／attach 後補喺陣列尾端，**只加不改**，永不覆蓋用戶寫過的值。
所有條目固定四欄 `name`／`level`／`affinity`／`prio`：

- 租戶缺條目：`level=-1`、`affinity=[0,0]`、`prio` 跟 loop 宣告（冇 loop fallback 3）→ 預設關閉；
  要跑就自己改成 `[1,0]` 或 `[0,1]`。
- 唯一 `is_task` 但 `kind=SYSTEM` 嘅係 `trigger_task`：清單模板照 C 宣告
  （`level=2`、`affinity=[1,0]`、`prio=6`）；但 `load_cfg()` 照舊跳過 SYSTEM，
  **config 仍然改唔到佢**，呢條係清單鏡像。`is_task` 但 loop 跨兩核會拒絕寫（唔生成 [1,1]）。
- `.nct` 掃描器（`nc_mod_merge_cfg`）只讀 config／只處理 `.nct`，唔再自己 append
  （之前 declare／load 兩次 merge 會重複寫）；`.nct` attach 之後由 `nc_task_sync_cfg()`
  一次過補 tenant template（level -1…）。`.nce` 唔係任務，唔入 tasks.json。

---

## 5. `.nct` / `.nce` 變成任務（NCM 引擎）

```
/data/pixel/effects/*.nce   kind = effect
/data/tasks/*.nct           kind = task（任務）
```

`.nct` / `.nce` 自帶：檔頭（wasm / aot + target）、manifest v2（kind / abi / mem / stack / core 建議）。
`px`、`fps`、`prio`、`layer` 唔再喺 v2 manifest；排程（`level`／`affinity`／`prio`）由
`tasks.json` 派。掃到之後：`nc_mod_probe` → `nc_mod_merge_cfg`（讀 tasks.json）→
`nc_mod_load_cfg` → header／manifest／CRC 驗證 → 由 ncm arena 攞 payload →
`nc_plugin_open_v2`（WAMR instantiate → `nc_declare` → `nc_bind` → `nc_init`）→
`attach_module` → `nc_task_attach_cfg(task, level, aff0, aff1, prio)`。

**真正運行（2026-12-21 已修）**：

- runtime slot 一定要喺 `start_slot()` 之前收到 config 嘅 `level`／`affinity`／`prio`。
  舊 `insert_slot()` memset 後 `cfg_aff=(0,0)` → `prepare_loops()` 將 loop 永久 `enabled=0`；
  而家 `nc_task_attach_cfg()` 帶入，`[0,0]` 仍然 attach 但唔跑、`[1,1]` 拒絕。
- `.nct` loop 係任務管理器嘅 loop，host 政策週期 **10 ms**（`nc_mod_period_ms()`；v2 冇 fps）。
  `[1,0]`／`[0,1]` 揀核；`level>=0` + 一個 core 先會 tick。
- 新掃到嘅 `.nct`：merge 用 `decl.layer`（v2 = 3）、`aff=[0,0]`、prio=manifest／3 去 attach，
  所以第一次開機「已登記、唔跑、state=STARTED」；`nc_task_sync_cfg()` 補
  `level:-1／[0,0]／loop 預設 prio` template。用家改 `level>=0` 同一個 one-hot affinity 再開機
  就會真正 RUNNING。`trigger_task` 係唯一 is_task SYSTEM（照 C 宣告鏡像，config 唔套用）。
- `nc_plugin_tick_v2()` 同 v1 一樣會 check `nc_plugin_paused()`（OTA 期間唔入 WAMR）。
- ABI v2 介面：`nc_declare`／`nc_bind`／`nc_init`／`nc_tick(seq,time_us)`／可選 `nc_param`。
  緩衝 = guest 自己 linear memory 入面嘅 region：最多 8 段、由 `+160` 起 16 B 對齊；
  `dir`／`align`／`name_id`／`bytes` 由 guest 宣告，host 排 offset 寫返表（放唔落 → 明示拒絕）。
  host 用 `nc_plugin_region_ptr()`／`nc_mod_region_ptr()` 讀 OUT region；`.nce` 有 pixel
  frame／params 消費者；`.nct` 目前 status 有 `out`（頭 8 B hex）診斷讀，未有其他跨 task consumer。
- **顯式 SRAM／PSRAM 緩衝（2026-12-21 新增）**：region 唔可以逐段揀 RAM；要用就經
  `nc_buf_alloc(cls, bytes)`（0＝internal SRAM，1＝PSRAM；handle 1..；max 64 KB／buffer，
  每個 plugin 4 個）向 host 申請；host 用 `heap_caps_malloc` 指定 caps，**唔會偷偷 fallback**。
  `nc_buf_write(handle, off, guest_ptr, len)`／`nc_buf_read(...)` 做 host buffer ↔ guest
  linear memory 嘅 copy（validate guest pointer/range）；`nc_buf_free(handle)`；close 自動 free。
  pointer 只留 host，guest 只見 handle。`memclass_lab.nct` 用 1024 B SRAM＋8192 B PSRAM 做 roundtrip。
- API = wasm `env` 白名單 import（沒有動態 API registry）：`nc_print`、`nc_print_i32`、`nc_print2`、
  `nc_now_us`、`nc_gpio_read`、`nc_gpio_write`、`nc_gpio_toggle`、`nc_buf_alloc`、`nc_buf_free`、
  `nc_buf_write`、`nc_buf_read`。`meta.requires` 只係
  `nc_res_check()` 嘅 load 前檢查，唔係授權或 bind。
- **建置 gate**：`NC_ENABLE_TESTS=OFF` 嘅 release 完全冇 `ncm`／`plugin`／WAMR；
  只係 S3 tests build 有（`--no-project --tests` 嘅輕量 CP-F 映像已用嚟實測，heap 足夠）；
  full-display CP-F tests build 目前 internal RAM 太緊。WAMR 只收 wasm，AOT 未接。

---

## 6. 已驗證（S3，2026-11-03，全程 NC4 OTA）

| 測什麼 | 結果 |
|---|---|
| `hello` 任務 | 每秒印一次，`dt = 1,000,000 µs ±1` |
| `level: -1` | `started = 0`、`loops = []`（完全唔啟動） |
| `affinity: [0,1]` | 由 core 0 搬到 core 1 執行 |
| 冇 `tasks.json` | 開機自動寫回基礎檔（604 B），核心照跑 |
| 固件有、config 冇 | `probe` 自動補寫入 config |
| `.nct` 掃描 | `demo.nct` → 任務 `demo`（`runtime=1`），並補入 config |

---

## 7. 未做／限制（2026-12-21）

1. AOT 未接：WAMR backend 只收 wasm（container 會擋錯 target，但 open 會拒絕 AOT）。
2. `.nct` 嘅 OUT region 未有正式跨 task／NC4 消費者；目前只有 `status ncm` 嘅 `out`
   診斷讀同 host C API `nc_mod_region_ptr()`。`.nce` 已經有 pixel consumer。
3. `release` 依 2026-11-28 用家決定繼續唔編 `ncm`／WAMR；要跑 `.nct` 用 `--tests` build。
4. `meta.requires`／`provides` 只做 load gate；未有 capability provider／動態 API registry。
5. system.json 的 `routes` 補寫（設計已定，未實作）。
