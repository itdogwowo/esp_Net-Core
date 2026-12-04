# 效果目錄與參數：`.nce`／JSON 效果同一份「可用清單」

> **狀態：設計提案（2026-12-03），未實作。** 用家問題：開機應該掃描所有效果、
> 註冊入可用列表；之後用 JSON 使用時，可以輸入什麼數值？參數要固定還是不固定？
> 需不需要 API 查詢，還是由效果自己標記？
>
> 相關：[plugin-unified.md](plugin-unified.md)（ABI v2）、
> [ncm-loader.md](ncm-loader.md)、[behavior-taxonomy.md](behavior-taxonomy.md) §3、
> status §7.554（外置效果實測）。

---

## 1. 現況（2026-12-03）

**掃描有兩次、清單有兩份：**

| 誰 | 掃什麼 | 產出 | 幾時 |
|---|---|---|---|
| paint 的 asset scan | `/data/pixel/effects/`：`effects.json` → `*.json` → `*.nce`（三個載體同一張表，key = name） | `nc_px_asset_tbl_t`（name／kind／pixel_hint／program） | boot B06（paint on_start） |
| ncm 的 `nc_mod_scan_effects()` | `/data/pixel/effects` ＋ `/data/lab/effects`（只 `.nce`） | `nc_mod_scan_t` → 逐個 probe／load | boot（ncm declare）＋ effect task 開始前 |

- 兩份清單**冇合併**：`status ncm.modules` 只有 `.nce`；JSON 效果只在 asset 表，
  冇任何 status／API 睇得到。
- `.nce` 的 px 由 manifest／檔頭帶（`px` 欄），但 v2 之後**唔再用**（px 係 in region）；
  catalog 需要一個可信的 px 提示。

**參數（現在有什麼可以入）：**

| 效果類型 | 參數 |
|---|---|
| JSON（`NC_PX_ASSET_PROGRAM`） | program 欄位（type／F／l_max／l_lim／phi／end_Time／pulse）係**效果定義**，唔係 per-mode 參數；mode 只 map `group → effect + write + range` |
| `.nce`（v2） | **完全冇參數**。只有 `nc_tick(seq, time_us)` 兩個隱式輸入；OUT region 大小決定值數 |
| `.nce`（v0/v1 舊 ABI） | 有 64 B param block（guest offset 32，16 × u32）＋可選 `nce_param(i)`；但 v2 佈局 +32 已經係 region 表，**舊機制同 v2 衝突，冇 host 寫入路徑** |

- `nc_meta`（容器 meta，540 B 二進位）只有 name／desc／usage／requires／provides，
  **冇參數 schema**，亦冇版本位可以加。

**結論**：現在「有哪些效果、每個可以入什麼」只能讀檔案／睇 log；冇 catalog、
冇參數契約。開機掃描係有嘅，但未變成一份「可用列表」。

---

## 2. 定案建議（三個決定）

### 2.1 一份 catalog（開機一次）

- 由 paint 的 asset scan 做**唯一來源**（JSON 同 `.nce` 已經同一張表），
  ncm load 完之後把 `ok／bad／reason／px` 回填（join by name）。
- catalog item：

```json
{ "name": "rainbow_effects", "kind": "nce", "ok": 1,
  "px": 600, "bytes": 431, "params": [ … ] }
```

- 唔另開第三份清單；`status ncm` 保留執行狀態（live／frames／us），
  catalog 係「有咩可以用」。

### 2.2 參數由**效果自己宣告**（唔係全局固定）

> **2026-12-04 更新**：自述唔再用 `nc_params()` export，改成**一個 OUT region**
> （`name_id = 0xFFFE`）：guest 喺 `nc_init()` 寫入、host 喺 open 之後讀一次。
> 原因：guest 靜態資料要固定位址，會同 host 排 region 的區間撞；region 由 host
> 分配就冇呢個問題。格式同實作見
> [nce-plugin-kinds.md](nce-plugin-kinds.md) §14.2。下面保留最初提案。

