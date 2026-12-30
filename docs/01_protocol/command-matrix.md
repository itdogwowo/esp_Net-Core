# mp_Net-Core → esp_Net-Core 指令對照與遷移計劃（2026-12-05）

> **2026-12-22 大掃除**：本文件引用嘅 `modules/lab/*` 一次性 lab 已移除（清單／方法見 [modules/lab/README.md](../../modules/lab/README.md)）；方法同結果保留喺本文件。
> **2026-12-30 更新**：pixel `0x3101`–`0x3108` 已全部實作並集中到
> `components/action/pixel_action/`；本文件下面的逐條表係 2026-12-05 快照，
> **最新覆蓋率／缺口以 [`commands.md` §4](commands.md) 為準**。
> **2026-12-30 第二輪**：`0x10xx` sys 搬入 `action/sys_action/`、`0x1101`／`0x1103`／
> `0x1105` status 搬入 `action/status_action/`；`main.c` 已冇產品 handler。

> mp_Net-Core（MicroPython）有 **113 條**協議指令；esp_Net-Core（C）release 註冊 **27 條**
> （2026-12-05 快照；2026-12-30 已係 **49 條**，見 commands.md §4）；
> （＋pixel build 的 0x31xx／0xF0xx）。四板 RS-485 測試台（Master 0x0001＋Slave 0011–0013）
> 已經證明 status／file／ota／identify 這批可用；這份文件列出逐條對照、缺口同遷移次序。

圖例：✅ 已實作 ｜ 🔁 回覆自動產生（由請求 handler 回）｜ 🟡 部分（語意未齊）｜ ❌ 未實作

## 0. 結論（缺口分佈）

| 領域 | mp 條數 | esp 已有 | 缺口重點 |
|---|---:|---:|---|
| sys | 23 | 6＋1 回覆 | SET_MASTER 語意未齊、SYS_TASK_SET／TIME_SYNC／WIFI/WEB_CTRL／NET_START／DISCOVER |
| status | 4 | 4 | `0x1101`／`0x1103` 住 `action/status_action`；`0x1104` 只係回覆號（`0x1103` 原住 file 表，2026-12-30 已搬） |
| heartbeat／now | 5 | 0 | ESP-NOW 專用；四板 RS-485 測試台暫時唔需要 |
| hw | 9 | 3（`1401`／`1402`＋`1409` 回覆） | 0x1403–0x1408 SPEED_* **唔遷移**（用戶定案：baud 由 config 決定，提速係手動技巧，唔關協議） |
| bench | 4 | 0（只 `--tests` 4） | 舊 bench release 未註冊；esp 另有 0xF0xx（見 commands.md §3） |
| file | 16 | 9＋3 回覆 | MOVE／PROMOTE／PARTIAL_QUERY |
| ota | 21 | 9＋6 回覆 | LAST／PARTITION_STATUS／VERIFY |
| stream | 8 | 0 | 串流，最後 |
| pixel | 8 | 8 | 0（語義偏差：brightness／MODE_STOP ACK／count 250／DEV） |
| audio | 13 | 0 | 最後 |
| waiting_to_trash | 2 | 0 | 不知名舊域，最後 |

## 1. 指令對照表

### sys

