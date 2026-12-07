# 統一狀態格式：`NCSTATE`（state manager 唯一格式）

> 2026-11-26。用家定案：
> 1. **全部統一一個格式＋內部自描述**；
> 2. **pixel 系列例外**——佢可以保留自己一個格式（layout 大表）；
> 3. **state manager 只有一個格式**；
> 4. magic **唔加版本數字**（`"NCSTATE1"` 個 `1` 係我加錯；版本放 header `ver`）。
> 5. 檔名用 **`state.ncst`**（短、清楚；格式名仍然係 `NCSTATE`，magic 唔變）。

---

## 1. 定案（**一個信封、三個 magic**；冇第四個格式）

| 用途 | 檔案 | magic（8 byte ASCII） | 內容 |
|---|---|---|---|
| **狀態／設定值**（派生） | `/data/cache/state.ncst` | `"NCSTATE"`＋`\0` | 所有 unit／裝置嘅值（sparse、self-describing） |
| **權威用家 DB**（2026-12-07） | `/data/cache/store.ncst` | `"NCSTORE"`＋`\0` | WiFi 憑證等**唔可以重建**嘅資料（key 空間 `0x0E……`） |
| **pixel layout 快取**（例外） | `/pixel/cache/<key>.layout` | `"NCLAYOUT"` | 編譯後嘅大 binary 表（aprog／job／runs） |

- **格式仍然只有一個（NCSTATE 信封＋TLV record）**；`NCSTORE` 只係換了 magic，
  header／record／varint／CRC 全部一樣，所以**同一個 codec**（`nc_state_blob_*_as`）讀寫。
  身份由檔頭 magic 決定 —— reader 唔會靠檔名或目錄猜，亦唔會靜靜讀錯格式。
- **為什麼要多一個 magic 而唔係直接寫入 NCSTATE**：`NCSTATE` 住 `/data/cache`，
  設計上**可以全刪、可以重生**；但 WiFi 密碼刪了就冇，唔可以同 cache 同歸於盡。
  分開 magic ＋ 分開檔（`/data/cache/store.ncst` 係 cache 目錄裡唯一唔可以刪的檔）
  ＝ 清理策略靠目錄／檔名，唔靠猜內容。
- 之前提過嘅 `NCB2`／`NCC2`／`PXA2`／`NCS1`／`NCLT` **全部作廢**，
  只喺文件保留一行「作廢」防撞名。
- **為什麼 magic 唔加 `1`**：版本係 header 嘅 `ver u16`（NCSTATE 現時 =2；NCSTORE 亦寫 2）負責；
  名字要保持穩定，咁 hexdump 見到 `"NCSTATE"`／`"NCSTORE"` 就知係咩，唔會隨版本改名。

---

## 1.5 全專案「儲存格式」一覽（唔好同狀態格式撈亂）

「格式多」多數係**人寫嘅 config JSON 有 6 款結構**，唔係 machine state 有 6 款：

