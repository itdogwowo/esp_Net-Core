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

- OUT region：`bytes = 2 × period`，**唔設固定上限**；唯一約束係
  `2 × period ≤ 模組自己宣告的 mem_bytes`（唔可以超過自己的 linear memory）。
  Host 要 copy 一份入 PSRAM 做 wave table：配唔到 → **明示 skip**（NO_MEM，log 講明），
  唔會 truncate／靜靜用半張表。實際大小由模組自己按需要申請（用家定案：內部點算由佢）。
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
| `period` = 0 或 `2 × period > mem_bytes` | 拒絕（`ERR_SIZE`）|
| `nc_gen_fill` 回非 0／trap | 標 bad，唔會用半張表 |
| program 引用唔存在的 generator | 整個資產拒絕（W log） |
| 舊 firmware 見 `kind=3` | 拒絕（只收 1／2）——向後安全 |

## 7. 已定案（2026-12-03 用家）

1. **表長度**：**唔設固定上限**。內部點運算由模組自己決定；佢開機時按需要申請
   緩衝（`mem_bytes`），host 只驗 `2 × period ≤ mem_bytes`；copy 入 PSRAM 失敗 →
   明示 skip（NO_MEM），唔 truncate、唔用半張表。
2. **program 引用寫法**：`{"type":"gen","name":"…"}`（暫定，實作 P2 前再確認）。
3. **generator 共用**：可以（唯讀表、refcount）；第一階段先做單一引用。
4. **`period` 邊個定**：模組自述（`nc_gen_period`），host 只驗上限（見 1）。

## 8. 分階段

| 階段 | 內容 | 大小 |
|---|---|---|
| **P1** | `nc_ncd` 收 `kind=3`／`abi=3`；`nc_plugin` 加 generator open（declare→bind→init→period→fill）；host copy 表；`status fx` 列 generator | ~250 行 |
| **P2** | program 段落 `type:"gen"`（name → table index）＋ engine 查表；mode 可以用 | ~150 行 |
| **P3** | `.nce` 效果 import `nc_gen_fill`（bulk）；generator 共用／refcount；AOT 對比 | 待定 |

---

## 9. 打包粒度：一個檔案一個模組，定一個檔案多個？

**現況**：`.nce` = 一個檔案一個模組（一個 manifest、一個 payload、一個 kind）；
JSON 效果 = 一個 `effects.json` 可以放多個 entry（`{"effects":[...]}`）。

| 方案 | 好處 | 壞處 | 幾時合適 |
|---|---|---|---|
| **A. 一檔一模組**（現況） | 隔離（壞一個唔影響其他）、刪／換／OTA granular、catalog 用檔名、loader／toolchain 已經係咁 | 檔案多（幾百個細檔） | **v1 建議** |
| **B. 一檔多模組**（bundle） | 檔案少、可以 share 同一份 wasm binary（多 instance）、一個作者一個包 | 容器格式要改（多 manifest entry）、loader 要逐個 instantiate、unload 粒度變粗、錯一個要決定是否整包拒絕 | 檔案數／上傳時間成為問題，或者要 share 大段代碼 |
| **C. 混合** | 平時一檔一 module；需要時 pack 成 bundle | 兩種格式並存，工具／文件要處理兩套 | 將來 |

**建議：v1 用 A（一檔一模組）**，理由：

1. ABI／loader／`ncm_build.py` 已經係一檔一 module；P1／P2 未做，唔好同時加兩種複雜度。
2. **隔離**：一個壞模組 = 一個壞檔；bundle 要諗「其中一個壞，其餘載唔載」。
3. **檔案數唔係問題**：FAT ＋ 增量掃描（FILE_SCAN 每 tick 一個檔）已經係咁設計；
   幾百個 300 B–2 KB 的檔案完全正常。
4. **catalog 簡單**：`.nce` 的 name = 檔名 stem（現況）；bundle 就要 name 去重、
   同一檔案內同名點算。
5. **共享代碼**用 build-time（wat include／同一份原始碼編多個模組），唔使 runtime bundle。

**幾時再諗 B**（任何一條）：
- 檔案數 > 幾百，掃描／上傳時間明顯；
- 多個模組要共享大段代碼（bundle 可以 share 同一份 wasm module binary，多個 instance）；
- 想要「一個作者／一個應用一個包」的發佈單位（例如一個 `.ncp` 包 5 個效果）。

**到時個樣**（先記住，唔做）：容器加一個 bundle 版本＝一個 wasm payload ＋ N 個
manifest entry（每個 name／kind／entry export），loader 逐個 instantiate；
或者一個 wasm 多 export（`effect:rainbow`／`gen:wave`）。兩者都要改 `nc_ncd`／
`nc_plugin`／`ncm_build.py`，所以留到真有需要。

**一條規則**：如果一個 generator **只係一個效果私用**，就唔好獨立成檔——
直接喺效果內部做（或者 build-time include），避免為咗 share 而爆檔案數。

