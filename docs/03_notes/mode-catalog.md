# 模式目錄（mode catalog）：全板唯一一本模式清單

> 2026-12-07。用家定案，對齊舊專案 `mp_Net-Core` 的 `ConfigManager`
> （`slave/lib/sys/ConfigManager.py` 的模式表）＋`ui/lvgl/page/remote.py`。

## 1. 為什麼要抽出來

在這之前，板子上有 **三個互不相通的「模式」**：

| 位置 | 是什麼 | 誰用 |
|---|---|---|
| `CP_MODES[4]`（`nc_ui_spec.c`） | 寫死 Aurora／Sweet Rain／Ember／Tide | 控制面板的模式卡 |
| `k_pixel_modes[5]`（`nc_ui_data.c`） | 寫死 solid／breath／wave／rainbow／zone | 頁面 items |
| `/data/pixel/modes/*.json` | 真正嘅 mode（id／name／index／map） | pixel 引擎、`0x3101` |

加上控制面板**冇 pixel**（`CONFIG_NETCORE_PIXEL` 未開），`0x3101` 連 handler
都冇 → timeout；UI 只可以顯示自己那份假資料。

所以：**一個目錄，兩個寫入來源，所有人只讀它。**

## 2. 定案（用家 2026-12-07）

1. **單一目錄**：控制多個節點是用「**廣播同一個 mode id**」，唔會每個節點一份。
2. **最後寫入者勝**（last-writer-wins）：local 掃描與 remote 查詢都會整份覆蓋。
   因為 pixel **冇回寫機制**（改模式只會改 JSON 檔），所以兩邊唔會打架。
3. **先取 id 佔位，再取詳情**：remote 先拿 id 清單（名留空），再逐一補名
   （節流落盤）—— 同舊專案 `set_remote_list()` → `set_remote_detail()` 一樣。

## 3. 「板認的模式」＝ (mode_type << 8) | mode_id

- `mode_type`：1 = LED（0 只出現在 `MODE_GET` 的 DEV／UNKNOWN）。
- 名：本地 JSON 的 `name`；遠端由 `0x3108` 帶返。
- 排序：本地按 `index`（掃描已排）；遠端按 id 升序（同舊專案）。
- 上限：64 筆（目錄）；`0x3102` 每包最多 250 筆（協議）。

## 4. 儲存：`/data/cache/modes.ncst`（NCMODES）

```text
Header 20 B： "NCMODES\0" | ver u16 | source u8 | reserved u8 |
              count u32 | records_crc u32
Record     ： id u16 | maxF u16 | steps u32 | name_len u8 | name[name_len]  (ver 3)
              id u16 | steps u32 | name_len u8 | name[name_len]               (ver 2)
              id u16 | name_len u8 | name[name_len]                           (ver 1)
```

- **ver 3（2026-12-08）**：record 多 `maxF`＝mode 每次播放上限（幀，0=跟效果自然長度）
  —— 之前只記 `steps`（已封頂之後的結果），配置本身冇入目錄；現在 maxF 同 steps 都記。
- **ver 2（2026-12-08）**：record 多 `steps`＝該 mode **一輪幾多步**（視覺幀）。
  效果一直用步定義，實際時間 = `steps × frame_interval_ms`；`0x3107` 的 `total_ms`
  就係由呢個數換算（見 §9）。
- **ver 1／2 舊檔仍然讀得**（缺嘅欄位當 0）；開機後 local 掃描會補返並用 ver 3 重寫。
  remote 來源（`0x3101`／`0x3107`）協議冇 maxF → 記 0（如實）。
- **整份原子覆寫**（`.tmp` → `fsync` → `.bak` → `rename`）；清單細（≤64 筆），
  唔需要 append-only。
- 主檔壞／唔見 → 開機試 `.bak`，救返就標 dirty（下次 tick 寫返主檔）。
- **為什麼放 cache 唔放 store**：目錄係「可重建（本地掃描）或可再取（遠端查詢）」，
  屬機器累積；真正嘅 user data（最後選咗邊個）另存 `/data/cache/store.ncst`。

## 5. 誰寫、誰讀