| 類 | 檔案／格式 | 結構／形狀 | 邊個處理 | 權威／快取 |
|---|---|---|---|---|
| 人改 config | `system.json` | `nc4.links[]／routes[]`、sys 值 | `nc_cfg_apply_system()`；schema 76 key（4 value／72 struct） | **L1 真相（最高 FAT live）** |
| 人改 config | `hardware.json` | `ETH／SDIO／PIN／PWM／UART／I80／SPI` 等段 | `nc_cfg_apply_hardware()`；schema 197 key（12 value／185 struct） | 同上 |
| 人改 config | `driver.json` | `LED` 段＋其他 device 段 | `apply_devices()`；schema 10 key（全 value） | 同上；只有 LED 有 driver |
| 人改 config | `tasks.json` | `tasks[]`（level／affinity） | `nc_cfg_apply_tasks()`；**唔入 schema**（動態 key） | 任務管理器直接讀 |
| 人改 config | `resources.json` | `resources[]`（provide／need） | `nc_cfg_apply_resources()`；**唔入 schema** | 直接讀 |
| 人改 config | `network.json` | `wifi.*`（＋未實作 lan） | `nc_wifi.c` 自己讀；schema 3 key（全 struct） | 直接讀 |
| 人改 pixel 內容 | `effects／map／modes／registry.json` | 四層 pixel JSON（program／group+sel／mode／list） | `nc_px_*` 掃描／編譯；**唔入 config schema** | pixel 自己的 `NCLAYOUT` 快取 |
| **狀態值（machine）** | `/data/cache/state.ncst` | **NCSTATE**：header＋TLV record（varint） | `nc_state_*` | 派生快取；可由 JSON 重建 |
| **layout 快取（machine）** | `/pixel/cache/<key>.layout` | **NCLAYOUT**：aprog／job／runs | `nc_px_layout_*` | 純快取；刪咗自動重建 |
| **權威用家資料（machine）** | `/data/cache/store.ncst` | **NCSTORE**：同 NCSTATE 信封、key 空間 `0x0E` | `nc_db_*`／`nc_cred_*` | **權威；唔可以重建**（只可以由 API 改） |
| 檔案索引（machine） | `/data/cache/manifest.ncst` | **NCMANIF**：逐筆 path＋size＋CRC | `nc_manif_*` | 快取（可重建，見 §14） |
| 模式目錄（machine） | `/data/cache/modes.ncst` | **NCMODES**：id／名 | `nc_modes_*` | 快取（見 §14.1） |
| 名快取（machine） | `/pixel/cache/names.ncc` | **NCNAMES**：`magic|ver|flags|count|len|crc`＋字串表 | `nc_px_name_dict.c` | 純快取；效果名 → id |
| 模組容器 | `.nct`／`.nce` | manifest v1＋binary | `nc_mod`／`ncm` 工具 | 外掛任務／效果 |
| 固件／分區 | `.bin`／`partitions.csv`／NVS | OTA image／build-time 分區／舊 NVS 世代 | `ota.py`／`make.py`／`nc_state.c`（v1） | 燒錄／build |

> 一句：**狀態信封只有一個、三個 magic（NCSTATE／NCSTORE／NCLAYOUT）**；
> 另外三個 machine 快取各自一個 magic（NCMANIF／NCMODES／NCNAMES，見 §6）；
> 6 款 JSON 係人寫輸入，靠 schema registry（4 款）＋逐個 parser（tasks／resources／
> network）理解。
> 各 JSON 的結構／欄位語義見 [`config-layers.md`](config-layers.md)、
> [`driver-config.md`](../02_guides/driver-config.md)；值會佔幾多見
> [`state-storage-budget.md`](state-storage-budget.md)。

---

## 2. `NCSTATE` 佈局（內部自描述）

### Header（30 B，固定；ver 2）

```text
offset  size  field
0       8     magic = "NCSTATE\0"
8       2     ver        （=2；格式版本，改 schema 就用 file_fp 失效，唔使 bump）
10      2     flags      （低 8 bit = 造檔時讀到幾個 config 檔；0 = 全部缺檔）
12      2     count      （record 數）
14      4     file_fp    （config bytes 的 CRC32 ＋ schema 版本 → 開機快路徑守門）
18      4     src_hash   （值集的 CRC32，唔係 JSON bytes；判斷「值有冇變」）
22      4     payload_len
26      4     payload_crc（payload CRC32）
```

> **ver 1（26 B）**：冇 `file_fp`，`src_hash`／`payload_len`／`payload_crc` 各前移 4 B。
> firmware 只寫 ver 2；舊 ver 1 cache 會當「唔夾」→ 由 L1 JSON 重生一次（cache 係派生，
> 冇資料損失）。web 檢視器（`ncbin.py`）兩種都讀，`.bak` 可能仍然係 ver 1。

### 兩個 CRC，唔同用途（2026-12-07 定案）

| | 計法 | 用途 | 幾時失效 |
|---|---|---|---|
| `file_fp` | `crc32("名\0"+raw bytes)` 逐個 config 檔（`nc_cfg` 開機讀檔時累計）＋`NC_STATE_KEYS_VERSION` | **快路徑**：一樣就完全唔 `build_records`，直接讀快取 | 任何 config 檔內容／檔名／數量變、schema 版本變 |
| `src_hash` | `nc_state_blob_rec_crc()`：record 序列的 canonical 編碼（type＋key＋len＋value） | 判斷「**值**有冇變」：一樣＝cache 贏（保留 override）、唔使重寫盤 | 真係改到有 key 的值（改 `_comment`／排版唔算） |

