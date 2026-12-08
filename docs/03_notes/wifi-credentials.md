# Wi-Fi 憑證管理（SSID／Password，最多 10 組）

> 2026-11-10 參考舊專案 `slave/lib/sys/network_manager.py` 移植到 C。
> **2026-12-07 儲存改到 NCSTORE**（`/data/cache/store.ncst`）：
> 唔再用 NVS `nccred`，因為憑證係**權威用家資料**，要一個位置存多組、
> 要睇得到（WebMaster）、而且**冇編 WiFi 都要寫得入／讀得到**。
> 格式與寫入規則見 [state-storage-format.md §13](state-storage-format.md)。

---

## 1. 從舊專案保留的行為

| 行為 | 舊專案 | 現在 |
|---|---|---|
| 數量 | `CRED_MAX = 10` | ✅ 一樣（`NC_CRED_MAX`） |
| 儲存 | btree／NVS `wifi_credentials` | **NCSTORE**（同一個 TLV 信封） |
| 更新 | 已存在 → 更新密碼、移到最尾（最近使用） | ✅ 一樣 |
| 新增 | 未滿 → 加尾；滿 → 丟最舊（slot 0） | ✅ 一樣 |
| config 相容 | `wifi.ssid`＋`ssid_pw` 作預設／hidden | ✅ 一樣，另加 `credentials[]` 一次性 seed |
| 掃描 | 掃一次、按 RSSI 排序 | ✅ 一樣（32 筆上限） |
| 連線順序 | ① 掃描到的已存 SSID → ② hidden／其餘盲連 | ✅ 一樣 |
| 成功 | 記住「最近用」並排最後 | ✅ `nc_cred_mark_good()` |
| 失敗 | STA 保留、週期重試 | **已改**：只試一輪就停手（見 §4） |

---

## 2. 儲存（NCSTORE）

| 項 | 值 |
|---|---|
| 檔案 | `/data/cache/store.ncst`（權威，**唔可以刪**；`.bak` 為 last-known-good） |
| magic | `"NCSTORE\0"`（8 B，同 NCSTATE 同信封、同 record 格式） |
| key | `0x0E <slot> 01` = ssid（BYTES ≤32）、`0x0E <slot> 02` = pw（BYTES ≤64） |
| last_good | `0x0E0000FF`（u32；`0xFFFFFFFF` = 冇） |
| 次序 | **slot 0..9 = 嘗試次序**；最近成功的排最後 |
| 明文 | 是（FAT 本地）；API／log **永遠唔回密碼** |

**寫入規則**（全部在 `nc_state_db.c`）：

- atomic：`.tmp` → `fflush` → `fsync` → 舊主檔 → `.bak` → `rename`。
- **同值寫入唔算 dirty**：每次開機 `mark_good` 唔會白白重寫 FAT。
- 主檔壞／唔見 → 自動由 `.bak` 復原；復原後第一次寫入**唔會**拿壞檔蓋好備份。
- `nc_cred_clear()` 連 `.bak` 一齊刪（唔可以 clear 完仲救得返舊密碼）。

---

## 3. API

權威實作在 `firmware/components/sys/state/nc_cred.c`（**不受 `CONFIG_NETCORE_WIFI` 影響**）：

```c
esp_err_t nc_cred_boot(void);                  // 開機讀 DB（可重複、已讀就 no-op）
int       nc_cred_count(void);
esp_err_t nc_cred_get(int i, char *ssid, size_t scap, char *pw, size_t pcap);
esp_err_t nc_cred_add(const char *ssid, const char *pw);
esp_err_t nc_cred_remove(const char *ssid);
esp_err_t nc_cred_clear(void);
esp_err_t nc_cred_mark_good(const char *ssid); // 連線成功：last_good + 排最後
const char *nc_cred_last_good(void);           // "" = 冇
size_t    nc_cred_json(char *buf, size_t cap); // count／last／ssids（冇密碼）
```

`firmware/main/nc_wifi.h` 保留舊名的 **wrapper**（實作全部轉去 `nc_cred_*`）：
`nc_wifi_cred_count/ssids/add/remove/clear/json`。
不變的原因：這些是「憑證」而不是「Wi-Fi 通道」，搬出 `#if CONFIG_NETCORE_WIFI`
之後，冇編 WiFi 的板仍然可以預先寫入（換 firmware 之後即刻用）。

---

## 4. 開機與連線流程

```text
nc_cred_boot()（B02 之後）
  → 冇 load 過就 nc_db_load(/data/cache/store.ncst)
  → 主檔壞／唔見 → 試 .bak（log 明示）
nc_wifi_boot()
  → 讀 network.json（wifi.enable / mode / ssid / ssid_pw / credentials[]）
  → DB 完全空白時，用 credentials[] seed 一次（之後以 DB 為準）
  → 冇任何憑證 → off_no_cred（0 heap）
  → 有 → esp_wifi_init / start → wifi_mgr task（1 輪）
```

`wifi_mgr` 每一輪：

1. 掃描（`esp_wifi_scan_start(..., true)`），RSSI 由強到弱。
2. 掃描到的 AP 逐個對已存憑證；配對到就 `try_connect()`（timeout 15 s）。
3. 掃描不到的（hidden）／其餘憑證 → 盲連一次。
4. 成功：`nc_cred_mark_good(ssid)`（排最後＋寫 `last_good`）。
5. **失敗：只試一輪就停手**，唔會每 30 秒再掃一次（會週期性鎖 channel，
   把已連上的 AP 拖慢；實測 36 秒一次）。重連由 `0xF02C WIFI_STA` 喚醒。

