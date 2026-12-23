# FAT 的擁有者（讀寫分離模型）

> **狀態**：已實作並在 S3 上實測（2026-11-02）
> **程式**：`firmware/components/sys/store/`（仲裁 + 唯讀視圖）、`firmware/components/action/file_action/`（指令）
> **相關**：[commands.md](../01_protocol/commands.md)（指令表）、[component-layout.md](component-layout.md) §8（資產）

---

## 1. 問題

`data` 分區是一個 FAT。同一時間只能有一個主人：

| 主人 | 主機看到 | 裝置看到 |
|---|---|---|
| USB host（MSC） | 隨身碟 `/Volumes/NETCORE` | 只能透過唯讀視圖 |
| 裝置（APP） | 碟消失 | `/data` 可讀可寫 |

**決定：讀寫分離。**

- **讀**：任何時候都答得到（主機用碟的同時，裝置掛一份唯讀視圖）
- **寫**：才需要接管（主機的碟暫時失效），寫完還原

---

## 2. 為什麼不能只切 `mount_point`

`tinyusb_msc_set_storage_mount_point(APP)` 只換「FatFS 掛在哪」：

- MSC 的 `READ10` / `WRITE10` 回呼**不看** `mount_point`，只看 `host_io_blocked`
  （那個旗標只在切換「進行中」為真）。
- 只有 `TEST UNIT READY` 會回 not-ready，而主機 mount 之後就不再問了。

實測（S3，切到 APP 之後）：主機寫 64 KiB 仍然真的落到 flash，花 **7.3 秒** ——
也就是裝置與主機同時在寫同一塊 FAT，會壞檔。

---

## 3. 現在的做法

```text
        ┌──────────── 主機（USB）────────────┐
        │ 擁有 FAT，可自由讀寫               │
        └──────────────┬─────────────────────┘
                       │ 同一塊 WL
        ┌──────────────▼─────────────────────┐
        │ 裝置：唯讀視圖 /ro（pdrv 1）        │  ← 讀：永遠可用（可能過期/半截）
        └──────────────┬─────────────────────┘
                       │ 要寫入時才接管
        ┌──────────────▼─────────────────────┐
        │ 裝置：/data 可讀寫（pdrv 0，APP）   │  ← 寫：主機的碟暫時消失
        └────────────────────────────────────┘
```

| 模式 | 裝置的掛載 | 主機 | 誰能寫 |
|---|---|---|---|
| **USB（預設）** | `/ro`（唯讀，pdrv 1） | 看到碟 | 只有主機 |
| **APP（接管）** | `/data`（pdrv 0） | 碟失效 | 只有裝置 |

切換方式（用既有指令，**沒有新增指令號**）：

```jsonc
// 0x1103 STATUS_SET { data_json, persist }
{"System":{"file_mode":1}}   // 接管（寫入前）
{"System":{"file_mode":0}}   // 交還（寫完）
// 回覆 0x1104 STATUS_ACK { ok, message }
```

`file_mode` 不落盤（`persist` 忽略）；它是執行期狀態。

> **真機注意（2026-12-17；`panel_use.py`，`00c7f3bf`）**：板已經喺 `storage.mode=app` 時，再送
> `{"System":{"file_mode":1}}` 會回 `FAIL file_mode=1 mode=app (switch failed)`；**寫入本身唔需要再
> claim**（`file_mode` 已係 1）。`tools/panel_use.py` 嘅 `_claim_fat()` 見到 `mode=app` 就當已接管、
> 照寫；手動 script 見 `mode=app` 可直接寫，唔好當 claim 失敗＝寫唔到。

### 為什麼唯讀視圖是安全的

- `wear_levelling` 每個 handle 有自己的 lock → 區塊層不會交錯損壞。
- 唯讀視圖只做讀，不寫 → 不可能破壞主機的 FAT。
- 代價：主機正在寫入時，讀到的內容可能過期或半截 → 回覆的 `pending=1` 就是用來標記這件事。

---

## 4. 實測數據（S3，2026-11-02）