> 為什麼要兩個：`file_fp` 便宜（開機本來就要讀 JSON）而且寧緊勿鬆；但佢太緊
> （改個註解就變），所以**唔可以**用佢決定「重建」。用佢決定「唔使重建」就最好。
> 反過來 `src_hash` 太鬆（新增 key 但值一樣唔會變），唔可以單靠佢做快路徑。

### Record（自描述，逐筆）

```text
type   u8      1=無號整數  2=有號整數  3=bytes/字串  4=bool
key    varint  schema 嘅 key id
len    varint  value 佔幾多 byte
value  ...     （varint／zigzag／raw bytes）
```

**自描述嘅意思**：
- reader 淨係靠 `type + len` 就知點解讀同**跳過唔識嘅欄位**（向前兼容）；
- schema 表（id→名／型別／範圍／預設）只係**加速同驗證**，唔係唯一解讀途徑；
  schema 版本舊咗都唔會讀錯，只會「唔識就跳過」；
- 唔存長路徑名（`"hardware.i80.0.wr"`），只存 `u32 id`（varint 3 B），慳位。

### 例：Matrix 的 9 筆 record（hexdump）

```text
4e 43 53 54 41 54 45 00    "NCSTATE\0"
02 00 05 00 09 00           ver=2 flags=5（讀到 5 個 config 檔）count=9
... file_fp（4） / src_hash（4） / payload_len（4） / payload_crc（4） ...
01 81 0e 01 01             type=uint key=0x901 len=1 val=1   （i80.data count）
02 82 0e 01 01             type=sint key=0x902 len=1 val=-1  （wr）
...
03 86 18 07 06 "ws2812"    type=bytes key=0xc06 len=7       （format 字串）
```

---

## 3. 大小（實測）

| 項目 | 大小 |
|---|---:|
| Matrix hardware.json＋driver.json | 8,822 B |
| **NCSTATE blob（統一格式）** | **84 B**（30 header＋54 records／9 筆） |
| 每筆平均 | 6.0 B（type 1＋key 1–2＋len 1＋value 1–5） |
| 舊構想（id＋值，無 type/len） | ~52 B |
| **統一格式代價** | +28 B（換嚟自描述＋可跳過未知欄位） |
| worst-case（380 key 全寫） | **≈ 26 + 380×8 ≈ 3.1 KB**（NVS 4 KB blob OK） |
| 典型（只開 i80＋led） | ~100–150 B |

> 80 B vs 8,822 B = **省 99.1%**；而且因為 sparse（只存同預設唔同嘅值），
> 用戶改幾項就只寫幾項。

`NCSTORE`（憑證 DB）實測（CP-F，2026-12-07）：

| 內容 | 大小 |
|---|---:|
| 0 組（只留 `cred.last = NONE`） | 41 B（30 header＋11 payload） |
| 1 組（ssid 8 B＋pw 8 B） | 62 B |
| 2 組 | 86 B |
| 2 組＋`last_good` | 93 B |
| 10 組（上限，ssid／pw 各 8 B） | ≈ 30＋10×(14＋14)＋14 ≈ **314 B** |

> 每組兩個 record：`bytes|key|len|value` ＝ 1＋3＋1＋n（key 3 B 因為 0x0E…… 要 4 B varint）。
> 一個 4 KB 分頁都用唔到，所以 DB 冇上限壓力；上限 10 組係跟舊專案行為，唔係容量。

---

## 4. 開機流程（版本確認）

```text
讀 state.ncst（一次開檔，讀成個檔）→ 解 30 B header
├─ ① file_fp 同 && 檔案數同 → 【fast】直接 decode 入 RAM store
│                            （完全唔 build_records、唔對拍、唔寫盤）
├─ ② config 檔數變少（有 JSON 唔見咗）→ 【keep】保留快取，唔重建
│                            （缺檔重建 = 用出廠預設蓋掉回寫值）
└─ ③ 由 cfg 造 records → 算 src_hash（值的 CRC）
   ├─ src_hash 同 → 【hit】cache 贏（保留 override；只 prune 停用 unit）→ 唔重寫
   └─ 唔同／舊版／壞檔 → 重建 → atomic 寫（.tmp → fsync → .bak → rename）→【miss】
```