| 角色 | 動作 |
|---|---|
| pixel 任務（有 pixel） | `nc_px_layer_load_all()` 成功後 → `nc_mode_catalog_set_local()`（source=local，立即落盤；每筆帶 `steps`＝`nc_px_mode_steps()`） |
| 自我取得／遠端（面板） | `0x3101` 清單 → `0x3107` 逐一收名＋`total_ms` → **一次過** `set_remote()`（source=remote；名／步數已 staging，無中間空目錄；步數 = total_ms ÷ interval） |
| `0x3101 / 0x3107` 回答端 | 只讀目錄（**唔再依賴 pixel 任務**）；`0x3107` 的 `total_ms = steps × frame_interval_ms` |
| UI（模式卡／計時） | 只讀目錄＋mode manager 的即時 observed 步數（paint 寫 ring `mode/step`，render 觀察；開機 restore、`last_mode` 另存 store.ncst） |

## 6. 開機次序（舊專案踩過的坑）

舊專案曾經：`0x3101` 只讀 pixel 快取 → 冇 PixelTask 的板重開機後，UI 有清單
但 `0x3101` 回 **0 個**，對方只好每次重新獲取。
修法：`load_modes()` 連**回答源**一齊灌。

本專案的次序（已照做）：

```text
① B02：nc_mode_catalog_boot() 讀 /data/cache/modes.ncst
   → 目錄＝跨開機都成立嘅答案（就算冇 pixel、連唔到節點）
② pixel 有跑：掃描完 → set_local() 覆蓋（source=local）
③ 冇 pixel：保持 cache 那份（remote 上次查到的）
④ 遠端查詢：整份替換（source=remote）→ 逐一補名
```

## 7. 現況（2026-12-08 上板更新）

- ✅ catalog 服務（`components/sys/mode`）：NCMODES 讀寫、`.bak` 復原、2 s 節流。
- ✅ `0x3101/0x3102`、`0x3107/0x3108` 由 catalog 答；pixel 任務的重複 handler 已刪。
- ✅ pixel 掃描 → `set_local()`（source=local，立即落盤）。**注意**：只有
  `nc_px_layer_load_all()` 成功（`/pixel/effects` 至少一個 effect）才餵目錄；
  淨上傳 mode JSON、冇 effect → reload 會 fallback，目錄保持舊值（見 §8）。
- ✅ 面板 remote fetch：`0xF085 MODE_FETCH_SELF`（同一個 dispatch 表自己發
  `0x3101`／逐筆 `0x3107`，**先收齊細節、最後才整份換**）＋`0xF086 MODE_CAT_RELOAD`
  （注入 `modes.ncst` 後 reload）。目錄有 `gen`，變更後 UI 1 秒內重畫。
- ✅ UI：模式卡／items 改讀目錄（`cp_mode_count()`／`cp_mode_name()`、
  `pixel.modes` provider）；`CP_MODES[]` 寫死版已刪。
- ✅ 選擇持久化（2026-12-08 補完）：UI confirm → NCSTORE key `'MODE'`
  （`NC_MODE_DB_KEY_LAST` 0x4D4F4445）寫 last_mode，**寫完即 `nc_db_flush()`**
  （之前漏 flush → `/cache/store.ncst` 根本冇檔，重開機就丟）；paint 開機用**同一條
  key** 恢復上次選擇，搵唔到才用 registry `list[0]`／mode 表第一個。
- ✅ 檢測（2026-12-08 補完）：`0x3103 MODE_GET`／UI「播放中」綠點用的 current mode，
  在**所有真正套用成功**的路徑都更新——開機（上次選擇／registry）、`0xF06F` reload、
  registry auto_play 換場、pending 切換；fallback 一律回 0。
  之前只有 pending 路徑會寫 → 板在播但 `0x3103` 回 0（上板實測 reload 後中招）。

## 8. 陷阱（2026-12-08 上板實際撞到）

- **`/pixel/effects` 唔存在 → 目錄唔會更新**：`nc_px_layer_load_all()` 回
  `ESP_ERR_NOT_FOUND`，`content_reload()` 提早 return，**未行 `modecat_feed_local()`**。
  淨上傳 `/pixel/modes/*.json`＋`0xF06F` 的結果是：paint 掃到 mode（log 有
  「mode 3（demo）：1 項」），但 `0x3101` 仍然 0 筆、`modes.ncst` 唔會出現。
  要上齊四層（effects／map／modes／registry）先會餵目錄。
- **`FILE_BEGIN` 唔會建父目錄**：`/pixel/effects`、`/pixel/map`、`/ui` 要先用
  `0x200C FILE_MKDIR` 建（paint `on_start` 只會自己建 `map/`、`modes/`）。
- **兩份 cache 分工**：目錄 = `/data/cache/modes.ncst`（可重建）；
  上次選擇 = `/data/cache/store.ncst`（user data，唔可以刪）。寫 store 之後一定要
  `nc_db_flush()`，否則只係 RAM 有。

