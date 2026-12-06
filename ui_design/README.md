# ui_design/ — UI 設計（唯一真相）

> **這份是什麼**：LVGL UI 嘅**設計層**。呢個目錄入面全部係人改嘅資料檔；
> firmware 嘅 C 只係「解釋」呢啲資料（JSON spec → LVGL widget），行為用**具名 action**。
> 設計改動唔使 rebuild／唔使燒錄：上傳 `/data/ui/*.json` 即時見到（M2 起）。
>
> **狀態**：2026-12-05 設計系統 v1 落地；pilot 頁 = `settings`（1:1 對照舊專案）。
> 驅動＋LVGL runtime 係下一步（見 `docs/00_pm/display-lvgl-plan.md` M1/M2）。

---

## 1. 點解要分開設計同代碼

| 舊做法（MicroPython） | 新做法（C 專案） |
|---|---|
| 直接改 `slave/ui/lvgl/page/*.py`，上傳即見 | 改 `ui_design/pages/*.json`，上傳即見（M2 起） |
| 版面、行為、bus 讀寫混在一個 `.py` | 版面／文字／樣式 → JSON；行為（command）→ C 具名 action |
| 設計系統 `lvgl-console-ui` 1:1 鏡像裝置頁 | 同一份 JSON 可以再出瀏覽器預覽（後續） |
| 缺字靠人手記住 | `ui_spec.py` 自動驗證字型覆蓋，缺字即 fail |

**紅線**：JSON 唔可以內嵌程式碼（唔准 eval／script）。行為只可以引用
`actions.json` 嘅具名 action 同 `bindings.json` 嘅 data key。咁樣設計檔可以
放心熱載入，唔會跑爛部機。

---

## 2. 目錄

```text
ui_design/
├─ project.json     工程：display 尺寸、theme 綁定、fonts、pages 清單
├─ theme.json       風格 token（traework v1.0.0；顏色／圓角／字級／focus）
├─ icons.json       圖示名 → Material Symbols PUA 碼點
├─ actions.json     具名 action 註冊表（JSON → C 嘅行為契約）
├─ bindings.json    具名 data key（JSON → C 嘅資料契約，含預覽 sample）
├─ fonts/
│  ├─ zh_hant_16.bin   真機中文字型（lv_font_conv --no-compress，lineH 19）
│  └─ icons_16.bin     真機 icon 字型（94 碼點）
├─ targets/         ★ HTML 設計目標（WebMaster「LVGL」view 的右邊；唔入 build）
│  └─ <項目>/project.json ＋ pages/<id>.html（一個項目＝一整個設計，項目內自己一組分頁）
├─ pages/
│  ├─ launcher.json      開機頁（8 個功能卡片 → page.enter）
│  ├─ settings.json      系統設定（真數據）
│  ├─ control_panel.json 控制面板（設計版：顯示框架未編）
│  ├─ pixel_controller.json／pixel_lab_{rgb,apa,pca}.json（設計版）
│  ├─ now_setting.json   ESP-NOW 設定（設計版）
│  └─ remote.json        遠端遙控（設計版）
└─ baseline.json    設計基線（sha256；`ui_spec.py baseline` 生成，CI 防漂移）
```

---

## 3. 頁面格式（schema v1）

```jsonc
{
  "version": 1,
  "meta": { "id": "settings", "title": "系統設定", "icon": "settings",
            "desc": "網路·裝置資訊", "order": 6, "accent": "primary" },
  "root": {
    "type": "screen", "style": { "bg": "bg" },
    "children": [ /* widget 樹 */ ]
  },
  "nav": [ { "id": "wifi_sw", "kind": "switch", "action": "wifi.toggle" } ],
  "update": { "every": 20 }
}
```

### 3.1 Widget

| type | 用途 | 必要 | 備註 |
|---|---|---|---|
| `screen` | 頁根 | `style.bg` | 只可以係 root |
| `obj` | 卡片／容器 | `x,y,w,h` | `style`：bg／radius／border／border_color／opa／pad；子節點自動 clip |
| `label` | 文字 | `text` 或 `bind` | `font` 角色：`zh`／`icon`／`numS/M/L/XL` |
| `icon` | 圖示 | `glyph` | glyph 名來自 `icons.json`；`color` token |
| `switch` | 開關 | — | 預設 44×24；`checked`；`bind.checked` |
| `bar` | 進度條 | — | `value` 0–100；`track`／`color` |
| `slider` | 可調 slider（旋鈕 edit） | — | `value` 0–100；`bind.value`；`on_change` 會傳當前值做 arg |
| `list` | 由 items provider 生成列（每列 icon＋title，自動入 nav） | — | `items`（provider 名）、`row_h`、`on_press`（每列用 item.id 做 arg） |
| `arc` | 環形 | — | `value`、`line_width` |
| `button` | 按鈕 | — | `kind`：primary／secondary／danger；文字置中 |