| 步驟 | 結果 |
|---|---|
| USB 模式 `STATUS_GET storage` | `{"storage":{"mode":"usb","app_ready":0}}` |
| USB 模式 `FILE_QUERY /config.json` | `exists=1 size=415 sha=712b48b1… free=211 KiB pending=1` |
| `STATUS_SET {"System":{"file_mode":1}}` | `OK file_mode=1 mode=app` |
| claim 後主機寫 64 KiB | **失敗，0.19 s**（修正前是 7.3 秒真寫入） |
| APP 模式 `FILE_QUERY` | 同上但 `pending=0`（真值） |
| `STATUS_SET {"System":{"file_mode":0}}` | 約 1 秒後 USB 重新列舉，碟幾秒內回來 |
| sha256 交叉驗證 | 裝置回報 = 主機 `sha256sum`，完全一致 |

媒體速度（同一塊板）：

| 路徑 | 實測 |
|---|---|
| MSC 讀 | 0.80 MB/s |
| MSC 寫 | 0.075 MB/s |
| 裝置直寫 4K（raw） | 709 µs/op（5.8 MB/s） |
| 裝置擦除 4K（raw） | **38.6 ms/op** ← 真正的瓶頸（上限約 106 KB/s） |

---

## 5. 寫入 session（2026-11-12 已實作）

```text
0x2001 FILE_BEGIN ──► 需要 file_mode=1（APP）；開 <path>.part
0x2002 FILE_CHUNK ×N ──► offset 檢查、寫入、sha256_update、ACK
0x2003 FILE_END   ──► 驗 sha → 舊檔 .bak → 新檔上位 → 回 0x2006
   閒置 30 秒沒有 CHUNK ──► abort + 刪 .part（下一個 BEGIN 可用）
   任何時候 0x1103 {"System":{"file_mode":0}} ──► 交還 FAT
```

規則：**接管時間越短越好**；主機在 APP 模式看到的碟是失效的。
UI 進入檔案頁之前會先確認 `storage.mode`，必要時提示「接管 FAT」。

---

## 6. 還沒做的

- `0x200D`（MOVE）、`0x2011`（PROMOTE）、`0x200E/0x200F`（斷點續傳）。
- `pending` 目前只當「唯讀視圖」旗標用；真正的 `.bak`/delta 機制未做
  （CDC FAT 的 `.bak` 係 write session 自己留，唔經 delta）。
- `0x1103` 目前只實作 `System.file_mode` / `fs_format` / `log_debug_mode`，
  放在 `file_action` 裡；等 config tree 落地要搬到獨立的 status 元件。

---

## 7. MSC media-ready 閘門（2026-12-23，dve）

### 問題

