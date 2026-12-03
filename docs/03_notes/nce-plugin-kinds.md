# `.nce` 插件兩種身份：效果（effect）與數值產生器（generator）

> **狀態：設計提案（2026-12-03），未實作。** 用家：`.nce` 要兼容兩種東西——
> ① 效果（最終輸出係緩衝）；② 算法（數值產生器，輸入→一個值）。
> 插件要喺容器入面**標記自己係邊種**，然後兩邊都可以用。
>
> 用字見 [effect-terms.md](effect-terms.md)；現有 ABI 見
> [plugin-unified.md](plugin-unified.md)。

---

## 1. 一句話

- **`kind=2`（effect）**：緩衝效果。每幀 `nc_tick(seq)` 更新 OUT region（px × 通道），
  由 mode 選中。**唔改**現有行為。
- **`kind=3`（generator）**：數值產生器。開機／換場時填**一張表**
  （`period` 個 12-bit 值），之後由 host 當 LUT 用（值流效果的段落）。
  **唔會**每幀 tick、**唔會**被 mode 直接選中。

兩者同一個容器（`.nce`）、同一個 ABI 家族，差別係 `kind` 同 export 集。

## 2. 容器 manifest

| 欄位 | 現況 | 新增 |
|---|---|---|
| `kind` u8 @+6 | 1 = task、2 = effect；其他 → `ERR_KIND` | **3 = generator** |
| `abi` u8 @+7 | 必須 = 2 | **2 或 3**（generator 用 3；effect 可以留在 2 或升 3） |

- `kind` 未知（0／4…）照舊**明示拒絕**（`NC_NCD_ERR_KIND`），唔會靜靜當 effect。
- 舊 firmware 見到 `kind=3` 會拒絕（因為只收 1／2）——即係**向後安全**：
  新模組落舊機 = 明示失敗，唔會亂跑。

## 3. 產生器契約（ABI v3）

### 3.1 export

| export | 簽名 | 必要 | 意思 |
|---|---|---|---|
| `nc_declare` | `() -> i32` | ✅ | 寫 region 表，回 region 數（同 v2） |
| `nc_bind` | `() -> i32` | ✅ | 讀 host 填好的 offset（同 v2） |
| `nc_init` | `() -> i32` | ✅ | 0 = OK |
| `nc_gen_period` | `() -> i32` | ✅ | 表長度（1..`NC_GEN_PERIOD_MAX`） |
| `nc_gen_fill` | `() -> i32` | ✅ | 填 OUT region（`period × 2 B`，u16 LE，12-bit 值） |
| `nc_params` | `() -> i32` | 可選 | 參數 schema（同效果一樣，見 catalog 文件） |

- **冇 `nc_tick`**：generator 唔係每幀跑；填一次表就夠。
- **冇時間**：同一組 params → 同一張表（deterministic）。
- `nc_gen_fill` 只喺 `nc_init` 之後、換場／改 params 時叫；**唔喺熱路徑**。

### 3.2 記憶體

- OUT region：`bytes = 2 × period`，`period ≤ 4096`（暫定；見 §7）。
- 值域 12-bit（0..4095），同現有值流一致；host 可以 `>>4` 出 8-bit。
- Host 讀完之後 copy 入自己的 wave table（PSRAM），或者直接引用 guest 記憶體
  （唯讀；模組唔會再改）——第一階段用 copy，簡單安全。

## 4. 宿主點用

### 4.1 catalog

`status fx` 分兩組（或者同一個 list 帶 `kind`）：

```json
{"effects":[{"name":"rainbow_effects","kind":"effect","ok":1,"px":600,"params":[…]},
            {"name":"my_wave","kind":"generator","period":256,"params":[…]}]}
```

### 4.2 值流效果引用 generator

program 多一個段落類型：

```json
{ "type": "gen", "name": "my_wave", "F": 16, "phi": 0, "end_Time": 256 }
```

- `name` = catalog 入面的 generator 名；host 喺 compile 時解析成 table index
  （搵唔到 → 整個資產拒絕，同 `end_Time` 唔遞增一樣）。
- `F`／`phi`／`end_Time` 照舊係**產生器參數**（相位增量、偏移、段長）；
  真正嘅「波形」由 generator 的表提供。
- 效果上等於「LUT 由 `.nce` 提供」：**唔使改 engine 的熱路徑**，
  一樣係 `table[(phase >> k) & mask]`。

### 4.3 緩衝效果用 generator（可選，第二階段）

`.nce` 效果可以 import `nc_gen_fill` 的 bulk 版本幫手填自己的 OUT region；
第一階段唔需要（效果自己寫）。

### 4.4 mode 唔可以直接選 generator

generator 唔會出畫面；mode 的 `map[].effect` 只可以引用**效果**。

## 5. 成本

| 動作 | 成本 | 幾時 |
|---|---|---|
| 填表（`nc_gen_fill`） | WAMR tick 級（256 值 ≈ 1 ms 內） | 開機、換場、改 params |
| host 用表 | 同 JSON 波形一樣（索引＋加減） | 每幀熱路徑，**零 call** |

- **唔可以** per-value call WAMR（≈2 µs／call → 600 px 1.2 ms）；
  generator 的價值就係「一次填表、之後免費」。
- 表放 PSRAM；一張 256 × 2 B = 512 B，4096 × 2 B = 8 KB（上限要諗）。

## 6. 失敗模式（全部明示）

| 情況 | 行為 |
|---|---|
| `kind` 未知 | `ERR_KIND`，拒絕 |
| generator 缺 `nc_gen_fill`／`nc_gen_period` | 拒絕（`ERR_EXPORT`） |
| `period` = 0 或 > 上限 | 拒絕（`ERR_SIZE`） |
| `nc_gen_fill` 回非 0／trap | 標 bad，唔會用半張表 |
| program 引用唔存在的 generator | 整個資產拒絕（W log） |
| 舊 firmware 見 `kind=3` | 拒絕（只收 1／2）——向後安全 |

## 7. 未決（要用家決定）

1. **表長度上限**：256（512 B）／1024（2 KB）／4096（8 KB）？
   我建議 **1024**（2 KB，夠 600 px 一個週期以上，又唔會霸太多 PSRAM）。
2. **program 引用寫法**：`{"type":"gen","name":"…"}`（我建議）定
   `{"type":"lut","gen":"…"}`？
3. **generator 可唔可以俾多個效果共用**？（同一個表、refcount；我建議可以，
   因為 generator 係唯讀。）
4. **`period` 邊個定**：模組自己（`nc_gen_period`）定 host 喺 params 指定？
   我建議模組自述，host 只驗上限。

## 8. 分階段

| 階段 | 內容 | 大小 |
|---|---|---|
| **P1** | `nc_ncd` 收 `kind=3`／`abi=3`；`nc_plugin` 加 generator open（declare→bind→init→period→fill）；host copy 表；`status fx` 列 generator | ~250 行 |
| **P2** | program 段落 `type:"gen"`（name → table index）＋ engine 查表；mode 可以用 | ~150 行 |
| **P3** | `.nce` 效果 import `nc_gen_fill`（bulk）；generator 共用／refcount；AOT 對比 | 待定 |