- **冇固定 global 參數集**。每個效果宣告 0..N 個參數，每個：
  `{name, type, min, max, def}`；type 先收四種：
  `u16`（0..4095，本系統值域）、`i16`、`bool`、`color`（u32 packed 0x00RRGGBB）。
- **schema 由 guest 自己講**：新增可選 export
  `nc_params() -> i32`，回 guest 記憶體指標，指向：

  ```
  +0  count u16, +2  reserved u16
  +4  entry[count] × 16 B：{ name_off u32, type u8, flags u8, def u16,
                              min u32, max u32 }
  ```

  `name_off` = guest linear memory 內一條 NUL-terminated 字串（≤ 15 字）的位移；
  host 讀完之後 copy 入 host 的字串池（唔可以直接引用 guest 指標）。
  好處：同 region 表同一個自描述機制、唔使改 NCM 容器格式、舊模組冇呢個 export
  = 冇參數（天然兼容）。
- **值嘅運送**：效果宣告一個 IN region（`dir=0`、`name_id = 1` 保留做 `params`），
  `bytes = 4 × N`；host 喺 bind 後、每次換場／改參數時寫入
  `u32` little-endian（按 schema 次序）。可選 `nc_param(i)` 通知「第 i 個變了」。
- 唔用 v0/v1 的 +32 param block（同 v2 佈局衝突），亦唔加去容器 meta
  （meta 冇版本位；改格式要另開 block）。

### 2.3 mode JSON 點寫參數

參數係 **per effect instance**（一個 mode 入面同一個效果一個 instance），
所以放喺 mode 的頂層，唔放 map entry：

```json
{
  "version": 1, "name": "rainbow_ext", "mapping": "strip",
  "map": [ { "group": "strip.full", "effect": "rainbow_effects", "write": "rgb" } ],
  "params": {
    "rainbow_effects": { "speed": 96, "hue": 0 }
  }
}
```

- 缺 = 用 schema 的 `def`；越界 = **clamp ＋ W log**（唔好令成個 mode 壞）。
- 未知 name = W log 並忽略（向前兼容：新 firmware 加參數，舊 mode 照跑）。
- 同一個效果喺多個 map entry 出現 → 共用同一組 params（同一個 instance）。

### 2.4 API：`STATUS_GET` 新 key `fx`

> 最終形狀見 §9.1（2026-12-04：加 `mask` slot 遮罩、compact／單項兩種、
> 開機重建唔落 flash）。下面係最初的提案版本。

```
→ {"fx":{"effects":[
     {"name":"rainbow_effects","kind":"nce","ok":1,"px":600,"bytes":431,
      "params":[{"name":"speed","type":"u16","min":1,"max":255,"def":64},
                {"name":"hue","type":"u16","min":0,"max":4095,"def":0}]},
     {"name":"rainbow_r","kind":"json","ok":1,"px":64,"params":[]}]}}
```

- Web UI 用 `fx` 直接砌「可用效果＋可入參數」編輯器；`status ncm` 只睇執行情況。
- 唔另開 0xF0xx（status 已經係現成通道；日後真要分頁再講）。
- 大細：每個效果 ~120 B；10 個 = 1.2 KB，status 2.6 KB 上限夠（超就截＋標 truncated）。

---

## 3. 順帶要修的：開機次序（status §7.554 踩到）

- 現時 paint 喺 ~640 ms build layout，mailbox 要等 ncm 第一次 publish（~670 ms）
  才有大小 → NCE `nv=0`、開機黑，要 0xF06D 再切一次。
- 有咗 catalog 之後：layout 用 catalog 的 `px`（`.nce` = manifest／meta px，
  JSON = `pixel_n`）× 3 做值數，唔再靠 mailbox 大小；mailbox 只係「最新值」，
  第一次 publish 前的值 = 0（黑），但 mode 有效、唔使再切。
- 咁樣 catalog 同時解決「開機可用列表」同「開機 mode 建得成」兩件事。

