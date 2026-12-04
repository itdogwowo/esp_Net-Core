# `.nce` 插件兩種身份：效果（effect）與數值產生器（generator）

> **狀態：設計提案（2026-12-03），未實作。** 用家：`.nce` 要兼容兩種東西——
> ① 效果（最終輸出係緩衝）；② 算法（數值產生器，輸入→一個值）。
> 插件要喺容器入面**標記自己係邊種**，然後兩邊都可以用。
>
> **⚠ 2026-12-03 用家收窄範圍：暫時只做 `kind=2`（緩衝效果）；`kind=3` 產生器
> 延後，算法只做「可以被效果 import」的 host 函數，唔做獨立插件。**
> 本文 §1–§12 保留做將來設計；現階段實作見 §13。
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

### 4.1 catalog（開機掃描後寫入 effects.json）

**落地（2026-12-04）**：paint 的 asset scan（`effects.json`→`*.json`→`*.nce`）＋ ncm 載入
後的 `.nce` 自述 → 生成目錄，**寫入 `/data/pixel/effects/effects.json` 的 `"catalog"` member**。
主機／WebMaster／人讀一份檔就知「有咩效果、各自食咩 key」，唔使另開 API。

- 寫入紀律：**只換 `"catalog"` 一個 member**（文字拼接；其餘內容／排版原封不動）；
  內容冇變 → **唔寫檔**（開機零 flash 磨損）；`.tmp` → rename。FatFS 的 `f_rename`
  唔會覆蓋既有檔（`FR_EXIST`）→ 收到 `EEXIST` 時先 `remove` 再 rename（真機實測）。
- **預設係空**：每個 project 的 seed `effects.json` 帶一個
  `"catalog": {"version":1,"n":0,"effects":[]}` 空殼（= 未掃描）。
  裝置開機掃描後**按掃描次序**填充（`effects.json` 的 `"effects"` 陣列次序 →
  `*.json` 檔名排序 → `*.nce` 檔名排序）；用戶自己寫的效果放 `"effects"` 陣列，
  catalog 係生成物、唔使手改。
- 生成時機：效果器第一次 tick（paint 掃完資產表＋ncm 載入完才做）；未就緒每 250 ms 重試。
- paint 的 asset parser 對未知 top-level member 係 skip，所以加 catalog 唔影響載入。

```json
"catalog": {
  "_comment": "開機掃描後自動生成；手改會被下次開機覆蓋",
  "version": 1,
  "n": 9,
  "effects": [
    {"name": "breath_r", "kind": "json", "keys": [], "params": []},
    {"name": "pulse_effects", "kind": "nce", "ok": 1,
     "keys": ["pixel_n", "speed", "reverse", "step", "spacing", "offset", "freq", "width"],
     "params": [
       {"slot": 6, "key": "freq", "type": "u16", "min": 1, "max": 16, "def": 4},
       {"slot": 7, "key": "width", "type": "u16", "min": 1, "max": 2048, "def": 1024}]}
  ],
  "examples": {
    "generator": {"type": "my_gen", "F": 10, "l_max": 384, "l_lim": 0, "phi": 0,
                  "end_Time": 160, "exKey1": 123, "exKey2": 123, "exKey3": 123},
    "effect": {"id": 1, "name": "e_EXAMPLE", "pixel_n": 64,
               "program": [{"type": "math_now", "F": 10, "l_max": 384, "l_lim": 0,
                            "phi": 0, "end_Time": 160}],
               "color": 3, "exKey1": 123, "exKey2": 123, "exKey3": 123,
               "step": 1, "spacing": 0, "offset": 0, "speed": 1, "reverse": false}
  }
}
```

- `keys` = 扁平 key 清單（人／UI 快速睇）；`params` = 完整 `{slot,key,type,min,max,def}`。

**成員意思**

| member | 意思 | 邊個維護 |
|---|---|---|
| `_comment` | **純說明字串**（專案慣例：所有 JSON 的 `_comment` 都只係俾人睇，parser／載入器一律忽略）。內容講明係生成物、手改會被下次開機覆蓋 | 生成器 |
| `version` | **catalog 格式版本**（今日 1）。catalog 結構改動（新增／改名 member）才 +1；同模組 ABI（`abi:2`）／params schema 版本（`NC_MOD_PARAMS_SCHEMA_VER`）**無關** | 生成器 |
| `n` | 今次掃到的**效果總數**（= `effects` 陣列長度）。現時 9 = 7 個 JSON program（`breath_r/g/b`、`rainbow_r/g/b`、`breathe`）＋ 2 個 `.nce`（`pulse_effects`、`rainbow_effects`）。係摘要，唔使數 array | 生成器 |
| `effects[]` | 逐個效果一條：`name`、`kind`（`json`／`nce`）、`ok`（可執行？）、`px`（輸出值數，未知 = 唔出）、`keys`（字典表，次序 = slot）、`params[]`（完整範圍） | 生成器 |
| `examples` | 示範模板（generator 段落／effect entry），**唔會被載入** | 生成器（固定文字） |

