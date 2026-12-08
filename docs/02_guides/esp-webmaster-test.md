# ESP WebMaster 上板驗收（CDC FAT）

> 2026-11-12。對象：有 ESP-IDF 的機器 ＋ S3 或 P4 板。
> UI：`web_tools/`（程式喺 `web_tools/webmaster/`）；協議：[file-transfer.md](../03_notes/file-transfer.md)。
>
> **2026-11-14 更新**：序列埠由 WebMaster server 獨佔；AI／其他工具請用 REST API
> （`X-Actor: ai`），唔好再直接開 COM。共享 log／IDE／ESPTOOL 見
> [`web_tools/README.md`](../../web_tools/README.md)。
>
> **2026-11-18 更新**：網頁工具全部收喺 **`web_tools/`**（程式喺 `web_tools/webmaster/`）；
> 加咗 Windows 入口（`web_tools\WebMaster.bat` / `web_tools\web.ps1`）同 UI 的
> 「啟動」頁。下面第 0 節有平台對照。

---

## 0. 前置

```bash
# 1) build + flash（有 IDF 的機）
python make.py build s3 --tests
python make.py flash s3
# 或 P4
python make.py build p4
python make.py flash p4
```

```powershell
# 2a) 起 UI — Windows（repo 根）
.\web_tools\WebMaster.bat                        # 雙擊亦可；預設模擬裝置
.\web_tools\web.ps1 -Serial COM13                # 真板（S3 原生 USB CDC）
.\web_tools\web.ps1 -Serial COM13 -Port 8011 -AutoPort
```

```bash
# 2b) 起 UI — macOS／Linux（repo 根）
./web_tools/web.sh --serial /dev/cu.usbmodemXXXX   # 或者唔加參數：開 UI 後喺左邊揀 port
```

`WebMaster.bat` 只係揀 Python 再交棒俾 `web.ps1`（唔使改 ExecutionPolicy）；第一次跑
會自動建 `web_tools\webmaster\.venv`、裝 deps，之後直接起 server。

P4 注意：**CDC（NC4）同 OTG/MSC 係兩個孔**。要 NC4 就插 OTG 孔（HS PHY，
COM13）；JTAG 孔（COM21）只係 console。

> 唔確定邊個腳本啱你部機？開 UI 左邊 **「啟動」** 頁：分類 × 平台一覽、有「你嘅平台」
> 高亮、可複製指令、可睇腳本全文（只讀）。

---

## 1. 連線 / 狀態

| 檢查 | 預期 |
|---|---|
| `/api/info` | `connected:true`、`port` 正確 |
| 設備頁 `sys` | `chip` = esp32s3 / esp32p4、`fw` 有版本、`up_s` 遞增 |
| `storage` | `mode` = `app` 或 `usb`；`free` / `total` 有數字（bytes） |
| 終端 | 見到 `0x1102` 同 log 行（`I (…) …`） |

如果 `mode=usb`：FAT 在主機手上，寫入會 `err_busy`。按 **接管 FAT**
（`0x1103 {"System":{"file_mode":1}}`）再試。

---

## 2. 檔案（CDC FAT）

### 2.1 索引 / 檔案樹（**刷新** 與 **重建** 是兩件事）
- **IDE 檔案樹**左上角有兩粒（舊「檔案」頁已併入 IDE）：
  - **⟳ 刷新**：只 `GET /api/manifest` 重讀索引（**唔會掃描**，即時）。
  - **重建索引**：`0x200B FILE_SCAN` 全量重掃（重算所有 sha，幾百 KB FAT 約 1–2 s）。
- 索引檔係 **`/cache/manifest.ncst`（NCMANIF）**，唔再係 `/manifest.json`。
- **正常情況唔需要按重建**：上傳／儲存／刪除／confirm 之後 firmware 會自動 append
  一筆（實測 0.5 s 內），UI 亦只會「刷新」；`undo` 才會由 firmware 全量重建。
- 開機如果見到冇索引檔，firmware 會自動建一次（背景 tick，唔 block 指令）。
- 預期終端：`FILE_SCAN` log（按重建時）；之後 `«frame 0x2006 …»`（索引下載）。
- pending 由 manifest 的 `p` 顯示；confirm 後再 scan，`p` 應變 0。