**用家定案（2026-12-03）**：混合方案（A 為主、B 後加）可以接受，**一步一半做**；
但因為已經知道目標，**建立時要為 B 預留空間**，唔好寫死「一個檔一個 module」的假設。
下面 §10 就係預留位。

---

## 10. 為 bundle（一檔多 module）預留的空間

今日只做 A（一檔一 module），但以下幾樣**而家就定好**，將來加 B 唔使重寫：

| 預留位 | 今日 | 將來（bundle） | 為什麼 |
|---|---|---|---|
| manifest `reserved`（v2 header +10，u16） | 寫 **1**（module 數） | `n > 1` = bundle；loader 要讀 module 表 | 舊 loader 忽略呢個欄位 → 向後安全 |
| manifest `version` | 2 | **3** = bundle 容器（header 加 module 表） | 舊 loader 見 version>2 已拒絕 |
| `flags` u16 | 0 | bit15 = bundle table；**未知 bit 要拒絕** | 避免舊 loader 誤讀新格式 |
| 模組名 | 檔名 stem（`.nce`）／meta `name` 優先 | bundle 內每個 module 用 meta `name`，唔靠檔名 | 同一檔多 module 唔會撞名 |
| loader probe | 回 1 個 entry | 回 **N 個 entry**（同一檔多 module） | API 由「單一」改成「list」，今日就寫成 list（n=1） |
| 工具鏈 | `ncm_build.py` 一檔一 module | `--bundle` 把多個 module 打包成一個檔 | 輸出格式變，loader 路徑不變 |

**實作紀律**：
- 今日所有「一個檔」的假設（`probe`、arena 切片、catalog name、`ncm_build`）
  都要寫成「一個檔 → N 個 module」，N 今日 = 1；
- 唔好喺 UI／文件寫死「`.nce` = 一個效果」；寫「一個 `.nce` 可以載 N 個 module
  （今日 N=1）」；
- bundle 的 module 表放邊（header 定 meta）留到做 B 時定，但 `reserved`／
  `version`／`flags` 三個位今日已經預留。

---

## 11. 記憶體：標記類型、fallback、用 `nc_buf`

**用家指示（2026-12-03）**：申請時要標記申請什麼類型；internal 通常有限，
失敗就試 PSRAM；兩邊都失敗就直接無視（skip）。記得用緩衝工具防止打架。

### 11.1 generator 表的兩種做法

| 做法 | 額外 allocation | 幾時用 |
|---|---|---|
| **零拷貝**（建議預設） | **冇**——表留在 guest linear memory，host 用 `nc_plugin` 的 frame 指標直接讀（唯讀） | 表唔需要 internal 加速；最乾淨、冇衝突 |
| **Host 副本** | 2 × period bytes | 引擎要 `uint16_t *`、或者想放 internal 加速 |

### 11.2 要 allocation 時：一律經 `nc_buf`（唯一緩衝工具）

- 名：`gen.<module>`（`NC_BUF_NAME_MAX` 16，撞名會被拒／`nc_buf_find` 察覺）。
- `where`：`NC_BUF_SRAM`（internal）／`NC_BUF_PSRAM`；表係唯讀、唔行 DMA，
  **唔需要 `NC_BUF_DMA`**。
- 由邊來：
  1. 模組自述（可選 export `nc_gen_where()`：0 = PSRAM（預設）、1 = INTERNAL）；
  2. 冇講 → **PSRAM**（表大、唯讀、唔趕）。
- 申請次序：**標記的 class → 另一個 class → 兩邊都失敗就 skip 模組**
  （E log；catalog 標 unavailable；**唔 truncate、唔用半張表**）。
- 好處：`status mem` 的 `buf` 報表見到（`nc_buf_json`）、`NC_BUF_MAX` 防撞名、
  大小／擁有者／generation 有帳；唔會同其他 buffer 靜靜打架。

### 11.3 已知缺口：WAMR 自己的 allocation 唔在 `nc_buf` 帳面

- `nc_plugin_wamr.c` 的 `wamr_alloc()` 已經有同樣的 fallback：
  大塊（≥ `WAMR_SMALL_ALLOC`）先 PSRAM 後 internal；細塊先 internal 後 PSRAM；
  兩邊都唔得交 NULL（WAMR 報錯，loader skip）。
- 但佢係**直接 `heap_caps_aligned_alloc`**，唔經 `nc_buf`／`nc_plan` →
  `status mem` 見唔到、同其他 buffer 爭 heap 時冇帳面。
- 兩個選擇（未定）：
  a. **接受**：WAMR heap 係已知例外，文件寫明；generator 表走零拷貝就唔會再加。
  b. **收編**：WAMR 用 `Alloc_With_Pool`，開機由 `nc_plan`／`nc_buf` 攞一塊
     arena 交俾佢（PSRAM）；咁所有 module 記憶體都入帳，但 pool 用完 = 新模組
     load 唔到（要預留足夠大）。

### 11.4 實作紀律