- **fast**：實測 `state_us` 由 9.6 ms → **4.3 ms**（FAT 開檔 ~3 ms／次，所以一次讀完再決定）。
- **hit**：回寫值唔會因為重啟消失（2026-11-27 的 `frame_ms=25→20` 迴歸）。
- **keep**（②）：拔卡／檔案暫時讀唔到都唔會清掉回寫值。
- **miss**：重建一次（FAT 寫 ~762 ms，只在真係要寫時做）。
- 舊版本／壞檔：**明示**（log＋`status`），唔靜默。
- 檔案可以手動刪：刪完只係 miss 一次，唔會失資料（JSON 仍係源頭）。

---

## 5. Pixel 例外（`.layout`）

layout 係「編譯後大表」（aprog／job／runs，幾百 B 到 32 KB），逐筆 record 開銷太大，
所以**保持自己一個格式**：

```text
" layout" header：magic "NCLAYOUT" | ver u32 | key u32 | px u32 |
                  naprog/njobs/nruns/nvals | payload_bytes | crc32
```

- 檔名 `<key>.layout`；`key` 已經係 mode／map／assets 內容 hash（等同 src_hash）。
- 刪咗自動重建（純快取）；舊 `.pxlt`／`.nclt` 自動當壞檔。

---

## 6. magic 登記表（現行）

| magic | 用途 | 狀態 |
|---|---|---|
| `"NCSTATE"` | 狀態／設定值（派生快取，可重建） | ✅ 已上板（ver 2，30 B header） |
| `"NCSTORE"` | 權威用家 DB（憑證等，唔可重建） | ✅ 已上板（`/data/cache/store.ncst`） |
| `"NCLAYOUT"` | pixel layout 快取 | ✅ 已上板（`.layout`） |
| `"NCMANIF"` | 檔案索引（manifest，取代舊 `manifest.json`） | ✅ 已上板（`/data/cache/manifest.ncst`） |
| `"NCMODES"` | 模式目錄（local 掃描＋remote 查詢共用一本） | ✅ 已實作（`/data/cache/modes.ncst`；header 20 B：magic/ver/source/count/records_crc，record = id u16 + len u8 + name） |
| `"NCNAMES"` | pixel 效果名 → id 快取（`/pixel/cache/names.ncc`） | ✅ 已上板 |
| `"NCS1"`／`"NCLT"`／`"NCB2"`／`"NCC2"`／`"PXA2"`／`"PXLT"` | 舊代號 | ❌ 作廢，唔再用 |

**命名規矩**：
1. magic 用 ASCII 全名、**唔加版本數字**（版本喺 header `ver`）。
2. 檔案名講用途（`state.ncst`、`store.ncst`、`<key>.layout`、`names.ncc`）。
3. 新格式先登記呢張表；**身份由 magic 決定，唔靠檔名／副檔名**。

---

## 10. RAM／PSRAM 佔用（唔係 flash 空間）

用戶 2026-11-26 問「82 B 係 flash，我講嘅係 PSRAM」——以下係實測（host `sizeof` 同估算）：

| 記憶體 | 舊路徑（JSON） | NCSTATE 之後 |
|---|---|---|
| **flash（FAT）** | config JSON 13.1 KB（文字） | JSON 保留＋`state.ncst` ~124 B（＋`.bak` 一份） |
| **internal RAM（常駐）** | 解析後 struct：hardware 800＋devices 164＋system 1,020＋tasks 604＋resources 964 = **3,552 B** | `val[380]` 1,520 B＋bitmap 48 B = **1,568 B**（可取代上面 3,552 B） |
| **internal RAM（開機暫態）** | cJSON tree（13 KB 文字 → 約 20–35 KB） | decode buffer ≈124 B（讀檔一次） |
| **PSRAM** | **0 B**（config 唔用 PSRAM） | **0 B** |