Windows 開機／重連時見到 `D:\` 但彈「位置無法使用」。根因唔係 FAT 本身，
而係 firmware 對 USB host **報 ready 太早，報完 ready 之後又重連**：

1. 舊 `open_usb()` 次序係 `wl_mount()` → `tinyusb_msc_new_storage_spiflash()`
   → `ro_open()`。建立 storage 時已 map 到 LUN；而 `tud_msc_test_unit_ready_cb()`
   只睇 `mount_point == USB` 就回 `true`，`tud_msc_capacity_cb()` 亦直接報 raw
   medium 的 sector count。即係 device 未掛／未驗 FAT 可讀，已經對電腦講「碟 ready、
   容量係咁多」。之後 `ro_open()` 失敗與否都唔會收回 ready。
2. 成功 map 後 `switch_to()` 會排 `usb_reconnect()`：等 800 ms（留時間送 NC4 ack）
   → `tud_disconnect()` → 300 ms → `tud_connect()`。呢段 800 ms 內 LUN 已經 ready，
   Windows 可以開始 mount／派 drive letter；之後 D+ 一斷，Windows 就見「位置無法使用」。
   開機第一次交碟都行同一條「先 map、後重連」路，所以上電一樣會出現假 ready 窗口。

### 修正：通訊照早，碟要準備好才報 ready

- `firmware/CMakeLists.txt` 喺 `project()` 後自動跑
  `tools/patch_tinyusb_msc.py`（`managed_components/` 係 gitignored 的 esp_tinyusb
  3.0.1；同 WAMR 一樣用 idempotent patch script）。套唔到會 configure fail，唔會靜默
  退回舊行為。
- Patch 加 `tinyusb_msc_driver_config_t.user_flags.manual_media_ready` 同
  `tinyusb_msc_set_media_ready(handle, ready)`。未 ready 時：
  `TEST UNIT READY` → false（SCSI NOT READY / MEDIUM NOT PRESENT）、
  `READ CAPACITY` → 0 sectors、`READ10`／`WRITE10` → 拒絕（sync 同 async path）。
  ready 後才回 true／真 sector count。冇開 flag 的舊 caller 照舊建立即 ready，唔改上游預設。
- `nc_store` 安裝 MSC driver 時開 `manual_media_ready = 1`；flash 同 SD 兩個 storage
  都受閘門管。`open_usb()` 改為 `wl_mount()` → **先 `ro_open()` 驗 FAT 可讀（失敗即
  收工、唔建立 LUN）** → 才 `tinyusb_msc_new_storage…()` map LUN。呢刻 TinyUSB 見到
  storage 仍然係 NOT READY。
- 真正公布 ready 只喺 `reconnect_task()` 內：等 800 ms → `tud_disconnect()` →
  `tinyusb_msc_set_media_ready(true)` → 等 300 ms → `tud_connect()`。
  ready 只會喺 bus 斷開期間由 false 變 true，host 下一次實際列舉第一句 TUR 就見到
  已 ready 的碟；唔會再「先 OK、再消失」。`close_usb()` 拆 LUN 前先收 ready；
  `s_lock` 保護 setter 同 delete 唔會撞。
- `usb_init()`／TinyUSB task／CDC（NC4）照舊 B09 一早起；media-ready 係另一個閘門，
  唔會等碟而拖遲通訊。`open_usb()` 只係負責 storage，唔再喺 map 前後亂 set ready。

### 真機驗證（ESP32-S3-Matrix、Windows、USB OTG MSC、idf=v6.1.1）

- 修前 v0.1.0（app `eed1e36d`）：Windows 連續 poll `D:\` 見到
  `OK(2.51 s) → ERR(2.75 s) → OK(3.47 s)`，中間 OK→ERR 就係 scheduled reconnect。
- 修後（候選 app `204edd9e` 及最終 clean rebuild app `18a95dcc`，`fw=dve-media-ready-1`）：
  - 多次重開機：`D:\` 第一次可讀時間 **2.37–3.31 s**；由第一次 OK 起持續 12–20 s
    都 OK，冇再 OK→ERR。之前只見 `0x80070015`（裝置未就緒）／
    `0x80070003`（路徑未找到）。
  - runtime `file_mode=0`（APP→USB）：ack 後 0.02 s `ERR:裝置未就緒`、
    1.36 s `ERR:路徑未找到`（disconnect）、**1.62 s 第一次 OK**，之後 10 s 穩定
    （候選一次量到 0.83 s／1.53 s）。
    disconnect 前完全冇 OK，證明 host 唔會早咗見到 ready 假碟。
  - `file_mode=1`（USB→APP）：`storage.mode=app`、`app_ready=1` 即時生效；Windows
    仍可能短暫顯示舊 D: 目錄快取，約 3 s 後讀取轉 `ERR:裝置未就緒`，屬 host cache。
- 映像：`artifacts/build/S3_ESP32-S3-Matrix__ESP32-S3-Matrix_release_new/esp_net_core.bin`
  1,054,944 B（0x1018e0，比 v0.1.0 +912 B），
  sha256 `51829049be0a7bb21ddd870d8cd418667526321e1b1b126693e7a75e6ae3f3ad`
  （dve `d4ffca5` clean rebuild；板上 app `18a95dcc`）。
- 驗證限制：Windows 原生 IDF `v6.1.1` 建置 rc=0（只有既有 `reply_bin` unused-function
  warning）；Python gates 過。
  `hosttest/run_all.sh` 在 Git Bash 只跑到 `ncm_test` 1/47 OK；其餘 46 支未 compile 到
  （本機 MinGW GCC 16.1.0 缺 `cc1.exe`）——係環境 blocked，唔當通過。