| cmd | name | esp | 備註 |
|---|---|---|---|
| `0x1001` | DISCOVER | ❌ |  |
| `0x1002` | SLAVE_ANNOUNCE | ✅ |  |
| `0x1004` | SYS_CTRL | ❌ |  |
| `0x1005` | SYS_TASK_QUERY | ✅ |  |
| `0x1006` | SYS_TASK_RSP | 🔁 |  |
| `0x1007` | SYS_TASK_SET | ❌ |  |
| `0x1008` | WIFI_CTRL | ❌ |  |
| `0x1009` | WEB_CTRL | ❌ |  |
| `0x100A` | TIME_SYNC | ❌ |  |
| `0x100B` | TIME_SYNC_RSP | ❌ |  |
| `0x100C` | TIME_OFFSET_APPLY | ❌ |  |
| `0x100D` | IDENTIFY_REQ | ✅ |  |
| `0x100E` | IDENTIFY_RSP | 🔁 |  |
| `0x100F` | REBOOT | ✅ |  |
| `0x1010` | WREPL_CTRL | ❌ |  |
| `0x1011` | WREPL_RSP | ❌ |  |
| `0x1012` | NET_START | ❌ |  |
| `0x1013` | NET_START_RSP | ❌ |  |
| `0x1014` | GET_IP | ❌ |  |
| `0x1015` | IP_RSP | ❌ |  |
| `0x1016` | SET_MASTER | 🟡 | 只有 master_cid（NVS）；缺 master_mac／role／pair_claimed／解除語意 |
| `0x1017` | WEBUI_CTRL | ❌ |  |
| `0x1018` | WEBUI_RSP | ❌ |  |

### status

| cmd | name | esp | 備註 |
|---|---|---|---|
| `0x1101` | STATUS_GET | ✅ |  |
| `0x1102` | STATUS_RSP | 🔁 |  |
| `0x1103` | STATUS_SET | ✅ |  |
| `0x1104` | STATUS_ACK | ✅ | 2026-12-30 核對：`status_action` 的 `on_status_set`／`file_action` 的 `on_file_mkdir` 發 |

### heartbeat

| cmd | name | esp | 備註 |
|---|---|---|---|
| `0x1201` | HEARTBEAT | ❌ |  |
| `0x1202` | HEARTBEAT_ACK | ❌ |  |

### now

| cmd | name | esp | 備註 |
|---|---|---|---|
| `0x1301` | NOW_INIT | ❌ |  |
| `0x1302` | NOW_SEND_HB | ❌ |  |
| `0x1303` | NOW_STATS | ❌ |  |

### hw

| cmd | name | esp | 備註 |
|---|---|---|---|
| `0x1401` | HW_CTL | ✅ | 舊 hw_actions 遷移：PIN／PWM／VBTN／enc_delta（單向；廣播執行） |
| `0x1402` | HW_QUERY | ✅ | 回 `0x1409`；PWM 有實作，I2C scan 2026-12-22 已接 |
| `0x1403` | SPEED_SET | ❌ | 唔遷移：baud 由 config 決定（手動技巧） |
| `0x1404` | SPEED_ACK | ❌ | 同上 |
| `0x1405` | SPEED_COMMIT | ❌ | 同上 |
| `0x1406` | SPEED_REVERT | ❌ | 同上 |
| `0x1407` | SPEED_QUERY | ❌ | 同上 |
| `0x1408` | SPEED_STATUS | ❌ | 同上 |
| `0x1409` | HW_QUERY_RSP | ✅ | `hw_action` 的 `on_hw_query` 發 |

### waiting_to_trash

| cmd | name | esp | 備註 |
|---|---|---|---|
| `0x1501` | WTT_CTL | ❌ |  |
| `0x1502` | WTT_STATUS | ❌ |  |

### bench

| cmd | name | esp | 備註 |
|---|---|---|---|
| `0x1811` | BENCH_READY | 🟡 | 只在 `--tests`（`modules/lab/components/test_action`）；release 未註冊 |
| `0x1812` | BENCH_DATA | 🟡 | 同上 |
| `0x1813` | BENCH_RESULT | 🟡 | 同上 |
| `0x1814` | BENCH_REPORT | 🟡 | 同上（由 `bench_report` 發回覆） |

### file