- PSRAM 只係 pixel 環／值流用（Matrix 64 px 極細；9,600 px 才 ~115–230 KB），同 state 無關。
- sparse 只影響「快取副本」；**出廠預設仍然喺 flash（L0 const）**，唔會因為 sparse 而少。
- RAM 只存「有改過嘅值」（bitmap 標明）；冇 bitmap 的 key 讀 schema default（flash）。
- 完成 P3（driver／config 讀值改讀 state）後，才真正省返 3,552 − 1,568 ≈ **2 KB internal RAM**
  同「唔使起 cJSON」（20–35 KB 暫態）。

## 11. 保護層（失敗退還，唔會比以前少）

| 層 | 位置 | 失效時 |
|---|---|---|
| **L0 出廠預設** | firmware const（`nc_port.c`／schema default） | 永遠存在，唔會失 |
| **L1 FAT JSON** | `/data/config/*.json`（完整、非 sparse、人手改） | 壞／失 → 回 L0（同以前一樣） |
| **L2 state.ncst** | FAT（派生快取、CRC＋src_hash） | 壞／版本唔夾 → 由 L1 重生 |
| **L2b state.ncst.bak** | FAT（每次寫新檔前保留上一份） | last-known-good，可手動還原 |
| **L3 store.ncst（NCSTORE）** | `/data/cache/`（權威、唔可重建） | 主檔壞／唔見 → **自動讀 `.bak` 復原**；`.bak` 都壞 → 明示失敗，唔覆寫 |
| **預設值唔變** | schema default 喺 flash；bitmap 未 set = 用 default | 讀到的永遠係有效值，唔會「零」 |

上板實測（fw `b455bd1-dirty`、app `2bc43408`、idf=v6.1.1 WSL）：
- 首次開機：生成 `/config/state.ncst` **124 B**、magic `"NCSTATE\0"`、ver=1、
  count=18 筆（hardware／driver／system 的 I80＋LED＋sys 值）。
- 寫 19 B 垃圾入去 → reboot：檔案自動重生 124 B（magic 正確），舊垃圾保留做
  `state.ncst.bak`（last-known-good 機制證實可運作）。
- manifest：**19 個檔**（scan 之後見到 `/config/state.ncst`）。

---

## 12. 兩個 CRC 的算法、次序同開機成本（2026-12-07 更新）

- **`file_fp`** = `crc32("<檔名>.json\0" + raw_bytes)`，按**cfg boot 開檔次序**累加，
  最後混入 `NC_STATE_KEYS_VERSION`：
  `system` → `hardware` → `tasks` → `resources` → `driver`（`devices` 有都會計）。
  * 由 `nc_cfg_boot()` 讀檔時**順便計**（表驅動 CRC，唔重讀）；
  * `ncportgen` 的 `nc_port_config_hash()` 只計 `hardware`、`driver`（同格式、同次序），
    用嚟比對 FAT 同 build-time 預置（`status cfg.act.fat/match`）。
- **`src_hash`** = `nc_state_blob_rec_crc(recs)`：record 序列 canonical 編碼的 CRC32
  （2026-11-27 由「檔案 bytes」改成「值」，改 `_comment` 唔會令回寫值失效）。

| 階段 | 優化前 | 現在 | 備註 |
|---|---:|---:|---|
| `cfg_us`（5 個 JSON parse＋型別化＋hash） | 29.1 ms | **32.6 ms** | 加 raw hash（表驅動 CRC） |
| `state_us`（hit，build_records＋對拍） | 24.4 ms | **9.6 ms** | 共享 hash，唔重讀 JSON |
| `state_us`（**fast**：file_fp 命中） | — | **4.3 ms** | 一次開檔讀完 → 唔 build_records／唔對拍／唔寫 |
| `state_us`（config 改動後第一 boot，miss 寫檔） | — | **762 ms** | WL FAT 寫＋commit（一次性） |

> 量度方法：B02 用 `esp_timer_get_time()` 包住兩個 call，`status cfg.t = {cfg_us, state_us}`；
> `status cfg.state.fast` = 有冇走快路徑。真機（CP-F，fw `5dd97fa0`）連續三次開機：
> 4.295 / 4.276 ms（fast）、7.274 ms（`file_fp` 唔中，靠 `src_hash` 命中）。
> 剩下的 4.3 ms 幾乎全部係 FAT 開檔＋讀 93 B（~3 ms／次），已無 CPU 可省。