> 舊版文件寫「每 30 秒重試」——已撤回；現在係「連不上就停，等外部事件」。

---

## 5. 狀態與指令

`STATUS keys=wifi`（不含密碼）：

```json
{"compiled":1,"state":"on","enabled":1,"ssid":"...","ip":1,
 "rssi":-45,"cred":2,"scanning":0,"connected":1,
 "creds":{"count":2,"last":"home","ssids":["office","home"]}}
```

- `cred` = 已存組數；`creds` = 完整清單（只露 ssid）。
- 未編 WiFi 時仍然有 `cred`／`creds`（憑證住 NCSTORE，同編譯開關無關）。

寫入：正式通道係 `0x1103 STATUS_SET`（lab 建置仍然保留 `0xF038 WIFI_CRED`，
兩者都經 `nc_cred_*` 寫同一個 NCSTORE）：

```json
0x1103 STATUS_SET  {"wifi":{"cred":{"add":{"ssid":"home","pw":"secret"}}}}
0x1103 STATUS_SET  {"wifi":{"cred":{"del":{"ssid":"home"}}}}
0x1103 STATUS_SET  {"wifi":{"cred":{"good":{"ssid":"home"}}}}
0x1103 STATUS_SET  {"wifi":{"cred":{"clear":1}}}
0x1103 STATUS_SET  {"wifi":{"cred":{"list":1}}}
```

回 `0x1104 STATUS_ACK`，`message` 例：`cred add -> ok；n=2 last="home" ssids=["office","home"]`。
協議細節見 [commands.md](../01_protocol/commands.md)。

---

## 6. Config 風格（兼容舊專案）

`network.json` 的 `wifi` 段：

```json
"wifi": {
  "enable": 1,
  "mode": "sta",
  "ssid": "",
  "ssid_pw": "",
  "credentials": [
    { "ssid": "my-ap", "pw": "..." }
  ]
}
```

- `ssid_pw` 為主；兼容 `password_pw`／`password`。
- `credentials[]` **只喺 DB 完全空白時 seed 一次**；之後以 DB 為準
  （否則用家新加嘅 SSID 會被舊 JSON 蓋走）。
- `wifi.enable=0` → 唔初始化（0 heap）；`mode` 仍然只支援 `sta`。

---

## 7. 未完成／要注意

| 項目 | 狀態 |
|---|---|
| 自動掃描配對、連線 | ✅ 上板已通（NVS 時代：A 板 TestAP） |
| 憑證改存 NCSTORE | ✅ 2026-12-07 落地；host test 覆蓋 add／remove／clear／上限／`.bak` 復原 |
| AP fallback（STA 失敗起 AP） | ⏸ 未移植 |
| `wifi.mode = ap / apsta` | ⏸ 仍只支援 sta |
| 多組憑證的 priority／RSSI 加權 | 目前按掃描 RSSI，不是每組憑證自己的偏好 |
| 憑證加密 | ❌ 明文（舊專案 btree 亦明文）；之後可考慮 FAT 加密或 NVS encryption |
| driver.json runtime 覆蓋 | ⏸ 未接 |

**舊紀錄（NVS 時代，2026-11）**：B 板 add／list／remove／clear＋重開機後仍在；
A 板 `wifi.enable=1` 掃描→配對→連上 TestAP。過程修了兩個 reset：
NVS namespace `wifi` → `nccred`；`wifi_ap_record_t aps[32]` 由 task stack 移去 BSS。
（NVS 儲存已於 2026-12-07 被 NCSTORE 取代，以上只作歷史。）

---

## 8. 上板實測：NCSTORE 憑證（CP-F，2026-12-07）

CP-F **冇編 Wi-Fi**（內部 RAM 唔夠：Wi-Fi 總成本 ~147 KB，見
[s3-wifi-budget-2026-12-05.md](s3-wifi-budget-2026-12-05.md)），但憑證層照跑 —— 正好驗證
「先寫入、後編 WiFi」：換 firmware（把 WiFi 編入）之後同一份 DB 即刻用得著。

| 動作 | 結果 |
|---|---|
| `add Lab-A-2G` | `n=1`；`/data/cache/store.ncst` 62 B（之前冇檔） |
| `add Lab-B-5G` | `n=2`；86 B、`generation 2` |
| `good Lab-A-2G` | 次序 `["Lab-B-5G","Lab-A-2G"]`、`last="Lab-A-2G"`、93 B |
| reboot | `status?keys=wifi` → `cred:2`、`creds.ssids:["Lab-B-5G","Lab-A-2G"]`（由檔案重新載入）✅ |
| `del Lab-B-5G` | `n=1`；`del No-Such` → `ESP_ERR_NOT_FOUND` |
| `clear` | `n=0`；41 B（只剩 `cred.last = 0xFFFFFFFF`）、`generation 6` |
| 開機成本 | `status cfg.t`：`cfg_us 32024`、`state_us 4188`（fast）、`store_us 3150` |
| Web 檢視器 | magic `NCSTORE`、`generation`、`cred[slot].ssid`、pw 顯示「已遮蔽」 |

- **`last_good` 跟 slot 移位**：add／remove 會令 slot 前移，所以重排之後用 **ssid**
  重新定位（刪走前面一組唔會指錯／指空；刪走它本身才清成 `NONE`）。
  host test `ncStore_test` §5b 有覆蓋。
- **密碼唔會經任何介面輸出**：`creds` JSON 只有 ssid；WebMaster `ncbin` 把
  `cred[*].pw` 的 `value_text` 換成「••••••（已遮蔽）」，連工具／截圖／log 都冇明文。