| cmd | name | esp | 備註 |
|---|---|---|---|
| `0x2001` | FILE_BEGIN | ✅ |  |
| `0x2002` | FILE_CHUNK | ✅ |  |
| `0x2003` | FILE_END | ✅ |  |
| `0x2004` | FILE_ACK | 🔁 |  |
| `0x2005` | FILE_QUERY | ✅ |  |
| `0x2006` | FILE_QUERY_RSP | 🔁 |  |
| `0x2007` | FILE_READ | ✅ |  |
| `0x2008` | FILE_CONFIRM | ✅ |  |
| `0x2009` | FILE_DELETE | ✅ |  |
| `0x200A` | FILE_UNDO | ✅ |  |
| `0x200B` | FILE_SCAN | ✅ |  |
| `0x200D` | FILE_MOVE | ❌ |  |
| `0x200E` | FILE_PARTIAL_QUERY | ❌ |  |
| `0x200F` | FILE_PARTIAL_RSP | ❌ |  |
| `0x2010` | FILE_ERROR_RSP | 🔁 |  |
| `0x2011` | FILE_PROMOTE | ❌ |  |

### ota

| cmd | name | esp | 備註 |
|---|---|---|---|
| `0x2201` | OTA_BEGIN | ✅ |  |
| `0x2202` | OTA_WRITE | ✅ |  |
| `0x2203` | OTA_END | ✅ |  |
| `0x2204` | OTA_ACK | 🔁 |  |
| `0x2205` | OTA_ABORT | ✅ |  |
| `0x2206` | OTA_VERSION_QUERY | ✅ |  |
| `0x2207` | OTA_VERSION_RSP | 🔁 |  |
| `0x2210` | OTA_CAPS_QUERY | ✅ |  |
| `0x2211` | OTA_CAPS_RSP | 🔁 |  |
| `0x2212` | OTA_LAST_QUERY | ❌ |  |
| `0x2213` | OTA_LAST_RSP | ❌ |  |
| `0x2214` | OTA_PARTITION_STATUS | ❌ |  |
| `0x2215` | OTA_PARTITION_STATUS_RSP | ❌ |  |
| `0x2216` | OTA_VERIFY | ❌ |  |
| `0x2217` | OTA_VERIFY_RSP | ❌ |  |
| `0x2218` | OTA_PROGRESS_QUERY | ✅ |  |
| `0x2219` | OTA_PROGRESS_RSP | 🔁 |  |
| `0x221A` | OTA_STATE_QUERY | ✅ |  |
| `0x221B` | OTA_STATE_RSP | 🔁 |  |
| `0x221C` | OTA_ERROR_RSP | 🔁 |  |
| `0x2220` | OTA_APPLY | ✅ |  |

### stream

| cmd | name | esp | 備註 |
|---|---|---|---|
| `0x3001` | STREAM_INFO | ❌ |  |
| `0x3002` | STREAM_STOP | ❌ |  |
| `0x3003` | STREAM_FRAME | ❌ |  |
| `0x3004` | STREAM_SEEK | ❌ |  |
| `0x3005` | STREAM_PAUSE | ❌ |  |
| `0x3008` | STREAM_READY_ACK | ❌ |  |
| `0x3009` | STREAM_STATE_SET | ❌ |  |
| `0x300A` | STREAM_PLAY | ❌ |  |

### pixel

| cmd | name | esp | 備註 |
|---|---|---|---|
| `0x3101` | MODE_LIST_QUERY | ✅ |  |
| `0x3102` | MODE_LIST_RSP | 🔁 |  |
| `0x3103` | MODE_GET | ✅ |  |
| `0x3104` | MODE_GET_RSP | 🔁 |  |
| `0x3105` | MODE_SET | ✅ |  |
| `0x3106` | MODE_STOP | ✅ |  |
| `0x3107` | MODE_DETAIL_QUERY | ✅ | 2026-12-30 起 `action/pixel_action` |
| `0x3108` | MODE_DETAIL_RSP | ✅ | 同上（兼作 remote feed 接收） |

### audio