### 2.2 上傳（新檔）
1. 拖拉一個細 JSON 到根目錄（例如 `test.json`，內容 `{"a":1}`）
2. 預期：`BEGIN → CHUNK → END`，終端見 `0x2004` ACK、`0x2006`
3. 列表出現 `test.json`，**pending = 0**（本來冇舊檔）

### 2.3 覆蓋 / 自動 confirm
1. 再上傳同一檔（內容改成 `{"a":2}`）
2. **server 喺 END 後自動送 `0x2008`**；列表**唔應該**出現「待確認」
   - 終端順序：`0x2003` → `0x2006`（END）→ `0x2008` → `0x2006`（confirm）
   - `0x2006` 的 `pending=0`
3. 例外：如果 confirm 失敗，才會顯示黃色「待確認」；按 **確認** 重試。
4. 協議層的 `0x200A UNDO` 仍然存在，但 UI 正常流程唔會再有 pending 可 undo；
   要測 undo 請用 raw client 先製造 pending。

### 2.4 下載 / 編輯
1. 點 `test.json` → 編輯器打開
2. 改內容 → 儲存 → 重新整理 → 內容仍在
3. 下載 → 檔案大小／內容一致（SHA 由 `FILE_END` 驗過）

### 2.5 刪除
- 按 **刪除** → 列表消失；`0x2006 exists=0`

### 2.6 大檔
- 上傳 100–500 KB 的 `.bin`：每包 4 KB、逐包 ACK
- 預期速度：受 CDC ＋ FAT 寫入限制（大約 100–300 KB/s）
- 中途拔線：30 秒後 session 自動 abort；重新連線可再上傳

---

## 3. OTA

1. 固件頁拖 `artifacts/<board>.bin`
2. 核對 SHA-256
3. **UI 會先讀 `STATUS_GET keys=sys` 的 `chip`，同 image 檔名比對**：
   - `esp32p4` vs `esp32s3` 唔一致 → 直接拒絕
   - 舊 firmware 冇 `chip` 欄位 → 彈 warning，要你自行確認
4. 開始 OTA → 進度；完成後 APPLY
5. 板子重啟、CDC 短暫消失；重新連線
6. `sys.fw` 應顯示新版本

> 速度參考（2026-11-14）：S3（TinyUSB CDC）661 KB ≈ **6.8 s（~97 KB/s）**；
> P4（USB-Serial-JTAG）1.06 MB ≈ **175 s（~6 KB/s）**。USJ 本來就慢，見
> [usb-config §0.1](../03_notes/usb-config.md)；大批量更新建議走 CDC 或留 USB 線。

---

## 4. 失敗模式對照

| 症狀 | 檢查 |
|---|---|
| 開唔到 COM | server 已獨佔；先停舊 server／燒錄器。AI 用 REST，唔好直接開 COM |
| `err_busy` | `storage.mode=usb` → 先接管 FAT；或上一個 session 未清（等 30 秒） |
| `err_no_space` | `storage.free` 太細；先刪舊 effects |
| `err_sha_mismatch` | 傳輸掉包／CRC；重試由頭再上（v1 冇續傳） |
| 檔案頁空白／冇索引 | 先按「⟳ 刷新」；仍然空才按「重建索引」；確認 `storage.mode=app` |
| 寫入後 reboot 消失 | 未 END 完成／未確認 `.bak`；睇 `0x2006` 的 pending |
| P4 冇反應 | 插錯孔（JTAG vs OTG） |

---

## 6. 救磚（錯刷／開機 loop／USB 唔再枚舉）

> 2026-11-12 真實案例：用手指 OTA 把 **S3-N16R8 映像**推去一塊 **ESP32-S3 4MB
> （Matrix 類）**，APPLY 後板子不再枚舉。`recover.py` 已成功偵測
> `ESP32-S3 / 4MB`、寫入 Matrix 映像並通過 hash 驗證；但板子停喺 ROM，
> 要**人手拔插 USB**（RTS reset 無效）才會跳去 app。

1. **拔 USB**，等 5 秒。
2. **按住 BOOT**，插 USB（或 tap RESET），放開 BOOT → 入 ROM download mode。
   - **P4**：ROM download 只喺 **USB-Serial-JTAG 孔**（COM21 類）或 UART0；
     OTG 孔未必有 ROM USB。兩個孔都試。
   - **S3**：同一個 USB 孔就會變 ROM（`303A:1001`）。
3. 睇新 port：
   ```bash
   python -c "from serial.tools import list_ports; print([p.device for p in list_ports.comports()])"
   ```
