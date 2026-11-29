# ncm 的「登記」與「啟動器」分家（照 nc4 link／decode 的模式）

> 2026-11-29 用家指示：照解碼核心＋線路註冊的做法 —— **中央一條任務專門做「跑模組」**；
> 掃描／註冊／緩衝留喺開機路徑（唔適合分開），但**啟動器可以分開**。

## 1. nc4 已經係咁（可以照抄的模式）

| 階段 | 喺邊做 | 做什麼 | 依賴 |
|---|---|---|---|
| **註冊** | 開機（B06 declare／B08 start） | transport 自己送上 `write()` → `nc4_link_register()` 記名、驗名；decoder 建立；bus 綁核 | 註冊者知道實作（USB／UART…），表格只存 **函式指標** |
| **runtime** | `decode0`／`decode1` 任務 | 收幀 → dispatch → 回覆；**唔知**邊條線、邊個 transport | 只依賴 `nc4_link` 的契約（交幀） |

`nc4_link.c` 自己寫得好清楚：「只做三件事：驗名、記名、交幀。唔建立 bus、唔配記憶體、
唔開任務。」——**註冊 ≠ 執行**。

## 2. ncm 現況

- `sys/ncm`（loader）**同時**做：掃描 `/data`、解容器、開插件（declare→bind→init）、
  建 arena、**attach 任務**、**每 tick 叫模組**（effect 由 ncm tick；task 用 per-module loop）。
- 所以 loader 直接 `REQUIRES plugin`（sw）——runtime 同註冊綁死，箭頭反轉（A1）。
- B1 的 per-module loop 雖然令 task 模組「自己跑」，但每模組一條 FreeRTOS task
  （stack 6 KB × N），同「一個中央核心做任務」的方向相反。

## 3. 目標：三個角色分開

```
① 掃描／註冊（boot，sys/ncm）
   scan /data → 解 .nct/.nce → 開插件（declare/bind/init）→ 切 arena
   → 寫入「runtime 表」（name, plugin handle, kind, period, budget, state）
   → 呢一步係唯一接觸 sw/plugin 的地方（開機一次）

② 啟動器（runtime，一條中央任務，例如 tasks/mod_runner_task）
   每 tick：查 runtime 表 → 邊個 due（period）→ 叫 plugin tick → 量預算／strike／bad
   唔掃描、唔解容器、唔切記憶體 → 只依賴 runtime 表契約（函式指標）

③ 消費者（effect 值流）
   ncm 的 publish hook／nc_px_nce 不變：只搬 bytes
```

- runtime 表可以做成一個 **ops 表**（`tick(handle, seq, time)`、`frame(handle, &ptr, &bytes)`、
  `close(handle)`），由 ① 在開機時填好；② 只識 ops 表 → **唔需要 include sw/plugin**。
- ① 仍然係 sys，但佢係「boot 註冊者」——好似 USB transport 開機登記 link 一樣，
  註冊者知道實作係正常；**runtime 唔再拖住 sw** → A1 的箭頭反轉消失（剩低 boot 註冊）。
- per-module loop 可以收掉：② 一條任務按 period 輪詢所有 task 模組（同 decode 任務
  輪詢多條 bus 一樣），stack 只一份。

## 4. 同 decode 的對照

| nc4 | ncm（目標） |
|---|---|
| `nc4_link_register(name, write, arg)` | `ncm_register_module(name, ops, handle, period, budget)` |
| `decode0/1` 任務：bus → parser → dispatch | `mod_runner` 任務：runtime 表 → due → tick |
| transport 開機登記（B08） | ncm 開機掃描／開插件（B08） |
| 回覆經 `nc4_link_write` | 值流經 `nc_px_nce_publish`（不變） |

## 5. 實作步驟（下一步）

1. 定義 `nc_mod_rt_t`（runtime 表＋ops）—— 住 `sys/ncm/include`（純契約，唔 include plugin）。
2. `sys/ncm` 開機：掃描／開插件之後，把每個模組寫入 runtime 表（handle＋ops＋period）。
3. 新 component `tasks/mod_runner_task`（或 `sys` 內一條 loop）：按 period tick，
   量預算／strike／bad（同 `slot_tick()` 一樣的邏輯搬過去）。
4. `sys/ncm` 的 `nc_mod_tick()` 只留 effect 的 publish hook（或都交 runner）。
5. 測試：
   - host：runtime 表的 period 排程（due／skip／strike）純函式測試；
   - 裝置：v2 task／effect 各一支，`status tasks` 見 `mod_runner` 一條任務、
     模組仍然有值流；release 仍然唔含 ncm（EXCLUDE_COMPONENTS）。
6. 完成後 A1 只剩「開機註冊者依賴 sw」——可以正式列 approved exception（同 USB
   transport 開機登記 link 同一性質）。