- **`examples` = 示範（唔會被載入）**：`generator` 係 program 段落（`type` = 產生器名，
  `exKey*` = 該產生器自述的 extras）；`effect` 係效果 entry（`exKey*` = 效果自述的
  extras）。`exKey*` 係佔位名，唔係真 key。
- **color 用 ID**：`color` 型別的值 = **顏色表 ID（u16）**，唔係 packed RGB；
  顏色表格式將來再定（DATA，一個檔多色），效果／catalog 只存 ID。
- 標準 6 個 slot（pixel_n／speed／reverse／step／spacing／offset）由 firmware 內建，
  extras 由 `nc_params()` 自述、接喺 slot 6..。
- JSON program 效果：`keys`／`params` 空（今日冇 runtime 參數）。
- **`status fx` 唔再需要**：檔案本身就是目錄。
- 示範效果：`pulse_effects`（extras：`freq`／`width`）＋ `rainbow_effects`（`hue`）。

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

## 12. program 引用產生器：`type` 就係產生器名

**定案（2026-12-03 用家）**：段落個 `type` 已經係「數值產生器名稱」，
**唔需要另一個 `name` 欄位**。內建（`math_now`…）同外掛（`.nce` kind=3）
用同一個 namespace、同一個寫法。

```json
{
  "name": "wave_r",
  "pixel_n": 600,
  "program": [
    { "type": "math_now", "F": 10, "l_max": 384,  "l_lim": 0, "phi": 1365, "end_Time": 160 },
    { "type": "my_wave",  "F": 16, "l_max": 4095, "l_lim": 0, "phi": 0,    "end_Time": 1024 },
    { "type": "keep",                                                        "end_Time": 1280 }
  ],
  "step": 1, "spacing": 8, "offset": 0, "speed": 1, "reverse": false
}
```

- **六個內建名**（固定）：`math_now`／`square_wave_now`／`pulse_wave`／`pulse`／
  `keep`／`starter`。
- **外掛名**：`.nce`（kind=3）的 generator 名（檔名 stem；meta 有 `name` 就用 meta）。
  catalog（`status fx`）會列出。
- **同名規則**：內建名保留；外掛唔可以叫 `math_now` 等（loader 明示拒絕），
  咁 built-in 永遠穩定。
- **未知 `type`** → 整個資產拒絕（同今日一樣，唔會靜靜當 keep）。
- **參數跟產生器**：`F`／`phi`／`l_max`／`l_lim`／`end_Time`；`pulse` 只對
  pulse 型有意義。外掛 generator 用同一組：`F` 控速度、`phi` 相位、
  `end_Time` 段長、`l_max`／`l_lim` 縮放。
- **將來 inline LUT**：`{"type":"lut","values":[...],"end_Time":...}`——
  即係多一個內建產生器，`values` 係它的參數，唔使成套新格式。

### 12.1 為什麼唔要 `{"type":"gen","name":…}`

- 多一個 `name` 欄位 = 同 `type` 重複；`type` 本身已經係 discriminator。
- `{"type":"my_wave"}` 同 `{"type":"math_now"}` 完全一致——內建／外掛同一個寫法。
- 舊 parser 見到未知 `type` 會拒絕（明示），所以舊 firmware 唔會誤讀新 generator。

### 12.2 實作（P2）

- `parse_seg()`：`type` 字串先用內建表查；查唔到就查 generator catalog（name → table）。
- `nc_px_prog_seg_t`：加 `const uint16_t *lut`（generator 表指針）＋ `period`；
  內建類型 `lut = NULL`（照舊用 sin/square 公式）。
- `value_at()`：`lut != NULL` 時 `v = lut[(phase × period) >> 16]`，之後照
  `l_max`／`l_lim` 縮放；其餘路徑不變。
- 熱路徑仍然係「查表＋加減」，零 call、零 WAMR。

---

## 13. 2026-12-03 收窄：只做緩衝效果；算法只做 import

**用家定案**：暫時唔處理算法插件，只讓算法「可以被效果 import」；
先處理**緩衝（效果）**。緩衝容易定義：輸出就係一堆值，只需要控制
**長度、速度、方向**。

### 13.1 做乜、唔做乜