---

## 4. 分階段

| 階段 | 內容 | 大小 |
|---|---|---|
| **P1** | `status fx`：catalog（name／kind／ok／px／bytes／params=[]）；paint asset scan 加 px hint（`.nce` 用 manifest px）；文件 | ~150 行 |
| **P2** | guest `nc_params()` ＋ params IN region ＋ mode `params` 解析／寫入／clamp ＋ `nc_param` 通知；`rainbow_effects` 加 `speed`／`hue` 做示範 | ~300 行 |
| **P3** | 開機次序：layout 用 catalog px（唔等 mailbox） | ~80 行 |
| **P4** | JSON 效果的參數（program 的 speed／scale 對應）＋ Web UI 編輯器 | 待定 |

每階段都要：host test（schema parse／clamp／寫入順序）＋ 真機（`status fx`、
改 mode params 睇效果變化）＋ 文件。

---

## 5. 未決（要你用家決定）

1. **參數放邊**：效果自己宣告（`nc_params()`，本文建議）vs 容器 meta 加 block
   （要改 NCM 格式，但唔使載入就知）？本文選前者。
2. **型別集合**：`u16／i16／bool／color` 夠唔夠？要唔要 `enum`（有名字的選項）？
3. **越界**：clamp＋W（本文建議）定拒絕成個 mode？
4. **改名／版本**：效果改參數名 = 舊 mode 的 params 被忽略（W）；要唔要
   schema version 令舊 mode 明示失敗？
---

## 6. 契約：一格一格推進，**冇時間**（2026-12-03 用家重申）

- **效果係 frame-stepped**：`nc_tick(seq)` 只有 **frame number**，唔再傳 `time_us`。
  同一個 `seq` ＋同一組 `params` → 同一個輸出（deterministic）；三機同步靠呢個，
  唔可以靠 wall clock。
- **移除 `nc_now_us` import**：guest 拿唔到時間。白名單剩 `nc_print*`／`nc_gpio_*`
  （＋下面 §7 的 bulk math）。
- **節奏**：ncm 由 effect task **每幀叫一次**（50 Hz），唔再係 100 Hz 自由跑。
  （現時 effect task hook 已經係 50 Hz；`period_ms` 只係 standalone 舊路。）
- **現況要改**（未做）：

  | 位 | 現況 |
  |---|---|
  | `nc_mod_abi.h` v2 | `nc_tick(seq, time_us)`（2 個參數） |
  | `nc_plugin_tick_v2` | 傳 `(seq, time_us)` |
  | import 白名單 | 仲有 `nc_now_us` |
  | `rainbow_effects` | 之前用 `time_us >> 13`；**已改** `seq × 3`（一格一格） |

- **ABI 版本**：新 tick 簽名＝**v3**（`abi=3`）；v2 模組仍然載入得（2 參數）
  做過渡，但新模組一律 v3、唔會拿到時間。

## 7. 可以讓效果 IMPORT 的算法（用家問：正弦波等方法好快）

**成本先講清楚**：host import call 實測 **≈2.0–2.4 µs／call**（`api_cost_lab`）。
600 px 逐顆叫一次 sine ＝ 1.2–1.4 ms，等於成個 tick（2.2 ms）一半以上，
**逐顆 call 唔划算**。所以有三個做法：

| 做法 | 成本 | 評語 |
|---|---|---|
| A. 逐顆 call `nc_sin(phase)` | 2 µs × px | ❌ 600 px 已經 1.2 ms，未計 wasm 本身 |
| B. **Bulk fill**（建議） | 1 call ＋ native loop | ✅ 一次過填 N 個值；native 用同一張 sine 表，輸出同內建效果**逐 bit 一樣** |
| C. 共享表（可選） | bind 時 copy 1–2 KB | ✅ guest 自己 lookup，冇 call overhead；代價係 guest 記憶體 |

**建議先做 B 的三個**（API 名暫定）：