- generator 表**優先零拷貝**；要 copy 才 `nc_buf`。
- 任何 allocation 都要有 class 標記；失敗 fallback；兩邊都失敗 skip＋大聲講。
- 唔准 raw `heap_caps_malloc` 喺新 code（除非係 WAMR 內部 allocator 呢類已知例外）。

---

## 12. program 引用 generator：四個寫法（完整對照）

**共同前題**：
- generator `my_wave`：`kind=3`、period 256、值域 0..4095。
- 值流效果 = `program`（段落序列）＋播放參數（`step`/`spacing`/`offset`/`speed`/`reverse`）。
- 段落 = 一個產生器 ＋ `end_Time`；`gen` 段的相位照舊用 `F`／`phi`，
  查表 `idx = (phase × period) >> 16`（`phase` 係 16-bit）。

### A. 段落 `type:"gen"`（**建議**）

```json
// effects.json
{
  "version": 1,
  "effects": [
    {
      "name": "wave_r",
      "pixel_n": 600,
      "program": [
        { "type": "gen", "name": "my_wave",
          "F": 16, "phi": 0, "l_max": 4095, "l_lim": 0, "end_Time": 1024 },
        { "type": "keep", "end_Time": 1280 }
      ],
      "step": 1, "spacing": 8, "offset": 0, "speed": 1, "reverse": false
    }
  ]
}
```

```json
// mode
{ "name": "wave", "mapping": "strip", "white": 0, "bright": 100,
  "map": [ { "group": "strip.full", "effect": "wave_r", "write": "r" } ] }
```

- generator 係「其中一段」，可以同 `math_now`／`keep` 混合、一段一個 `F`／`phi`／長度。
- `l_max`／`l_lim` 可選（預設 4095／0）：`v = l_lim + table[idx] × (l_max−l_lim) / 4095`。
- RGB 要三條效果（`wave_r`／`wave_g`／`wave_b`）或者三個 map entry，
  同現有 JSON 模式一樣。

### B. `type:"lut"`（generator 或 inline 值表）

```json
{ "type": "lut", "gen": "my_wave", "F": 16, "phi": 0, "end_Time": 1024 }
```

將來的 inline 表（同一個 type）：

```json
{ "type": "lut", "values": [0, 128, 255, 128, 0], "end_Time": 256 }
```

- 一個 type 同時食「generator 名」同「inline 值表」；UI 統一叫 LUT。
- 代價：`lut` 呢個名對 generator 唔直觀；parser 要分 `gen`／`values` 兩條路。

### C. 效果層 `gen` 快捷（冇 program）

```json
{
  "name": "my_wave_r",
  "pixel_n": 600,
  "gen": "my_wave",
  "step": 1, "spacing": 8, "offset": 0, "speed": 1, "reverse": false
}
```

- 整個效果 = 一個 generator；engine 當一段無限循環（段長 = period）。
- 最省 JSON，但**唔可以混合**多段／多 generator；多一條 schema 路徑。

### D. mode 直接引用（唔經 effects.json）

```json
{ "name": "gen_rgb", "mapping": "strip", "white": 0,
  "map": [ { "group": "strip.full", "gen": "my_wave", "write": "r",
             "F": 16, "spacing": 8 } ] }
```

- 檔案最少（冇 effect 資產）；但繞過「值流效果」層，播放參數要另放
  （map entry 定 mode 頂層），同現有 `map[].effect` 模型唔一致；
  layout／aprog 要為 map entry 直接建表，改動最大。

### 12.1 對照表

| | A `type:"gen"` | B `type:"lut"` | C `effect.gen` | D `map.gen` |
|---|---|---|---|---|
| 表達能力 | 段落之一，可混合、可多段 | 同 A，另加 inline 表 | 單一 generator | 單一 generator |
| 要改 | parser 新 type＋name 解析；engine 多一個 table 指針 | 同 A＋`values` 解析 | parser effect 加 `gen`；engine 特例 | mode parser＋layout 大改 |
| UI | 「波形段：my_wave」 | 「LUT：my_wave／inline(5)」 | 「產生器：my_wave」 | 「群組→產生器」 |
| 檔案 | effects.json＋.nce | 同 A | effects.json＋.nce | 只有 .nce |
| 同現有模型 | ✅ 一致 | ✅ 一致（多一個型態） | ⚠️ 多一條路 | ❌ 唔一致 |
| 建議 | **v1 做** | P2 預留（inline 表） | 可用 A 表達，唔急 | 唔建議 |

### 12.2 建議

1. **v1 用 A**（`{"type":"gen","name":"…"}`）：改動最細、同現有 program／engine 一致、
   可以混合多段。
2. **B 的 `values`（inline LUT）留到 P2**：同一個 `type:"lut"` 可以食 generator 名
   或 inline 表；到時 A 可以保留做別名（`gen` = `lut` + `gen`）。
3. **C 唔急**：`program` 一段 + `end_Time` = period 已經表達得到。
4. **D 唔做**：會令 mode 同 effects.json 兩套模型並存，之後好難收。