---

## 13. `NCSTORE`：權威用家 DB（2026-12-07）

### 為什麼要它

`NCSTATE` 係**派生**：刪了可以由 L1 JSON 重生（最多 miss 一次）。但 WiFi 密碼
這類**用家資料**刪了就冇，而用家又明確要「一個位置一次過存多個 SSID、而且要睇得到」。
NVS 已經退役（舊專案的 `secrets.db` 係 btree 迷你 DB，唔想再引入第二套）。
所以：**同一個信封、另一個 magic**。

**目錄規則（2026-12-07 用家定案）**：`/data/config` **只放人改的 JSON**；
由機器寫入／累積的一律放 `/data/cache`（`state.ncst`、`store.ncst`、layout…）。
所以 `store.ncst` 擺 cache，唔擺 config。之前放過 `/data/config`
（同日較早的版本），開機會**自動 rename 過去 cache**（見 §13.1）。

| | NCSTATE | NCSTORE |
|---|---|---|
| 檔案 | `/data/cache/state.ncst` | `/data/cache/store.ncst` |
| 身份 | 派生快取，刪了自動重生 | **權威，永不自動重建** |
| 誰寫 | 開機 `nc_state_boot_sync()` | 只可以由 API（`nc_db_put*`／`nc_cred_*`） |
| 內容 | 只准數值（要長駐 RAM） | 任意 bytes／字串（**唔長駐**，用到才讀） |
| 清理 | 可以全刪 | **`/data/cache` 裡唯一唔可以刪的檔**（清 cache 要跳過它） |

### 13.1 由舊路徑遷移（一次性）

```text
開機 nc_db_load(/data/cache/store.ncst)
├─ 新路徑有檔 → 照讀
└─ 新路徑冇、舊路徑 /data/config/store.ncst 有
   → mkdir /data/cache → rename（連 .bak 一齊搬）→ 照讀
   └─ rename 失敗 → 今次照讀舊檔（唔可以冇咗憑證），下次開機再試
```

- 只搬 `NC_DB_PATH`（測試／自訂 path 唔搬）。
- rename 係同一個 FAT 分區，唔會 copy，亦唔會留兩份。
- 上板實測（CP-F，2026-12-07）：升級後 `/config/store.ncst` 404、`/cache/store.ncst` 200，
  `db {n:1,gen:5}` 不變；寫入、重開機、clear 全部正常。

### 佈局

Header／record 同 §2 **完全一樣**（30 B header、`ver=2`、TLV＋varint、payload CRC）。
差別只有兩個：

- `magic = "NCSTORE\0"`；
- `flags` 存的是 **generation**（每次成功 flush +1，16 bit 會 wrap），
  `file_fp`／`src_hash` 寫 0（DB 唔靠 CRC 決定重建）。

### Key 空間

| key | 用途 |
|---|---|
| `0x0E........` | 用家 DB domain（同 schema 生成的 key 永遠唔會撞：那些 domain=0） |
| `0x0E <slot> 01` | 憑證：ssid（BYTES ≤32） |
| `0x0E <slot> 02` | 憑證：pw（BYTES ≤64；空 = 冇密碼，唔寫 record） |
| `0x0E0000FF` | last_good slot（u32；`0xFFFFFFFF` = 冇） |

- `slot` 0–9，**次序 = 嘗試次序**；連線成功會移去最後（最近用）。
- 上限：32 筆記錄、單值 96 B、整檔 4 KB。
- 內容明文（FAT 本地）；**API／log 永遠唔會回密碼**。

### 寫入：atomic＋fsync＋備份

```text
寫 .tmp → fwrite → fflush → fsync
       → （舊主檔 → .bak）
       → rename(.tmp → 主檔)
```

- **同值寫入唔算 dirty** → 唔會寫盤（否則每次開機 `mark_good` 都重寫一次 FAT）。
- **讀入順序**：主檔 → 壞／唔見就試 `.bak`（last-known-good）→ 兩者都唔得就
  明示錯誤、當空 DB，而且**唔會覆寫原檔**（用家資料優先）。