```
nc_wave_sin(dst_off, n, phase, step, amp, off)   ; 12-bit sine → u16 值
nc_wave_tri(dst_off, n, phase, step, amp, off)   ; 三角波（平價版）
nc_hsv_fill(dst_off, n, h, s, v, step)           ; HSV → RGB 3 B/px（write:rgb 用）
```

- `dst_off` 係 guest 記憶體位移（通常就係 OUT region），host 直接寫入；
  **唔使 copy 出黎再 copy 入去**。
- 呢啲 import 要版本化（`abi=3` 的 `math=1`）：模組 manifest 寫 `imports: ["math"]`，
  loader 見到唔識就明示拒絕（同 ABI 一樣，唔好靜默）。
- catalog（§2）每項加 `abi`／`imports`，UI 可以講「呢個效果要邊個 API 版本」。

**同 JSON 效果的關係**：JSON program 已經係 native 引擎（sine 表），
所以「想快」其實可以直接用 JSON；`.nce` 的價值係**演算法自由**（狀態機、
自訂 pattern）。bulk fill 係折衷：guest 控制結構，native 做重數學。

## 8. `.nce` 產生波形時的標準參數詞彙（2026-12-03 用家問）

> **⚠ 2026-12-03 收窄**：現階段只做緩衝效果，效果參數只有
> **`pixel_n`／`speed`／`reverse`**（同現有欄位；見 [nce-plugin-kinds.md](nce-plugin-kinds.md) §13）。
> 下面 §8 的 `hue`／`sat`／`shape`／`seed` 係**將來**的 extra，唔喺 E1。

**前題**：循環（play_loop／registry）喺外面已經有，`.nce` 只需要「產生波形時要調嘅數」。
用家觀察：效果好豐富，但多數係**速度**同**顏色**。下面係建議的標準名——效果可以
加自己嘅 extra，但**常用嘅要用同一個名**，UI／自動化才識得砌控制項。

### 8.0 已經由現有機制覆蓋（唔好重複加）

| `.nce` 想加嘅 | 現有機制 | 結論 |
|---|---|---|
| `white`（白色混入） | **mode JSON 的 `white`／`white_mix`**：paint 每幀 `white_mix()`，**所有效果**（`.nce` 都在內）都受 | ❌ 唔好加 |
| `bright`（master 亮度） | 冇 mode-level；JSON 效果用 segment 的 `l_max`／`l_lim`（**只係 JSON**，`.nce` 唔經） | ⚠ 建議加 **mode-level `bright`**（§8.5），`.nce` 唔使自己再做 |
| `l_max`／`l_lim` | JSON program 的 segment 欄位（`.nce` 冇 program） | ❌ 唔搬去 `.nce`；要 master 就用 mode bright |
| `pixel_n`／px | mode/group＋OUT region 大小 | ❌ |
| `write`（r/g/b/rgb）／group／range | mode 的 `map` | ❌ |
| 幀率／loop | `play_loop`／registry／50 fps | ❌ |
| 抖動／bit depth | paint 的 dither＋encode 的 12→8 bit | ❌ |

- 另外 `speed`／`spacing`／`phase`／`reverse` 係 **JSON effect 的 play 欄位**；
  `.nce` 唔經（`cached_vals` 直接回 mailbox 值），所以 `.nce` 要自己嗰幾個。

### 8.1 標準名（wave 類效果）

| 名 | 型別 | 範圍 | 預設 | 意思 | 對照 JSON 效果 |
|---|---|---|---|---|---|
| `speed` | u16 | 0..4095 | 48 | 每幀相位前進幾多（12-bit 一圈 = 4096） | `step`／`speed` |
| `phase` | u16 | 0..4095 | 0 | 起始相位 | `offset`／`phi` |
| `spacing` | u16 | 0..4095 | 7 | 相鄰兩顆燈的相位差（600 px 用 7 ≈ 一圈） | `spacing` |
| `hue` | u16 | 0..4095 | 0 | 色相（0..4095 = 360°） | —（`.nce` 才有） |
| `sat` | u16 | 0..4095 | 4095 | 飽和度 | — |
| `direction` | bool | — | false | 反轉空間次序 | `reverse` |
| `shape` | enum | sin／tri／saw／pulse／square | sin | 波形（可選；冇 = 效果自己定） | `type` |
| `seed` | u32 | 0..2³²−1 | 0 | 隨機效果的種子（deterministic） | — |

