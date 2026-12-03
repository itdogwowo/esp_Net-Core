# 插件系統統一：`.nct` 同 `.nce` 用同一個契約（ABI v2）

> 2026-11-29 用家指示：兩個插件系統應該係**同一個**，盡量通用，唔好有「一邊有、另一邊冇」
> 的參數。本文記現況差異、統一契約、測試計劃同遷移步驟。
>
> 相關：[module-buffer-interface.md](module-buffer-interface.md)（region 介面定案）、
> [module-adoption.md](module-adoption.md)（收納階梯）、
> `firmware/components/sw/plugin/`（工具本體）。

## 1. 現況差異（未統一之前）

| 面向 | `.nct`（task） | `.nce`（effect） |
|---|---|---|
| export | `task_init`（可選）/ `task_tick()` | `nce_init(desc)` / `nce_render(seq, time_us)` |
| 初始化參數 | 冇 | 一個 descriptor 指標 |
| 記憶體 | 冇 descriptor | `nc_mod_desc_t`（px / fb / scratch） |
| region | 未用 | 未用 |
| import | 7 個白名單（nc_print／gpio…） | 契約寫 0（runtime 其實都註冊了） |
| 節奏 | manifest `fps` | 消費者按需要 |
| 預算 | manifest `budget_us` | 固定 `NC_MOD_FRAME_BUDGET_US` + 3 strikes |
| manifest | core/layer/prio/fps/stack/budget/cmds/px/mem | px/mem |
| kind | 1 | 2 |

→ 同一個工具（`nc_plugin`）但兩套契約；`nc_plugin_region_t` 只係 host 側純函式，未接上 runtime。

## 2. 統一契約（ABI v2）

**一個容器、一個 descriptor、一組 export、一組 import、一個 tick、一份 manifest。**

### 2.1 記憶體佈局（guest linear memory，32-byte 對齊）

```
+0    nc_mod_desc_v2_t       24 B（補到 32）
+32   nc_mod_region_t[8]     8 × 16 B = 128 B
+160  data regions           host 在 bind 階段填 offset
```

```c
typedef struct {                 // 24 B
    uint16_t abi;                // 2
    uint16_t kind;               // 1=task 2=effect（政策標籤，唔影響 ABI）
    uint32_t n_regions;          // guest 在 nc_declare() 寫
    uint32_t table_off;          // 32
    uint32_t data_off;           // 160
    uint32_t data_end;           // 綁定後實際尾端
} nc_mod_desc_v2_t;

typedef struct {                 // 16 B
    uint8_t  dir;                // 0=in（模組只讀）1=out（模組只寫）
    uint8_t  align;              // 0 → 16
    uint16_t name_id;            // 自描述：name dictionary id
    uint32_t bytes;
    uint32_t offset;             // host 在 bind 填
    uint32_t flags;              // 0
} nc_mod_region_t;
```

### 2.2 三階段（兩個 kind 完全一樣）

```
① nc_declare()  guest 寫表：N 個 region {dir, bytes, name_id, align}；回 N
② nc_bind()     host 由 mem_bytes 切，填 offset；guest 讀（回 0 = ok）
③ nc_init()     記住 offset，開始生產；回 0 = ok
   之後每 tick：nc_tick(seq, time_us) -> 0/non-zero
   可選：nc_param(i)
```

- **`px` 唔再係 manifest 參數**：它係一個 in region（控制器寫，模組自己算 out 幾大）。
- **`fps` 刪除**：生產者唔管節奏；task 的節奏由 host 政策（tasks.json）決定，
  effect 由消費者讀取節奏決定。
- **預算**：host 對兩個 kind 用同一套量測（預設 `NC_MOD_FRAME_BUDGET_US`），
  manifest 的 `budget_us` 只係覆寫（選填）。
- **import**：兩個 kind 同一份 7 個白名單；effect 想 `nc_print` 都得（之前只係契約寫 0）。

### 2.3 manifest v2 佈局（24 B，little-endian）

```
+0  magic u32（'NCD1'）      +12 mem_bytes u32
+4  version u16 = 2          +16 meta_off u32
+6  kind u8（1/2）           +20 meta_size u16
+7  abi u8（必須 = 2）       +22 reserved u16
+8  flags u16  +10 reserved u16
```

解析規則：`kind` 只可以 1／2（system 拒）、`abi` 必須 2（否則 `ERR_ABI`）、
`mem_bytes` ≤ 128 KB、meta 區塊要落在檔案內；解到的 `core=-1／layer=0／prio=0／
fps=0／px=0`（交 host 政策）。**v1 仍然解得到**（`ver=1`），遷移期兩邊並存。

### 2.4 manifest 只留身份

`kind`（政策標籤）、`name`、`abi`、`mem_bytes`；排程（core/layer/prio/fps）搬去
host 政策層（task registry／mode），**唔再放 module 契約**。
`cmds` 只對 action 有意義 → 搬去 action 專屬的 meta 區塊（兩個 kind 都唔靠它）。

## 3. 測試計劃（逐項對比）