共同欄位：`id`（小寫英數底線、全頁唯一）、`x/y/w/h`（整數 px，相對父節點）、
`style`（token 只可以引用 theme）、`bind`、`on_change`／`on_confirm`。

### 3.2 Style token

頁面**唔准寫死 hex**：只可以用 `theme.json` 嘅 `colors`／`radii`。
需要一次例外時可以用 `"0xRRGGBB"`，但 validator 會提醒（設計一致性）。

### 3.3 綁定（bind）

```jsonc
"bind": { "text": "state:sys.hostname" }                 // 單一 key
"bind": { "text": { "fmt": "%s:%s", "args": ["state:sys.master_IP", "state:sys.master_port"] } }
"bind": { "checked": "state:net.wifi.enable" }
```

- 可用欄位：`text`／`checked`／`value`／`items`。
- `state:<key>` 嘅 key 一定要在 `bindings.json` 入面（validator 擋）。
- `fmt` 只支援 `%s`（唔係 printf 全語言）；`%s` 數量要等於 args 數量。

### 3.4 行為（action）

```jsonc
"on_change": "wifi.toggle"        // 一定要在 actions.json
```

C 側 runtime 開機註冊同名 action；缺 action 要**大聲報錯**（鐵律 9：唔准靜默）。

### 3.5 `nav`（焦點次序）

`kind`：`info`／`switch`／`enum`／`slider`／`button`／`list`。
焦點視覺照舊設計：**外側** outline 3 px（primary；編輯態 warning），
所以父容器要留 4 px 邊，否則會被裁。

---

## 4. 硬約束（同真機一致，唔可以靠估）

| 項目 | 值 | 原因 |
|---|---|---|
| 畫布 | **320×240**（橫屏） | 舊 UI 全部座標系；ST7789 raw 240×320 |
| 中文字型 | `zh_hant_16.bin`，`line_height = 19`，`ascent=15 / descent=-4` | 行距決定所有版面；換字型要重排 |
| icon 字型 | `icons_16.bin`，94 碼點 | 缺 icon → 方塊 |
| 缺字 | **唔會 fallback**（子集字型） | 缺字＝方塊；所以 validator 缺字即 fail |
| MADCTL | 驅動 rotation 保持 0；橫屏由 UI 層送一次 `0x60` | 兩邊都送 = double-rotate |
| 色彩 | RGB565 big-endian（flush 時 swap） | ST7789 |
| num 字級 | LVGL 內建 Montserrat（冇 .bin） | 預覽用近似；只可以當「大概」 |

---

## 5. 工作流程

```bash
# 1) 改設計（pages/*.json、theme.json…）
# 2) 驗證：幾何／token／字型／icon／action／binding／缺字
python3 tools/ui_spec.py check

# 3) 預覽（同真機同一份字型；輸出 artifacts/ui_preview/*.png）
python3 tools/ui_preview.py --scale 2 --focus wifi_sw

# 4) 設計改動確認後，更新基線（防漂移）
python3 tools/ui_spec.py baseline

# 5) CI／交收前：設計有冇偷偷漂移
python3 tools/ui_spec.py check-baseline
```

> 預覽需要 Pillow（`pip install pillow`）；`ui_spec.py` 唔需要。
> 預覽器畫唔到嘅嘢會明講（動畫／滾動／runtime 行為；num 字級係近似）。

### 之後（M2 起）

```text
改 JSON → python3 tools/nc4_file.py --port <PORT> put /data/ui/settings.json …
         → 0xF1xx UI_RELOAD（or reboot）→ 畫面即時更新，唔使 OTA
```

- FAT `/data/ui/` 係 runtime 最高權威；firmware 內嵌 `ui_design/` 做預設（同 config 四層一致）。
- 熱載入失敗（JSON 壞／action 缺）→ 保留上一份可用 UI，開機／log 大聲講原因。

---

## 6. 同舊設計系統嘅關係

- `mp_LVGL/lvgl-console-ui`（瀏覽器 canvas 模擬器）繼續做「可執行版面 oracle」；
  今次 pilot 頁係 1:1 對照 `projects/slave/pages/settings.js`。
- 真機字型兩顆 `.bin` 由嗰邊複製過來（sha256 見 `baseline.json`）。
- 舊 `lvgl-console-ui` 冇 C 生成器；本目錄嘅 JSON spec 就係新嘅「設計→裝置」交接格式。
- 之後可以寫一個 JSON→canvas 預覽器（重用 `host/font.js` 概念），令設計改動即時
  browser 見；今輪先用 Pillow 預覽，零 JS 依賴。