| cmd | name | esp | 備註 |
|---|---|---|---|
| `0x3201` | AUDIO_SET | ❌ |  |
| `0x3202` | AUDIO_PLAY | ❌ |  |
| `0x3203` | AUDIO_STOP | ❌ |  |
| `0x3204` | AUDIO_PAUSE | ❌ |  |
| `0x3205` | AUDIO_SEEK | ❌ |  |
| `0x3206` | AUDIO_VOLUME | ❌ |  |
| `0x3207` | AUDIO_READY_ACK | ❌ |  |
| `0x3209` | AUDIO_PROGRAM_SET | ❌ |  |
| `0x320A` | AUDIO_LIST_QUERY | ❌ |  |
| `0x320B` | AUDIO_LIST_RSP | ❌ |  |
| `0x320C` | AUDIO_LIST_RESCAN | ❌ |  |
| `0x320D` | AUDIO_LIST_REMOVE | ❌ |  |
| `0x320E` | AUDIO_LIST_READY | ❌ |  |
## 2. 分階段遷移計劃（每階段都可以獨立上板驗收）

### P0 — 配對語意（0x1016 SET_MASTER）＋ 測試　★ 最先
**現況**：esp 只寫 `master_cid` 入 NVS；mp 的語意是「雙邊對稱的配對記錄」：
`master_cid` ＋ `master_mac`（射頻來源）＋ `role`，`0xFFFF` = **解除配對**（清乾淨、重新開放認領），
`pair_claimed`（RAM、每次開機）令「新 master 要重啟才搶得到」。

**做**：
1. `master_mac`／`role` 存入 NVS（node namespace），開機還原；
2. `SET_MASTER(0xFFFF)` → 清除＋重新開放認領；
3. `pair_claimed`（RAM）：本次開機已被認領且 cid 不同 → 忽略（要重啟）；
4. `status sys`（或新 `status node`）顯示 `master`／`role`，令拒絕看得見；
5. IDENTIFY_REQ 的 `reply_cid` **不改方向**（esp 現時已經係咁，加測試釘住）。

**驗收**：bind 0x0001 → reboot → 仍 0x0001；送 0xFFFF → 解除；再 bind 要被拒（除非重啟）；
掃描 3 塊板之後方向不變；`status` 見到 master。

### P1 —（非協議，唔遷移）baud 提速係手動技巧
**用戶定案（2026-12-05）**：baudrate 一律由 config 決定，同 NC4 協議無關。
慣例：**冇寫 = 9600（真正預設）** → **一般部署 115200** → 特殊情況（大批傳輸前）用戶手動調高。
mp 的 `0x1403–0x1408 SPEED_*` 係當時的實驗指令，**唔遷移落 esp**；提速用「改 config ＋ 重啟」
或者將來 UI 做，唔新增協議指令。

**記錄**：3 Mbps 穩定（OTA 44.9 KB/s）；4 Mbps 邊緣；5 Mbps 掉幀。

### P2 — file／ota 補齊
`FILE_MOVE 0x200D`、`FILE_PROMOTE 0x2011`、`FILE_PARTIAL_QUERY 0x200E/0x200F`；
`OTA_LAST 0x2212/13`、`OTA_PARTITION_STATUS 0x2214/15`、`OTA_VERIFY 0x2216/17`。
驗收用現有 `nc4_file.py`／`ota.py` 加子命令。

### P3 — sys 其餘：SYS_TASK_SET 0x1007、TIME_SYNC 0x100A/0x100B、DISCOVER 0x1001、
WIFI_CTRL/WEB_CTRL/NET_START（要 network 層）。
### P4 — pixel MODE_DETAIL 0x3107/0x3108（pixel build）✅ 2026-12-30 已完成（集中 `action/pixel_action`）。
### P5 — stream／audio／now／heartbeat／WTT（大工程，最後；RS-485 測試台暫時唔需要）。

## 3. 測試工具（已經有／要補）