4. 用 `recover.py` 自動睇晶片／flash size，揀 `artifacts/recovery/` 對應映像：
   ```bash
   cd web_tools/webmaster
   python recover.py --port COM25 --dry-run   # 先睇命令
   python recover.py --port COM25             # 真燒
   ```
   對應表：

   | 偵測 | recovery 目錄 | bootloader offset |
   |---|---|---|
   | ESP32-P4 / 16MB | `ESP32-P4-FireBeetle2`（舊名 `ESP32-P4-C6`） | `0x2000` |
   | ESP32-P4 / 32MB | `ESP32-P4-ETH` | `0x2000` |
   | ESP32-S3 / 16MB | `ESP32-S3-N16R8` | `0x0` |
   | ESP32-S3 / 4MB | `ESP32-S3-Matrix` | `0x0` |

5. 燒完拔插 USB，重新開 UI 連 CDC。

> 如果 `esptool` 連唔到：確認 BOOT 時序、換線、換孔；P4 一定要試
> USB-Serial-JTAG 孔（板上兩個 USB-C 的分工見
> [p4-usb.md](../03_notes/p4-usb.md)）。

---

## 7. 啟動頁（唔使板都測得）

開 UI → 左邊第一項 **🚀 啟動**：

| 檢查 | 預期 |
|---|---|
| 平台偵測 | 你部機的按鈕（Windows／macOS／Linux）係綠色選中；`偵測我嘅平台` 會重設為自動 |
| 分類層級 | 見到「網頁工作臺」「建置／燒錄」等分組；空分類**唔會**顯示 |
| 本機卡片 | `web_tools\WebMaster.bat`／`web.ps1`（Windows）或 `web_tools/web.sh`（macOS／Linux）有綠框＋「你嘅平台」 |
| 其他平台 | 變暗但仲喺度；`.sh` 徽章係 `macOS／Linux` |
| 複製指令 | 按「複製指令」→ toast「已複製」；貼出嚟係 `.\web_tools\WebMaster.bat`／`./web_tools/web.sh`（由 repo 根起算）；卡片有 `web_tools/` 位置徽章 |
| 睇內容 | 按「睇內容」→ 下面顯示腳本全文＋大小；**冇任何副作用**（WebMaster 唔會執行腳本） |
| 適用數 | 每個分組右上角 `n/m`＝你平台適用數／總數 |

API 自檢：

```bash
curl -s http://127.0.0.1:8010/api/scripts | python -m json.tool | head -30
curl -s 'http://127.0.0.1:8010/api/scripts/one?rel=web_tools/web.sh' | python -m json.tool | head -10
# 防穿越：以下應該全部 404
curl -s -o /dev/null -w '%{http_code}\n' 'http://127.0.0.1:8010/api/scripts/one?rel=../web.sh'
```

IDE 格式化自檢（server 側）：

```bash
curl -s -X POST http://127.0.0.1:8010/api/format -H 'Content-Type: application/json' \
  -d '{"path":"/config/x.json","text":"{\"a\":1}"}'
# → {"ok":true,"data":{"text":"{\n  \"a\": 1\n}\n", ...}}

# 最內層一行過（多個 scalar 成員會擠同一行、scalar array 冇空格）
curl -s -X POST http://127.0.0.1:8010/api/format -H 'Content-Type: application/json' \
  -d '{"path":"/config/tasks.json","text":"{\"tasks\":[{\"name\":\"display\",\"level\":4,\"affinity\":[0,1],\"prio\":5}]}"}'
# → ... "{\n  \"tasks\": [\n    {\n      \"name\": \"display\",\"level\": 4,\"affinity\": [0,1],\"prio\": 5\n    }\n  ]\n}\n"

curl -s -X POST http://127.0.0.1:8010/api/format -H 'Content-Type: application/json' \
  -d '{"path":"/config/x.json","text":"{\"a\":}"}'
# → {"ok":false,"detail":{"msg":"Expecting value","line":1,"col":6}}（唔會有 text）
```

---

## 8. 要留低嘅證據

- 終端 `.log`（下載按鈕）
- `STATUS_GET keys=sys,storage` 的 JSON
- 上傳／下載的 sha256（UI 有顯示）
- 如果 build 失敗：`make.py build` 的完整 error

把以上貼返俾我，就可以對住真實行為修 firmware。