| # | 測什麼 | 方法 | 狀態 |
|---|---|---|---|
| T1 | region 表佈局：16/32/64 對齊、唔重疊、data_end 正確 | host 純函式 `nc_plugin_v2_layout` | ✅ 8 case（pluginUnified_test） |
| T2 | 放唔落要明示 false（唔縮、唔覆蓋） | 同上 | ✅ |
| T3 | task／effect 同一組 region → 表逐 byte 一樣，只有 kind 唔同 | 同上 | ✅ |
| T4 | manifest 解析：兩個 kind 同一份 parser，kind 只係標籤 | host `nc_ncd_parse` | ✅（v2 24 B header；v1 仍可解） |
| T5 | 三階段次序：declare → bind → init，缺一即拒 | fake backend（host） | ✅ 6 case（pluginUnified_test） |
| T6 | WAMR：同一個 wasm 改 export 名即可跑（task／effect 各一支） | 裝置：`plugin_v2_lab.nce` 載入、`nc_tick` 跑 20 幀 | ✅ effect 已驗（task 同路，待一支 task 模組） |
| T7 | effect 走 out region（唔再固定 `NC_PLUGIN_FB_OFF`） | 裝置：`status nce` `v=[19,157,170,19]`（seq／time／0xAA／count） | ✅ |
| T8 | task 走同一 region 表（px 由 in region 寫） | 裝置：同一份 wat 改 `kind=task` → live、`status nce` `v=[7,189,170,7]` | ✅ |
| T9 | ABI 唔符要**明示拒絕**（唔好靜默） | 裝置：v2 manifest＋舊 payload → `nc_declare 失敗`、`開唔成`、標 bad | ✅ |
| T10 | 預算量測對兩個 kind 一致（超支 3 次 → bad） | host：v2 模組慢 tick → strike 1/2 → 第 3 次停用＋bad | ✅ host（裝置同代碼路徑） |

對照 `module-buffer-interface.md §5` 五個「要改嘅位」：①manifest v2（T4）、
②ABI 加 region（T1–T3，✅）、③open 加 declare/bind（T5/T6）、④`nc_px_nce` 用 region
（T7）、⑤文件（本文＋動畫）。

## 4. 已經做咗（2026-11-29）

- `nc_mod_abi.h`：加 ABI v2 的 descriptor／region／export 名（additive；v0/v1 保留）。
- `nc_plugin.h/.c`：`nc_plugin_v2_layout()` 純函式（region → table＋desc；放唔落回 false）。
- `nc_plugin_open_v2()`／`nc_plugin_tick_v2()`：通用工具行三階段（declare → bind → init，
  tick 叫 `nc_tick(seq,time)`）；任何一步失敗都 close（唔留半截）。backend 冇
  `linear`／`call` → `ESP_ERR_NOT_SUPPORTED`。
- `nc_plugin_wamr.c`：加 `linear`（`wasm_runtime_get_default_memory`＋pages×bpp）同
  `call`（lookup＋call0_or_2）兩個 hook。
- `tools/hosttest/pluginUnified_test`：13 個 case（T1–T3、T5），已入 `run_all.sh`（31 支全綠）。

## 5. 下一步（按次序）

1. `nc_plugin_wamr.c`：open 流程改成 declare → bind → init；兩個 kind 同一條路；
   舊 export 名（`nce_*`／`task_*`）保留一個版本做相容，ABI 版本唔符就明示拒絕。
2. `nc_ncd`：manifest v2（身份＋mem_bytes；kind 政策標籤）；舊 manifest 遷移。
3. `nc_px_nce`：由 region 表拿 out 指標（唔再固定 `NC_PLUGIN_FB_OFF`）。
4. `tools/ncm_build.py`＋`modules/*`：export 名／manifest 改 v2，兩個 kind 同一份
   模板（差別只在 `kind`）。
5. 裝置測試 T4–T10，逐項對比上面張表。

## 6. 風險

- ABI v2 同 v0/v1 唔相容：舊模組會被拒（明示，不是靜默）→ 要一次過重 build `out/`。
- region 表住 guest 記憶體：guest 寫錯（重疊／越界）由 host 在 bind 前驗證；
  bind 之後 guest 仍然可以亂寫自己記憶體（沙箱內）→ 消費者讀到的值是模組自己負責。
- `kind` 保留為政策標籤，但兩個 kind 的能力要一樣（import 白名單、tick 簽名）；
  如果將來真係要分權限，應該用 region 的 capability，而唔係再加 kind 分支。
---

## 7. 外置成本（2026-12-03 真機實測，status §7.554）

真效果 `modules/effects/rainbow_effects`（ABI v2、600 px × RGB = 1,800 B、
hue 定點累加、tri 內聯）：

| 項目 | 數值 |
|---|---|
| `.nce` tick | **2.20–2.36 ms**（520k–566k cyc @240 MHz） |
| 每 px | ≈ 1.2 µs（600 px × RGB） |
| 幀（50 fps） | avg 20,000 µs、**sd 14 µs**、bad 0 |
| ncm tick | 100 Hz → 約 22% 一個核 |

- 之前 lab 的 197 µs 係 4 B 輸出，唔可以外推；**真效果用 600 px 量到嘅係 2.2 ms**。
- 開機次序：paint 早過 ncm 第一次 publish build layout → NCE `nv=0`、開機黑；
  要 0xF06D 再切一次。未修。
- 預算係 wall time；換場 stall 47–70 ms 會被當成模組超支 → strikes 3→8 容忍。