| 工具 | 用途 | 狀態 |
|---|---|---|
| `tools/nc4.py status/raw/listen` | 逐條指令敲門 | ✅ |
| `tools/nc4_identify.py` | 0x100D 廣播掃描（碰撞測試） | ✅ |
| `tools/nc4_file.py` | file 全系列 | ✅（缺 move/promote/partial） |
| `tools/ota.py --addr` | 經橋接 OTA | ✅ |
| `modules/lab/sp485_lab/setrole.py` | 角色／cID | ✅ |
| **`tools/nc4.py status node`** | 睇 master／role | ❌ 要加（P0） |

## 4. 風險／注意

- SET_MASTER 係**唯一會改方向**的指令；IDENTIFY 只係單封回覆地址（mp 已經修過一次「掃描偷改方向」）。
- SPEED_* 一定**要有逾時回滾**，否則一改錯 baud 就永遠失聯（要靠 USB/BOOT 救）。
  今次 5 Mbps 崩潰就係例子：有 SPEED_REVERT 就可以安全試。
- 4 Mbps 曾經令 master 卡死（status §7.580）；提速上限建議 **3 Mbps**。
- 每階段都要：host tests 全綠 → 上板（四板）→ status／計數（drops=0）→ 記錄 status.md。

## 5. 下一步

1. P0：改 `SET_MASTER`（NVS：cid/mac/role/pair_claimed）＋加 `status node`，四板驗收。
2. P2：file MOVE／PROMOTE／PARTIAL、ota LAST／PARTITION／VERIFY。
3. baud 提速唔入協議（P1 已撤回）；需要時手動改 config。

## 6. 已知協議差異（唔止「有冇 handler」）

遷移時最容易踩的是**同名指令、payload 唔同**。已經確認的差異：

| 指令 | mp_Net-Core | esp_Net-Core | 影響 |
|---|---|---|---|
| `0x100D IDENTIFY_REQ` | 5 B：`reply_cid u16`＋`timeout u16`＋`force u8` | **6 B：加 `ver u8` 在最前**（`NC4_DISC_VER=1`） | mp 主機工具發 5 B 會被 esp 直接忽略（版本唔對） |
| `0x100E IDENTIFY_RSP` | cid＋slave_id＋IP | ver＋cid＋role＋mac(6)＋fw_hash＋app_hash＋up_s＋caps | 主機解析要分開兩套 |
| `0x1002 SLAVE_ANNOUNCE` | slave_id＋pixel_count＋hw_version | 同上面 RSP 的節點描述（mac／hashes／caps） | 同上 |
| `0x1016 SET_MASTER` | cid＋mac＋role＋pair_claimed；`0xFFFF`＝解除 | 只寫 master_cid（NVS）；`0xFFFF` 只係哨兵 | 要補 P0 |
| `0x1101 STATUS_GET` | key 字串 | key 路徑＋分頁（`more`）＋size guard（`block_too_big`） | 大 key 要用 raw 分批 |

## 7. 配對測試（2026-12-05，esp 現況）

用 Master `0x0001` 對 Slave `0x0013`，由**回覆幀的 ADDR 欄**讀出對方的 `master_cid`：

| 動作 | `master_cid` | 判斷 |
|---|---|---|
| 起始 | `0x0001` | ✅ 之前 SET_MASTER 生效 |
| 送 `SET_MASTER(0xFFFF)` | `0xFFFF` | ✅ 解除（哨兵）有效 |
| 送 `SET_MASTER(0x0001)` | `0x0001` | ✅ 重新綁定 |
| 送 `IDENTIFY_REQ`（reply_cid 0xABCD） | 仍 `0x0001` | ✅ 點名**唔會**改方向（但 5 B 格式唔通，要用 6 B） |
| REBOOT `0x0013` | 仍 `0x0001` | ✅ NVS 持久 |

**未有（P0 要補）**：`master_mac`／`role`、`pair_claimed`（本次開機先到先得）、解除時清乾淨、
`status node` 睇得到 master／role。