| 做 | 唔做（延後） |
|---|---|
| `.nce` `kind=2` 效果（緩衝輸出） | `.nce` `kind=3` 產生器插件 |
| 效果參數：**現有欄位** `pixel_n`／`speed`／`reverse`（＋`step`／`spacing`／`offset`） | program 段落引用外掛 generator（`type` = 外掛名） |
| mode JSON 傳效果參數 | bundle（一檔多 module） |
| `status fx` 列效果＋參數 | 算法 catalog、算法共用／refcount |
| host **import 函數**（算法）俾效果 call | AOT 對比 |

### 13.2 緩衝效果參數：**用返現有欄位，唔好發明新名**

用家指正（2026-12-03）：大部分功能**已經有**——
「長度」就係 `pixel_n`、「方向」就係 `reverse`、「速度」就係 `speed`；
唔應該另外叫 `length`／`direction`。

| 現有欄位 | 意思 | `.nce` 效果點理解 |
|---|---|---|
| `pixel_n` | **輸出值的長度**（效果自己計） | 效果輸出幾個 value；**同申請的記憶體（`mem_bytes`／OUT region）冇關係** |
| `speed` | 幾多幀行一步 | 已有 |
| `reverse` | 方向（false 正向／true 反向） | 已有 |
| `step` | 每幀相位前進 | 已有 |
| `spacing` | 空間相位差 | 已有 |
| `offset` | 起始相位 | 已有 |

- **`pixel_n` 係輸出緩衝區的長度，唔係輸入**：效果可能仲需要其他緩衝／數值
  （input／scratch），那些由效果自己申請（`mem_bytes`），同 `pixel_n` 無關。
  所以 host **唔會**用 `pixel_n` 去計 allocation；allocation 只跟模組自己報的
  `mem_bytes`（同 §11 的 class／fallback 規則）。
- 顏色、`shape`、`seed`、`white`、`bright` 全部延後；`white` 仍然由 mode 做。
- host 只負責把這組欄位**原值**交給效果（效果自己決定點用）；host 唔會
  再用佢哋去 reinterpret 效果輸出（除非將來明確講明）。

#### 13.2.1 已實作（E1，2026-12-03）

- **params block**：效果喺 `nc_declare()` 宣告一個 IN region
  （`name_id = 0xFFFF`、bytes = 2 + 2×count）；host 喺 bind 後寫 header＋預設值
  （slot 由 0 起，count 由 host 按 schema 寫；2026-12-04 改可變長度，見 §14.1）。
  - slot 0 `pixel_n`、1 `speed`、2 `reverse`、3 `step`、4 `spacing`、5 `offset`。
  - 預設值（load 時）：`speed=1`、`reverse=0`、`step=1`、`spacing=0`、`offset=0`、
    `pixel_n` = manifest px（v2 暫時 0）。
- **mode JSON** 頂層：
  ```json
  "params": { "rainbow_effects": { "speed": 3 } }
  ```
  paint 喺換場時經 `nc_px_effect_set_params_hook()` 交俾 ncm；
  ncm 未載入就先排隊，`ncm_effect_load` 後補套。
- **`status ncm`** 每個模組多一個 `"p":[pixel_n,speed,reverse,step,spacing,offset]`，
  可以直接睇到 host 寫咗乜。
- **示範**：`rainbow_effects.nce` 讀 slot 1（speed）做 hue step、
  slot 2（reverse）反轉空間次序。
- **真機驗證**（COM29、tests 映像 `0xee0b0`）：
  mode `rainbow_ext` 帶 `params.speed=3` → `status ncm` 見到
  `"p":[0,3,0,1,0,0]`；`.nce` live、`bad 0`、tick 2.34 ms。
- **未做**：`nc_params()` extras schema、slot 6..15、`status fx` catalog、
  `nc_param(i)` 通知、模式層 `bright`。

### 13.3 算法：只做 import

- 算法係 **host 函數**（native，快），效果喺 wasm 內 call：
  - 例：`nc_wave_sin(dst_off, n, phase, step, amp, off)`（bulk fill）、
    `nc_wave_tri(...)`、`nc_hsv_fill(...)`。
- 唔會出現喺 catalog、唔可以被 mode 選中、唔會獨立載入；
  只係效果內部用嘅工具。
- 版本化：manifest 寫 `imports:["math1"]`；loader 唔識就**明示拒絕**。

### 13.4 分階段（收窄後）

