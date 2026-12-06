# 配對實驗（2026-12-06，兩塊實機）

## 兩塊板

| | Control-Panel-F（CP） | SuperMini（SM） |
|---|---|---|
| 序列埠 | `/dev/cu.usbmodem11401` | `/dev/cu.usbmodem1401` |
| MAC | `68:EE:8F:41:98:30` | `b4:3A:45:AD:52:E4` |
| cid | `0x9830` | `0x52E4` |
| flash／PSRAM | 16 MB／8 MB | 4 MB／2 MB |
| 本輪映像 | `fw 9064b16`、tests（0,1,2）＋WiFi、**bare（無 display）** | `fw 9064b16`、tests（0,1,2）＋WiFi、bare |

## 為什麼 CP 用 bare

- CP 有 display＋LVGL＋tests＋WiFi 時，開機後 internal heap 只剩 ~16–18 KB；
  `0xF028 ESP-NOW init` 需要 WiFi radio → 實測 **timeout（init 失敗）**。
- 同一塊板改 **bare（`--no-project`，NC_DISPLAY=OFF）** 後 heap ~122 KB，ESP-NOW init 成功。
- 所以本輪配對實驗 CP 暫時冇畫面；要「有畫面＋WiFi」需要再處理 LVGL／WiFi 記憶體預算。

## 測試方法（全部經 WebMaster HTTP API，唔用 esptool）

1. `POST /api/connect {port, activate:true}` 選板。
2. `0xF028`（payload `01`）初始化 ESP-NOW，頻道 1。
   - CP 回 `{init:1,ch:1,mac:"68:ee:8f:41:98:30"}`；SM 回 `{init:1,ch:1,mac:"b4:3a:45:ad:52:e4"}`。
3. 用 `0xF029` 送 raw NC4 幀（payload `[len:u8][frame…]`），frame 用 `tools/nc4_demux.pack()` 產生。
4. `0xF02A` 讀 ESP-NOW stats（rx/tx/parse/last_hex/peers…）。

> `0xF0xx` 測試指令要 `--tests --tests-ids=0,1,2`（ESP-NOW 在 NC_TEST_ALLOW_2）；只 `--tests` 預設 ID 0 會冇回應。

## 結果（真機、無線）

### 1) 發現（discovery）
CP 送 `0x100D`（broadcast，payload `01 ffff 0000 00`）：

- SM `rx` 增加、`last_hex = 4e4304ffff0d10060001ffff00000045…` → 收到 0x100D。
- SM 回 `0x100E`（broadcast），CP `last_hex`：
  `4e4304ffff0e101a0001 e452 02 b43a45ad52e4 …`
  → `cid=0x52E4`、`role=2(slave)`、**MAC=b4:3a:45:ad:52:e4**。
- 兩端 `peers=1`，peer_cid 互為對方；hello_rx/tx 持續增長（ESP-NOW peer 已在）。

### 2) 配對（SET_MASTER）
CP 定向送 `0x1016` 給 SM（addr `0x52E4`，payload `30 98`＝master cid 0x9830），
之後 CP 再定向送 `0x1101 STATUS_GET("sys")`：

- 未配對前：SM 的 0x1102 回覆 frame 位址 = `FFFF`（broadcast）。
- 配對後：回覆 frame 位址 = **`3098`（0x9830，master）**：
  `4e4304 3098 0211 b900 …`
  → **SM 已記住 master＝CP（cid 0x9830），回覆改為單播給 master**。

### 3) 解除配對
CP 定向送 `0x1016`（payload `FF FF`）給 SM，再送 `0x1101`：

- SM 回覆 frame 位址回到 `FFFF`（`4e4304 ffff 0211 …`）→ **解除成功、可逆**。

## 現況

- 兩塊板仍在 `fw 9064b16` tests＋WiFi（bare）；ESP-NOW 頻道 1、peers=1、**未配對**。
- CP 暫時冇 UI（bare）；要回 UI 可重燒 display 映像，但 WiFi 實驗會回到 heap 不足。