- 由 `.bak` 救返之後，下一次寫入只會丟掉壞主檔，**唔會拿壞檔去覆蓋好備份**。
- `nc_cred_clear()` 會連 `.bak` 一齊刪（唔可以「clear 完仲可以由備份救返舊密碼」）。

### 讀取：唔長駐

DB 唔會長佔 RAM：每次 `nc_cred_*` 由檔案／RAM 表掃 ≤10 組（成本可忽略），
`nc_cred` 只用一塊 PSRAM 暫存（10 × 97 B ≈ 970 B，第一次用到才配）。

### 13.2 憑證語義（`nc_cred`）：一次過存多組 SSID

| 行為 | 現在 |
|---|---|
| 上限 | `NC_CRED_MAX = 10` 組；滿了丟最舊（同舊專案 `secrets.db` 的 `CRED_MAX` 一致） |
| 新增／更新 | 已存在 → 更新密碼並**移去最後**（＝最近用） |
| 連線成功 | `nc_cred_mark_good(ssid)`：移去最後＋記 `last_good`（密碼保留） |
| 重排 | add／remove 會令 slot 移位 → 之後用 **ssid** 重新定位 `last_good`（刪走前面一組唔會指錯／指空；刪走它本身才清成 `NONE`） |
| 對外輸出 | `nc_cred_json()` ＝ `{"count":N,"last":"…","ssids":[…]}`，**冇密碼** |

```c
// nc_cred.h：唔受 CONFIG_NETCORE_WIFI 影響，任何板子都編得入
esp_err_t   nc_cred_boot(void);                        // 可重複呼叫（已讀就 no-op）
int         nc_cred_count(void);
esp_err_t   nc_cred_get(int i, char *ssid, size_t scap, char *pw, size_t pcap);
esp_err_t   nc_cred_add(const char *ssid, const char *pw);
esp_err_t   nc_cred_remove(const char *ssid);
esp_err_t   nc_cred_clear(void);                       // 連 .bak 一齊刪
esp_err_t   nc_cred_mark_good(const char *ssid);
const char *nc_cred_last_good(void);
size_t      nc_cred_json(char *buf, size_t cap);
// 舊名（nc_wifi.h）保留做薄 wrapper：nc_wifi_cred_count/get/add/remove/clear/json
```

`ph_storage()`（B02）一定 `nc_cred_boot()`，**同 `CONFIG_NETCORE_WIFI` 無關** →
冇編 WiFi 都讀得到、寫得入；換 firmware（把 WiFi 編入）之後同一份 DB 即刻用得著，
唔使再輸一次密碼（CP-F 就係咁驗證：`compiled:0` 但憑證照存、重開機照讀返）。

### 13.3 寫入／查詢介面

| 介面 | 用法 |
|---|---|
| NC4 `STATUS_SET`（0x1103） | `{"wifi":{"cred":{"add":{"ssid":"…","pw":"…"}}}}`／`del`／`good`／`clear`／`list`；回 `STATUS_ACK`（0x1104）帶 `n`／`last`／`ssids` |
| `status?keys=wifi` | `cred`（數量）＋`creds.{count,last,ssids[]}`；**`compiled:0` 都照報** |
| Web 檢視器 | 點 `store.ncst` → magic `NCSTORE`、`generation`、`cred[slot].ssid`／`cred[slot].pw`（**pw 一律遮蔽**，`value_text` 都冇明文） |
| WebMaster `/api/cmd` | `cmd=0x1103`＋`payload_hex`（`str_u16(json)`＋`00`）可以直接送同一個 JSON |

> `"clear":1`／`"list":1` 係數字唔係 `true`：`cJSON_IsTrue()` 唔認 1，所以 firmware 用
> `j_truthy()`（true 或非 0 數字都算真）。手寫 JSON 兩種寫法都收。

實測大小（CP-F，2026-12-07；ssid／pw 各 8 B）：

| 內容 | 大小 |
|---|---:|
| 0 組（只留 `cred.last = NONE`） | 41 B（30 header＋11 payload） |
| 1 組 | 62 B |
| 2 組 | 86 B |
| 2 組＋`last_good` | 93 B |
| 10 組（上限） | ≈ 314 B |