| 階段 | 內容 | 大小 |
|---|---|---|
| **E1** | `.nce` 效果參數（`pixel_n`／`speed`／`reverse`，同現有欄位）＋ `nc_params()` schema ＋ mode `params` ＋ `status fx`（只列效果） | ~250 行 |
| **E2** | 算法 import（bulk fill：sin／tri／hsv）＋版本檢查＋文件 | ~150 行 |
| **E3**（延後） | `kind=3` 產生器、program 外掛 `type`、bundle | 見 §1–§12 |

---

## 14. 參數傳輸：固定位置（slot）＋自述 KEY

**用家問**：要唔要預留空位，讓效果按需要喺指定位置收數值？之後按位置收而唔係按 KEY，
會唔會容易處理？定係有方法自己宣告有咩 KEY 可以入？

**答案：兩個都要，但分工唔同。**

| 層 | 用邊種 | 幾時 | 為什麼 |
|---|---|---|---|
| **設定／UI**（mode JSON、`status fx`） | **KEY**（名） | 換場、改參數、UI 顯示 | 人睇得明；唔使記位置 |
| **Runtime**（效果 tick 內） | **位置**（slot） | 每幀讀 | wasm 內冇 string parse；最快、最簡單 |

### 14.1 params block v2：可變長度（u8 count ＋ slots）

**2026-12-04 用家定案**：slot 數唔再固定 16（32 B）；用一個 **8-bit 記錄**
（255 個 slot 非常充足）。同時分開「儲存方法」同「理解方法」：

- **runtime／壓縮**：只存 **slot（位置 = 次序）**，效果 tick 內 O(1)；
- **用戶看的 JSON**：係 key（名），本身**冇次序** → 所以另存一份**字典表**
  記錄次序（catalog 的 `keys` 陣列，次序 = slot 次序）；載入時用名 → slot。

block 佈局（效果宣告一個 IN region、name_id = 0xFFFF）：

```
+0  count u8       總 slot 數（≥ 6；通常 = 6 + extras 數，最多 255）
+1  version u8     = 0
+2  slot[count]    u16 × count
region bytes = 2 + 2 × count（效果自己宣告；count 由 host 按 schema 寫）
```

| slot | 用途 |
|---|---|
| 0 | pixel_n（0..65535；輸出值的長度） |
| 1 | speed（12-bit 值域） |
| 2 | reverse（0 = 正向、1 = 反向） |
| 3 | step（12-bit） |
| 4 | spacing（12-bit） |
| 5 | offset（12-bit） |
| 6..count-1 | extras：**次序 = 效果自述的 schema 次序**（效果自己註冊） |

- **標準 slot 固定**：每個效果都有，唔使自己宣告；host 直接填。
- **extras**：效果用 `nc_params()` 宣告 `{name, type, min, max, def}`；
  host 按宣告次序放入 slot 6、7、…
- 效果 tick 內用固定 offset 讀：`params[1]` = speed、`params[6]` = 第一個 extra。
- 冇用到的 slot = 0／default；`count` 由 host 寫入 header（效果自己知 layout）。
- **上限 255**（u8 極限）；demo 現在只用 7／8 個 slot（region 16／18 B）。
- **將來要大過 16-bit 的 extra**（`u32`／`seed`）：schema 的 `type` 話俾 host 知，
  host 俾佢**兩個連續 slot**（u32 = 2 × u16），block 唔使加大。
  `color` 唔行這條：顏色用**ID（u16）**，指向將來的顏色表格式（DATA，一個檔多色）。
- 為什麼唔 pack 12-bit：省唔到幾多，但 wasm 讀取／對齊更煩；u16 對齊最簡單。
- 2026-12-03 的固定 32 B（16 slot）版本已淘汰；demo `.nce` 已重 build。
- **冇「保留位」**：原本 6–7 想留給將來標準欄位，但冇具體用途；
  真係要加標準欄位就開 params block v2（或者由 module 自己宣告），
  唔用投機保留位（用家 2026-12-03 指正）。

### 14.2 自述 KEY：schema region（`0xFFFE`）

**2026-12-04 改成「region 自述」**（原本想用 `nc_params()` export）：

| 方案 | 問題 |
|---|---|
| `nc_params()` export 回 guest 指標 | 表同字串要有**固定 guest 位址**；但 v2 的 data region 由 host 喺 `[160, data_end)` 排，guest bind 之前唔知 `data_end`——硬編位址會同 host 排位撞 |
| **OUT region（定案）** | host 當普通 region 分配 offset；guest 喺 `nc_init()`（bind 之後）用 offset 寫入；host 喺 open（init 之後）讀一次 |

模組喺 `nc_declare()` 宣告一個 **OUT region**：`name_id = 0xFFFE`、`bytes ≥ 4`；
喺 `nc_init()` 寫入（**2026-12-04 精簡 v1**：entry 16 → 9 B）：