- **color**：`hue`／`sat` 由 `.nce` 控制；**亮度交返 mode 的 `bright`**（§8.5）、
  白色交返 mode 的 `white`（§8.0），唔好三處都做。
- **`speed` 單位係「相位」**：12-bit 一圈 = 4096；`speed=48` ≈ 85 幀（1.7 s）一圈。
- **`shape` 係可選**：效果自己寫死波形就唔使宣告；想俾人換波形才加。
  值同 JSON 效果的 type 對齊（sin/tri/saw/pulse/square）。
- 效果可以加 extra（例如 `arms`、`twist`），但**唔好用上面嘅名做第二種意思**。

### 8.2 例子：`rainbow_effects` 的 schema

```
nc_params() → count=4
  { "speed",   u16, 0..4095, def=48   }
  { "spacing", u16, 0..4095, def=7    }
  { "hue",     u16, 0..4095, def=0    }
  { "sat",     u16, 0..4095, def=4095 }
```

mode JSON（亮度／白色喺 mode 一次過）：

```json
"white": 0, "bright": 100,
"params": { "rainbow_effects": { "speed": 60, "spacing": 7 } }
```

### 8.3 為什麼要標準名（而唔係每個效果自創）

1. **UI 自動出控制項**：`status fx` 有 name／type／min／max → slider／color picker／toggle；
   自創名就只可以出一個數字框。
2. **跨效果一致**：同一個 mode 由 `rainbow_effects` 換去 `fire_effects`，
   `speed`／`hue` 照樣有意義。
3. **同 JSON 效果同一個詞彙**：`speed`／`spacing`／`phase` 兩邊都係同一件事。
4. **唔限制自由**：extra 參數照加，標準名只係「呢幾個一定有相同意思」。

### 8.4 夠唔夠？

- 對「速度＋顏色」為主的 wave 效果：**夠**（speed／hue／sat／spacing／phase）。
- 對「多層／多段」效果：加 extra（`arms`、`layers`、`fade`…），機制一樣。
- 對「隨機」效果：`seed` 確保 deterministic（同 seq 一齊）。
- 真正缺嘅係**波形選擇**（`shape` 或者 LUT）；其餘都可以用 extra 補。

### 8.5 建議新增：mode-level `bright`（0..100）

- 位置：mode JSON 頂層（同 `white` 並排）；paint 喺 `white_mix` **之前**乘：
  `canvas = canvas * bright / 100`。
- 好處：JSON 效果（`l_max` 仍然係 segment 波形）同 `.nce` 都用同一個 master 亮度；
  `.nce` 唔使再宣告 `bright`，UI 只需要一個「亮度」slider（mode 級）。
- 預設 100；0 = 全黑（等同 mute）。

---

## 9. 名字 vs ID：邊一層記名（2026-12-04 用家問）

**問題**：slot 表得個位置，要唔要另外把名字記錄下來，定只記 ID 就夠？

**答案：runtime 只記 ID（位置）；名由模組自述、開機重建，唔入 config／flash。**

| 層 | 用咩 | 幾時 | 為什麼 |
|---|---|---|---|
| 模組（`.nce` 二進位） | 名＋type＋min/max/def（`nc_params()`） | build 時 baked | 唯一權威；同 region 表同一個自描述機制 |
| 開機掃描 | `名 → slot` 表 ＋ 目錄 | 開機一次 | 名只在這裡出現；RAM，**唔落 flash** |
| 每幀 tick | `params[slot]` | 50 Hz | 32 B block、零字串、O(1) |
| 設定／UI | 名 | 換場／編輯 | 人同 UI 睇得明 |

