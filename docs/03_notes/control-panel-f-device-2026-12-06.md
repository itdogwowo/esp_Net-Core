# 實機記錄：Control-Panel-F（2026-12-06）

## 身份

| 項目 | 值 |
|---|---|
| 板 | ESP32-S3 **Control-Panel-F** |
| 序列埠 | `/dev/cu.usbmodem11401`（USB JTAG/serial debug unit，VID:PID 303A:1001） |
| **MAC** | **`68:EE:8F:41:98:30`**（網頁 API `0x100D → 0x100E` 實讀；esptool `read_mac` 交叉確認；同時係 USB-JTAG 序列） |
| cid | `0x9830`（38960） |
| 韌體 | `fw 0ed125c`／`app 4dcfc745`／`idf v6.1.1-dirty` |
| Flash／PSRAM | 16 MB／8 MB（esptool 實讀 16MB） |
| 顯示 | ST7789 320×240、rot 90、light theme `traework`、11 頁 |

## MAC／身份：只用網頁 API（不需 esptool）

WebMaster 的 `/api/cmd` 可以直接打 NC4 指令；`0x100E IDENTIFY_RSP` payload 有 MAC：

```bash
curl -s -X POST http://127.0.0.1:8011/api/cmd -H 'Content-Type: application/json' \
  -d '{"cmd":"0x100D","payload_hex":"01ffff000000","expect":["0x100E"],"timeout":3}'
# hex: 01 3098 02 68ee8f419830 b1242875 45c7cf4d ad000000 00000000
#      ver cid  role mac[6]           fw       app       up_s     caps
# → cid=0x9830, role=2(slave), MAC=68:EE:8F:41:98:30
```

- 好處：**唔需要開序列埠／esptool／額外權限**，只要 WebMaster 已經連上板（HTTP 127.0.0.1）。
- 之前用 esptool 只係想交叉確認（同一個 MAC）；日常查身份用 `/api/cmd` 就夠。
- 只有「WebMaster 程序本身」需要開序列埠權限；之後所有操作（status／file／reboot／NC4）都係 HTTP API。

## UI 熱載入（已實測）

- 頁面來源優先次序：FAT `/data/ui/pages/<id>.json` → 內嵌 pack。
- 開機頁：FAT `/data/ui/start`（純文字 page id）優先過 `ui_design/project.json` 的 start。
- **WebMaster 檔案 API 的路徑前綴係 FS base**：`PUT /api/file?path=/ui/pages/x.json`
  實際寫入裝置 `/data/ui/pages/x.json`（`map_path()` 會加 `/data`）；寫 `/data/...` 會落到
  `/data/data/...`，UI 讀唔到。
- 建目錄：NC4 `0x200C FILE_MKDIR`（payload = str_u16 path）。
- 部署步驟（本次）：
  1. `0x200C "/ui/pages"` 建目錄；
  2. `PUT /api/file?path=/ui/pages/control_panel.json`（RenderDock 控制面板翻譯稿）；
  3. `PUT /api/file?path=/ui/start`，內容 `control_panel`；
  4. `POST /api/reboot`。
- 結果：`display.ui = {page:"control_panel", src:"fat", reloads:1, errors:0}` —— **已上屏**。
- 還原：刪 `/data/ui/start`＋`/data/ui/pages/control_panel.json`（API path 用 `/ui/start`、`/ui/pages/...`）
  再 reboot，即回內嵌 `launcher`。

## 本次上屏內容（翻譯稿）

- 檔案：`ui_design/targets/renderdock-glass/fw/control_panel.json`（**唔入 build**；只作熱載入）。
- 近似 RenderDock 設計：深色底、三行模式（中心 `Sweet Rain` 用 numXL／上下 numS）、
  亮度 slider（bind `state:disp.brightness`）、計時 00:30＋進度條。
- 限制（下一步要補）：
  - LVGL spec 冇 iOS 輪式的縮放／透視／動畫；中心大字＋上下細字只能靜態近似。
  - 韌體 `disp.brightness` 是 **0–100**（設計稿是 0–31）；slider range 固定 0–100。
  - `display.ui.nav = 0`：頁面目前冇可聚焦項（模式列是 label，唔會入 nav）；
    亮度 slider 未有 nav／edit 行為。
  - 模式資料未接 provider；計時是靜態文字。

## 配對／取模式邏輯（esp_Net-Core 現況）

| 能力 | 狀態 | 位置 |
|---|---|---|
| `0x100D IDENTIFY_REQ` / `0x100E` 抖動回覆 | ✅ 已實作 | `nc4_discovery.c`／`main.c on_identify_req` |
| `0x1016 SET_MASTER`（寫 NVS `master_cid`＋套 decoder） | ✅ 有（但只是記錄 master） | `main.c on_set_master`；`node_identity_init` 開機讀回 |
| `0x1101 STATUS_GET` | ✅ | `main.c`；有 `display`／`sys` 等 block；**冇 `dev.mac` block** |
| 模式清單 `0x3101 → 0x3102` | ✅ | `pixel_paint_task.c` |
| 模式細節 `0x3107 → 0x3108` | ❌ 未有 | 舊專案有（`mp_Net-Core/action/pixel_actions.py`） |
| 配對語意（解除 `0xFFFF`／雙邊對稱／驗證／衝突） | ❌ 未完整 | 舊專案 `todo/04`、`todo/05` 有完整設計＋107 tests |
| UI 配對頁（節點清單／配對狀態） | ❌ 仍是設計 placeholder | `ui_design/pages/remote.json` 等 |

> 結論：**取模式清單已好；取模式細節（0x3107）同配對語意未搬齊。** 舊
> `mp_Net-Core` 已有完整參考（`slave/action/net_actions.py`、`slave/ui/lvgl/page/remote.py`、
> `todo/04_remote_pairing.md`、`todo/05_node_pairing.md`）。
