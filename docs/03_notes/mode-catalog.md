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
Record     ： id u16 | name_len u8 | name[name_len]
```

- **整份原子覆寫**（`.tmp` → `fsync` → `.bak` → `rename`）；清單細（≤64 筆），
  唔需要 append-only。
- 主檔壞／唔見 → 開機試 `.bak`，救返就標 dirty（下次 tick 寫返主檔）。
- **為什麼放 cache 唔放 store**：目錄係「可重建（本地掃描）或可再取（遠端查詢）」，
  屬機器累積；真正嘅 user data（最後選咗邊個）另存 `/data/cache/store.ncst`。

## 5. 誰寫、誰讀

| 角色 | 動作 |
|---|---|
| pixel 任務（有 pixel） | `nc_px_layer_load_all()` 成功後 → `nc_mode_catalog_set_local()`（source=local，立即落盤） |
| 遠端查詢（面板） | `0x3101` 清單 → `nc_mode_catalog_set_remote_ids()`；`0x3107` 逐一 → `set_remote_name()`（2 s 節流） |
| `0x3101 / 0x3107` 回答端 | 只讀目錄（**唔再依賴 pixel 任務**） |
| UI（模式卡） | 只讀目錄（下一步接） |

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

## 7. 現況（2026-12-07）

- ✅ catalog 服務（`components/sys/mode`）：NCMODES 讀寫、`.bak` 復原、2 s 節流。
- ✅ `0x3101/0x3102`、`0x3107/0x3108` 由 catalog 答；pixel 任務的重複 handler 已刪。
- ✅ pixel 掃描 → `set_local()`（Matrix LED 板 build OK；未上板跑）。
- ⬜ 面板 remote fetch（0x3101→0x3102、0x3107→0x3108）client 未接。
- ⬜ UI 模式卡改讀目錄（`CP_MODES` 仍是寫死）。
- ⬜ 選擇持久化（`last_mode_id` 入 NCSTORE）＋UI confirm 時 `0x3105`。