## 9. 模式「報數」：一輪幾多步（2026-12-08 用家定案）

> 「效果一直是以步數來定義，效果的步數 × 間隔的時間就等於實際運行的時間。」

- **模式長度＝步數**：mode JSON 的 `maxF`（每次播放最多幾幀；0＝播到效果自然結束）；
  效果 program 最後一段 `end_Time`＝波長（幀）；`step`／`speed` 令相位推進不同，
  所以一輪步數 = `speed × total / gcd(step, total)`，多條 entry 取最大。
  實作：`nc_px_mode_steps(mode)`（`nc_px_layer.c`），有 `maxF` 就封頂；0＝未知。
- **時間只是換算**：`ms = steps × frame_interval_ms`（`system.json`，預設 20）。
  協議回報時間（`0x3104` 的 `elapsed_ms/total_ms`、`0x3108` 的 `total_ms`），
  **唔設定長度**。
- **`0x3105 MODE_SET` 只有 `start_delay_ms`（u16，時間）＋`brightness`**：
  `start_delay_ms` 係「幾時起播」的對齊時間（多板同步），唔係模式長度。
- **目錄記錄報數**：`set_local()` 由掃描填 `steps`（NCMODES ver 2）；
  `0x3107` 答 `total_ms = steps × interval`；`0xF085` 由 `0x3108` 的 `total_ms`
  還原步數（÷interval），整份換入（`set_remote()`）保住報數。
- WebMaster 檢視器（`ncbin.py`＋`86-ncbin.js`）支援 ver 1／2，record 顯示 `steps`、
  header 顯示 `steps_sum`。
### 9b. 播放參數（2026-12-08 對齊 mp pixel_task）

mode JSON（除咗 `maxF`）仲有三個「循環／次」參數，全部由 mode manager 的播放佇列處理
（`nc_px_layer.c` parse → `render_task/nc_px_content.c` 的 `q_should()`／`q_scan()`；
2026-12-16 由 paint 搬入 render_task）：

| 參數 | 預設 | 意義 |
|---|---|---|
| `play_loop` | **-1** | 總出現次數：-1＝每循環都播、0＝唔播、N＝最多 N 次 |
| `play_count` | 1 | 同一次出現連播幾次：-1＝無限、>=1 |
| `play_interval` | 0 | 每隔幾個循環播一次：0＝每循環、1＝隔一循環（每 2 圈一次） |
| `maxF` | 0 | 每次播放最大幀數；0＝跟效果自然長度（＝效果波長，見 §9） |

- 佇列＝registry `list` 次序（`auto_play=true`）或單一 mode（手動 UI／`0x3105`／`0xF06D`）；
  每次播放到 `steps_total` 步就結算：`play_count` 未滿→原地重播（效果相位歸零），
  否則按次序搵下一個（`pass` 每掃完一圈 +1，`play_interval`／出現次數用嚟過濾）。
- 開機 `auto_play=true` 由 list 次序起播（上次選擇如果喺 list 就由嗰個 slot 開始）。
- 上板實測：id 1→2→3→1 每 5.12 s；`play_count=2` 會見 `重播 mode：color（第 2 次）`；
  `play_loop=1` 嘅 mode 只第一圈出現。

### 9c. 手動選 mode 播完之後（on_end，2026-12-08）

手動選 mode（UI／`0x3105`／`0xF06D`）會變成單一 mode 佇列；播完一圈（`steps_total` 步）之後：

| `on_end` | 行為 |
|---|---|
| `loop`（預設） | 無限循環同一隻（mp `_apply_target` 語義） |
| `next` | 按 registry `list` 次序跳去佢之後嗰隻，繼續 auto-play |
| `stop` | **停（凍結最後一格、唔熄燈）**：mode／步數保留、計時卡 chip 顯示「停止」、`0x3103 running=0`；再 set mode 就恢復。要真熄燈用 `0x3106 action=1`。 |

- 設定方法：① WebMaster 模式頁「倒數完：循環／下一個／停止」下拉（送 `0xF087`）；
  ② 指令 `0xF087` payload `[0|1|2]`（空＝查詢）→ `0xF088` JSON；
  ③ 持久：`registry.json` 加 `{"on_end":"next"}` 或 `"stop"`，`0xF06F` reload 後生效
  （`nc_px_show_parse()` 解析，預設 absent＝loop）。