- **唔使**喺 wiring／mode／`build.json` 重複寫名：名只有一個來源（模組自述）。
- 標準 6 個 slot 的名由 firmware 內建；extras 的名→slot = **宣告次序**。
- 模組改名／改版 → 重 build、開機重建目錄；舊 mode 的未知名 = W＋忽略（§2.3）。
- 呢個係「名只係 UI 概念，位置才係 runtime 概念」的貫徹：名永遠唔會入
  wasm 熱路徑，亦冇需要持久化的映射表。

### 9.1 開機目錄：寫入 `effects.json` 的 `"catalog"`（2026-12-04 落地）

**取消「RAM 目錄＋`status fx`」**：目錄直接寫返 `effects.json`（同一個檔），
主機／WebMaster／人讀一份檔就知。實作見
[nce-plugin-kinds.md](nce-plugin-kinds.md) §4.1；程式在
`firmware/components/sw/pixel/asset/nc_px_catalog.c`（生成＋文字併入＋寫檔）
＋ `modules/lab/components/test_ncm_action/nc_ncm_boot.c`（時機／ncm 自述接線）。

- **建立**：paint asset scan（`effects.json`→`*.json`→`*.nce`）＋ ncm 載入後的自述。
- **寫入**：只換 `"catalog"` 一個 top-level member；其餘內容（`effects`、`_comment`、
  排版）原封不動。內容冇變 → 唔寫檔（零 flash 磨損）；`.tmp` → rename。
- **時機**：效果器第一次 tick（paint 掃完資產表＋ncm 載入完）；未就緒每 250 ms 重試。
- **安全**：`effects.json` 不存在／壞 JSON → 唔建立、唔覆蓋；paint 對未知 top-level
  member 係 skip，所以加 catalog 唔影響載入。
- **格式**：每個效果一條 `{name, kind, ok?, keys[], params[]}`；
  `params` = `{slot,key,type,min,max,def}`（標準 6 個由 firmware 內建，之後接 extras）。
  完整的實際樣本（真機 9 個效果）見 nce-plugin-kinds §4.1。
- **示範（`examples`）**：catalog 內附兩個模板（唔會被載入）：
  `generator` = program 段落（`type` = 產生器名＋`exKey*` extras），
  `effect` = 效果 entry（`exKey*` extras、`color` 用 ID）。`exKey*` 係佔位名。
- **字典表**：`keys` 陣列就係「名 → slot」的字典（次序 = slot 次序）。用戶 JSON
  用名、runtime 只存 slot（ID）——名本身冇次序，所以目錄要保存這份次序表。
- **成員意義**：`_comment` = 純說明（parser 忽略）；`version` = catalog **格式**版本
  （同 ABI／params schema 無關）；`n` = 效果總數（= `effects` 長度）；詳見
  [nce-plugin-kinds.md](nce-plugin-kinds.md) §4.1。
- **slot 數可變**：params block 係 `count u8` ＋ slots（最多 255），唔再固定 16；
  catalog 會列出全部（host 動態配置，冇上限截斷）。
- **顏色用 ID**：`type: "color"` 的值 = **顏色表 ID（u16）**，唔係 packed RGB；
  顏色表格式將來再定（DATA，一個檔多色，同 effects 一樣係可編輯資產）。
  設計的 slot／type 已經存得落，唔使改 params block。
- **示範效果**：`pulse_effects`（extras `freq`／`width`）＋ `rainbow_effects`（`hue`）——
  兩個 `.nce` 的 keys 都會出現在目錄。

**真機要注意（已踩）**：FatFS 的 `f_rename` 唔會覆蓋既有檔，直接
`rename(tmp, effects.json)` 會回 `FR_EXIST` → 寫入失敗。解法：收到 `EEXIST` 時
先 `remove(path)` 再 rename（窗口幾 ms，比寫半截檔好）。
