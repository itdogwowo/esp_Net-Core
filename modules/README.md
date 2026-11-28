# modules/ — USER 平面（外掛模組）

> **這是三平面中的 USER 平面**：可載入、可換、有沙箱；CORE 係 `firmware/components/`，
> DATA 係裝置 `/data/`。規則見 [behavior-taxonomy.md](../docs/03_notes/behavior-taxonomy.md) §2。
>
> **原則**：外掛由工具獨立編譯，**唔進入 firmware 的原始碼樹**；firmware 只負責載入＋執行。
> USER 只准 **effect／task／action／ui** 四個角色；driver／bus／sys／sw／host 永遠唔准。
> 命名見 [naming.md §7](../docs/03_notes/naming.md)。
>
> ⚠️ **內建效果唔係住呢度**：編譯入固件的效果住
> `firmware/components/effects/<域>_effects/`（實作 `nc_effect_*`），
> 引擎住 `firmware/components/sw/pixel/engine/`（`nc_px_engine_*`）。
> 兩者同一個 canonical frame 契約，只差交付方式。見
> [behavior-taxonomy.md](../docs/03_notes/behavior-taxonomy.md) §3.1。
>
> ⚠️ **`lab/` 唔係角色**：它係一次性實驗／量測暫存區，唔會收納；唔好照抄去
> `firmware/`。

## 命名規則（睇路徑就知係乜）

**每個 leaf 名都要以角色結尾**（任務 `_tasks`、指令 `_actions`、效果 `_effects`），
同時放入同名角色目錄：

```
modules/
├── tasks/                     任務模組       → out/<name>.nct（kind=task）
│   ├── test_hello_tasks/      測試（smoke）
│   ├── test_bench_tasks/      測試（效能）
│   ├── test_api_cost_tasks/   測試（量測）
│   ├── demo_<name>_tasks/     示範
│   └── <name>_tasks/          真任務（production 候選）
├── actions/                   指令模組       → out/<name>.nct（kind=normal，
│   └── <name>_actions/         build.json 必須有 "cmds": [0x3xxx]）
├── effects/                   效果模組       → out/<name>.nce（kind=effect）
│   └── <name>_effects/
├── lab/                       實驗／量測模組 → out/<name>.nct（leaf 以 _lab 結尾；
│   ├── bench_compare_lab/       一次性驗證，唔係任務、唔會收納）
│   └── api_cost_lab/
├── build/                     中間產物（.wasm；gitignore，唔會混入成品）
└── out/                       最終成品（只有 .nct／.nce；一入去就見到要收集嘅嘢）
```

- `test_`（測試／量測，dev only，唔會收納入固件）／`demo_`（示範）／無前綴（真任務）。
- 每個模組資料夾：`<name>/`＋`<name>.wat`（或 `.c`／`.wasm`）＋`build.json`＋`meta.json`；
  資料夾名＝payload 檔名＝模組名，三處一致。
- 副檔名由 role 決定：`tasks`／`actions` → `.nct`、`effects` → `.nce`。

## 編譯

```bash
python3 tools/ncm_build.py                          # 全部 → out/
python3 tools/ncm_build.py test_hello_tasks         # 只編一個
python3 tools/ncm_build.py --list                   # 列出 role／kind
python3 tools/ncm_build.py test_hello_tasks --device   # 編譯＋裝到 /Volumes/NC-*/tasks
python3 tools/ncm_build.py --dir ~/my-mods          # 外部模組根目錄（獨立專案）
python3 tools/ncm_build.py --clean                  # 清空 build/ 同 out/
```

## 現有模組

| 路徑 | 名稱 | 類型 | 用途 | 量測 |
|---|---|---|---|---|
| `tasks/test_hello_tasks/` | `test_hello_tasks` | 測試（smoke） | 1 Hz 印字＋讀／反轉 GPIO21 | — |
| `lab/bench_compare_lab/` | `bench_compare_lab` | 實驗（效能） | wasm 直譯 vs 原生 C（50k LCG） | 24.9 ms vs 1.68 ms（14.8×） |
| `lab/api_cost_lab/` | `api_cost_lab` | 實驗（量測） | API 呼叫成本 | ≈2.0–2.4 µs/call |

> **量測唔係任務**：host 內部量測用 dev 固件 native 指令（`0xF050` 等）；
> 量測「外掛路徑」本身（interp/AOT、API 成本）只係一次性實驗，放 `lab/`，
> 量完就可以移除，唔會收納入固件。

## 對外 ABI（v2：`.nct`／`.nce` 同一個契約）

見 `firmware/components/sw/plugin/include/nc_mod_abi.h`。**兩個 kind 用同一組
export、同一個 descriptor、同一份 manifest**：

```
export（必需）
  nc_declare()                 guest 寫 region 表（+32）→ 回 region 數
  nc_bind()                    host 已填 offset；回 0
  nc_init()                    回 0
  nc_tick(seq, time_us)        每 tick 一次；回 0 = OK
  nc_param(i)                  可選

descriptor（+0，24 B）：abi=2 / kind / n_regions / table_off=32 / data_off=160 / data_end
region 表（+32，8 × 16 B）：dir(in/out) / align / name_id / bytes / offset / flags
import 白名單（兩個 kind 一樣）：nc_print*／nc_gpio_*／nc_now_us
```

- `px` 唔再係 manifest 參數：它係一個 **in region**（控制器寫，模組自己算 out 幾大）。
- `fps` 唔再喺契約：task 的節奏交 host 政策，effect 由消費者讀取節奏決定。
- 建置：`build.json` 寫 `"abi": 2`（預設 1 = 舊 `task_tick`／`nce_render`，兼容期保留）。
- 舊 v0／v1 模組仍可載入（manifest v1）；新模組請用 v2，工具鏈：
  `python3 tools/ncm_build.py <name>`（`"abi": 2` 會自動 export `nc_*`）。