- 現況：`status display.mode.on_end` 可以睇到（0/1/2）。
- 上板實測見 status §7.714。

### 9d. 「0 = 未知」：整份覆寫前先補已知值（2026-12-08）

remote 協議（`0x3101`／`0x3107`）**冇 maxF**，`steps` 亦要對方肯報 `0x3108` 的
`total_ms` 才有。所以 `set_remote()` 收到的新記錄，`steps=0`／`maxF=0`／空名
可能只係「未知」，唔等於「真係 0」。

- 規則：**0 一律當未知**，唔好用未知去覆蓋已知。
- 實作：`nc_mode_catalog_fill_known(list, n)` 在整份覆寫**之前**，用目錄裡同一個
  id 的 `steps`／`maxF`／名補返新清單的 0／空字串；`0xF085` 收完細節之後一定先叫它。
  有報新值的欄位（例如新名）照用新值。
- 為什麼：之前一次 self-fetch 若有查詢失敗（對方 timeout／唔知長度），整份覆寫
  會把本機掃描已知的步數清成 0 → `0x3107` 之後只答 `total_ms=0`，計時卡變
  「未知長度（bar 保持滿）」。用家 2026-12-08 指出。
- 邊界：對方同本機都真係唔知長度（例如 `.nce` 效果）→ 仍然係 0，**如實**回報，
  不會亂猜一個時間。
- host 測試：`tools/hosttest/modecat_test/`（26 項：落盤佈局／round-trip／
  `set_remote` 覆寫／`fill_known` 保留／ver 1·2 相容／壞檔與 `.bak` 復原／`clear`）。

## 10. 靜態媒體 tracks（2026-12-31）

mode JSON 另外可以帶 `pixel`／`video`／`audio` 的 `tracks[]`（檔案＋起點＋延遲＋
格數）；media tracks 會同 `map` 效果一齊計入 mode 長度（`delay_frames+frames`，再套
`maxF` 規則），所以 catalog 的 `steps` 會反映得到（pixel `frames=0` 在 catalog 仍顯示 0，
要 apply 時由檔案計）。完整欄位表、衝突規則、runtime 現況同 hardware 限制見
[`mode-media-tracks.md`](mode-media-tracks.md)。

## 11. WGS Desert Honest 模式目錄（display-only CP-F；2027-01-02）

display-only CP-F 冇 pixel／remote hardware 時，可直接產生 NCMODES v3 上傳
`/cache/modes.ncst`，再送 `0xF086`（MODE_CAT_RELOAD）或 reboot 載入；`source=2`
（remote）只係來源標記，唔會自己再 fetch。NCMODES 格式本分支維持 ver 3 不變。

WGS Desert Honest（fastLED `dev_WGS_Desert_Honest`）目錄 10 筆、按 id 升序
（`steps = duration_ms ÷ 20`；`maxF=0`）：

| id | 名稱 | ms | steps |
|---|---|---:|---:|
| 0x0101 | 訊號模式 | 32000 | 1600 |
| 0x0102 | 亮點模式 v1 | 36000 | 1800 |
| 0x0103 | 蘇醒模式 3 | 63000 | 3150 |
| 0x0104 | 覺醒模式 | 60000 | 3000 |
| 0x0105 | 亮點模式 v2 | 32000 | 1600 |
| 0x0106 | 儲氣模式 | 38000 | 1900 |
| 0x0107 | 開機模式 | 87000 | 4350 |
| 0x0109 | 戰爭模式 | 78000 | 3900 |
| 0x010a | 呼吸模式 | 153000 | 7650 |
| 0x010b | 閒置模式 | 60000 | 3000 |

- 兩段 30s 全關休息唔入目錄：Master 喺 0x0102／0x0106 之後用 `restAfter` 自動插入
  （fastLED `config/master.json` `restDurationMs=30000` + `storyModeController.cpp`）；
  目錄只列可選 StoryMode。10 個模式合計 639s，加休息＝699s＝**11:39**。
- Header 20 B：`NCMODES\0` | ver u16=3 | source u8=2 | reserved u8=0 | count u32 | records_crc u32；
  record：`id u16 | maxF u16 | steps u32 | name_len u8 | name`；CRC = zlib.crc32(records)。
  實際 238 B 檔 sha256 `d2ef3b679be67fa6…`。
- 字型：WGS 名需要 `蘇`、`氣`（zh）＋`蘇`、`氣`、`訊`、`號`（zh_s）；2027-01-02 已併入
  本分支字型（zh 1219／zh_s 453，見 status §7.1011）。
