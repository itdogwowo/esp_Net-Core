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