```
+0  count u16        0..249
+2  version u16      = 1（舊 16 B 格式係 0，已淘汰 → 明示拒絕）
+4  entry[count] × 9 B：{ name_off u16（region 相對）、min u16、max u16、
                          def u16、type u8 }
... NUL-terminated ASCII 名（1..15 字）
```

- 次序 = slot 次序：entry i → slot `6+i`。
- host 喺 load 時讀一次：驗名／type／範圍、建 `name → slot` 表、寫 defaults；
  **之後唔再信 guest 指標**（copy 入 host 的動態 `pdef` array）。
- 壞 schema（名太長／重複／用標準名／def 越界／type high bits 非 0／version 錯）
  → **模組標 bad**，唔係靜默半套。
- 標準名（pixel_n／speed／reverse／step／spacing／offset）唔可以重複宣告。
- 點解唔放容器 manifest：manifest 冇版本位；schema 係「模組行為」的一部分，
  放 wasm 內同 region 表同一個自描述機制，重 build 就一致。
- 今日只支援 `u16`／`i16`／`bool`／`color`（單 slot）；`color` 的值 = **顏色表 ID**
  （u16，唔係 packed RGB；顏色表格式將來再定）。`u32` 要佔兩個 slot、`def` 要 u32
  → 留 schema v2。
- 精簡效果（真機實測）：schema region rainbow 24 → **17 B**、pulse 47 → **33 B**；
  `.nce` 檔案 677 → **659 B**、756 → **728 B**（wasm code 佔多數，省的主要係自述資料）。

**名唔會入 runtime，亦唔會寫入 config／flash**（2026-12-04 定案）：

| 層 | 記咩 | 存喺邊 |
|---|---|---|
| 模組二進位 | 名＋type＋min/max/def（自述） | guest 記憶體，編譯時 baked（唯一權威） |
| 開機／load | `名 → slot` 表＋目錄 | host RAM，掃描時建一次，**唔落 flash** |
| 每幀 tick | 只有 slot（`u16` 位置） | params block（`2 + 2×count` B） |
| 設定／UI | 名 | mode JSON／`status fx`，即時查表 |

- 標準 slot 0..5 的名由 firmware 內建（`nc_mod_set_param()` 的 `k_std[]`）；
  模組唔可以重複宣告這 6 個名。
- extras 的名→slot 映射 = **宣告次序**（第 1 個 extra = slot 6、第 2 個 = 7…），
  所以 host 只需要記 slot；名只係俾人同 UI 睇。
- **JSON 儲存 → 字典表**：用戶寫嘅係 key（名），JSON object 本身冇次序 →
  catalog 的 `keys` 陣列就係**字典表**（次序 = slot 次序）；載入時用名查 slot。
- 咁就冇「名 ↔ 位置」的持久設定要維護：模組改版／改名，重 build 就係新真相。

### 14.3 為什麼唔全部用 KEY？

- wasm 內要 parse 字串／查字典 → 慢、複雜、易錯；
- runtime 每幀都要讀 → 位置係 O(1)；
- KEY 只需要喺「設定」同「顯示」用，唔需要入熱路徑。

### 14.4 為什麼唔全部用位置？

- 效果自己發明的 extra，UI 唔知係咩、範圍幾多 → 一定要有 KEY 描述；
- 冇 KEY 就冇得驗證（min/max/type）同出 UI。

### 14.5 其他方法（可以唔用固定 block）

| 方法 | 評語 |
|---|---|
| Guest 宣告一個 IN region（名 `params`） | 同固定 block 一樣，但 layout 由 region 決定；好處係唔使改 v2 佈局，壞處係多一層 region 解析 |
| Host 逐個 `nc_param(i, value)` call | 每個 ≈2 µs；3–8 個參數都可以，但多參數就慢，而且仍然係位置 |
| JSON blob（名＋值）入 guest | 最靈活但最慢、最複雜；唔建議 |

**建議**：用 §14.1 的 slot block（可變長度、最簡單、最快），region 方式留做備選。

### 14.6 未決 → 已定案（2026-12-04）

1. slot 數**唔固定 16**：`count u8` ＋ slots（最多 255）；2026-12-04 用家定案。
2. `pixel_n` 固定 slot 0（所有效果都要）。
3. 標準 slot **唔加** `white`／`bright`：`white` 已係 mode 級；`bright` 建議做
   mode 級（0..100，未實作）。
4. 冇宣告 schema region = 只用標準 slot，接受。
5. 名唔持久化：只喺模組自述表 ＋ 開機目錄；runtime 只有 slot（§14.2）。