> 每組兩個 record：`bytes|key|len|value`；一個 4 KB 分頁都用唔到，所以 10 組上限係
> 跟舊專案行為，唔係容量限制。

### 診斷

- 開機 log：`NCSTORE：… 讀到 N 筆、gen=G`；由備份救返會 `W` log 明示。
- `status cfg.t.store_us` = `nc_cred_boot()` 用幾多 µs。
- WebMaster：IDE 檔案樹點 `store.ncst` 會開 NC 檢視器（`ncbin.py`，magic 決定身份），
  睇得到信封＋逐筆 record；**只讀**。

---

## 14. `NCMANIF`：檔案索引（manifest，2026-12-07）

### 為什麼唔再用 `manifest.json`

舊做法：`0x200B FILE_SCAN` 全樹 walk → 寫 `/data/manifest.json`（`{path:{s,h,p}}`）。
三個問題：

1. **唔自動**：上傳／刪除完唔會更新，要主機再叫一次全樹掃描（27 檔 2.1 s）。
2. **唔合目錄規則**：機器寫入的累積物擺在 FS 根，唔喺 `/data/cache`。
3. **唔合格式家族**：JSON 冇 CRC、sha 用 64 個 hex（每筆 ~110 B）。

### 佈局（全 LE）

```text
Header 16 B： "NCMANIF\0" | ver u16 | reserved u16 | reserved u32
Record     ： type u8 | path_len u16 | path[path_len] | payload | crc32 u32
              type 1 SET ：size u32 | sha256[32] | flags u8
              type 2 DEL ：（冇 payload）
              type 3 FLAG：flags u8        ← confirm／undo 只改狀態
```

- **逐筆 CRC**（覆蓋 `type..payload`）→ append 只需寫檔尾，唔使重算全檔 CRC；
  斷電寫壞一筆，reader 停在那裡，之前所有 entry 仍然有效。
- reader 由頭讀到尾套用：`SET` 覆蓋、`DEL` 刪除、`FLAG` 改 flags。
- `flags` bit0 = `pending`（有 `.bak` 等確認），同舊 JSON 的 `p` 一樣。

### 自動記錄（唔使再叫 FILE_SCAN）

- `FILE_END`／`FILE_DELETE`／`FILE_CONFIRM` 只**排隊**（decode 4 KB 棧唔可以做 FAT），
  decode loop 每輪 tick 套用一筆 → 工具／指令上傳都自動入索引（實測 0.5 s 內）。
- `FILE_UNDO` 內容變返舊版（sha 要重算）→ 觸發一次全量重建。
- 開機見索引檔唔存在（舊版／未 scan 過）→ 自動全量建一次。
- 檔案變大（append-only）時，`FILE_SCAN` 會重寫成 compact 版（唯一需要全樹掃的情況）。

### 上板實測（CP-F，2026-12-07）

- 開機自動建 `/cache/manifest.ncst`（776 B、12 筆），舊 `/manifest.json` 自動刪走。
- raw `FILE_*` 上傳 → **0.5 s 內** manifest 多一筆（唔使 scan）。
- 覆寫同一檔 → `p=1`（有 `.bak`）；`FILE_CONFIRM` → `p=0`；`FILE_DELETE` → 條目消失。
- 重開機：照讀 NCMANIF（12 筆），唔會重新掃描。
- 檢視器：`/api/ncbin?path=/cache/manifest.ncst` → kind `ncmanifest`。

### 14.1 NCMODES（模式目錄）

```
header 20 B： "NCMODES\0" | ver u16 | source u8 | reserved u8 |
              count u32 | records_crc u32（LE，CRC32 of records）
record     ： id u16 | name_len u8 | name[name_len]（UTF-8）
```

- `source`：0 = 未定、1 = local（pixel 掃描）、2 = remote（`0x3101／0x3107`）。
- 整份原子覆寫（`.tmp` → `fsync` → `.bak` → `rename`）；主檔壞 → `.bak` 復原。
- WebMaster 檢視器（`ncbin.py`）支援此格式（kind=`nccatalog`），逐筆顯示 id／name。
- 直接注入：寫檔之後用 `0xF086` reload（見 commands.md），UI 1 秒內重畫。
