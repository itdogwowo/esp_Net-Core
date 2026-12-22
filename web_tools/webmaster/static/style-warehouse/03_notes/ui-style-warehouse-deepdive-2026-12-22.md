# LVGL UI 風格倉庫 — 同類開源深挖（2026-12-22）

> **呢份係咩**：第一份 [ui-style-warehouse-2026-12-22.md](ui-style-warehouse-2026-12-22.md) 係「16 個新方向＋22 件零件」；呢份係第二輪：由你原先 4 個 target 出發，搵網上真正同類嘅開源設計／UI 套件。**可展示版** → [`../00_pm/ui-style-warehouse.html`](../00_pm/ui-style-warehouse.html)。
> 第三、四輪（2026-12-22／23）：16 個新方向＋已收納 4 個 target（合共 20 個風格）都有真 LVGL wasm 復現；展示頁而家即場載入真 wasm，唔用截圖。未改 `firmware/components/ui/lvgl/`、build 或 baseline。

![風格倉庫展示頁封面](../assets/ui-style-warehouse-2026-12-22.jpg)

![16 個方向 — WebMaster 真 LVGL wasm 輸出（3× zoom 拼圖）](../assets/ui-style-warehouse-lvgl-contact-2026-12-22.png)

## 0. 「4 個」係邊 4 個？

`web_tools/ui_design/targets/` 有 4 格：

| target | 內容 | 真 reference？ |
|---|---|---|
| `renderdock-glass` | RenderDock 玻璃膠囊；8 頁 fw | ✅ [JarnoNiu/RenderDock](https://github.com/JarnoNiu/RenderDock) |
| `ashare-amoled` | A股 AMOLED 看板；2 頁 HTML＋1 頁 fw | ✅ [Hunter-Han-SF/ESP32-S3-Touch-AMOLED-A-TradingView](https://github.com/Hunter-Han-SF/ESP32-S3-Touch-AMOLED-A-TradingView) |
| `dumpling-jade` | 餃子游青玉金；2 頁 HTML | ✅ [alvin-whn/dumpling-go](https://github.com/alvin-whn/dumpling-go) |
| `設計目標` | 白卡藍掣 placeholder | ❌ 工具模板；唔係風格 |

所以你講嘅第四個風格如果係另一套，話我知，我即刻補搜。呢輪我當第四格係「通用 UI 系統」family，去搵 shadcn／tokens／LVGL UI kit。

## 1. 點樣深挖（搜尋過程）

- 由 3 個 reference 嘅 README、topics、相似 authors 開始：同題材、同解像度、同交互。
- 讀 [`aptumfr/awesome-lvgl`](https://github.com/aptumfr/awesome-lvgl) 嘅 **Components and Widgets / Projects / GUI Editors and Design Tools** 三節，逐條核。
- GitHub search 多輪（unauthenticated，按 stars）：`macos system monitor swiftui`、`dynamic island macos`、`menu bar system monitor macos`、`esp32 stock ticker`、`amoled stock ticker`、`lvgl stock dashboard`、`lvgl candlestick chart`、`round display lvgl esp32`、`m5dial lvgl`、`lvgl ui kit`、`lvgl dashboard`、`lvgl smart home dashboard`、`lvgl component library`、`lvgl watchface`、`lvgl hmi`。
- 額外 web search：`LVGL UI kit component library github`、`國風 UI 組件庫 開源`、`round display AMOLED ESP32 UI`、`A股 看板 LVGL GitHub` 等。
- 逐個核：repo 存在（HTTP 200）、README／metadata、語言、license、stars（2026-12-22 當時）、係唔係真 LVGL、解像度／目標硬件。
- 分 family：**RenderDock → 玻璃浮艙**、**A股 → 黑底行情**、**餃子游 → 青玉金圓屏**、**設計目標 → 通用模板系**。

**結果**：4 個 family、**70 個同類／相關開源來源**。其中 close 標記（下表粗體）＝我判斷最值得先睇。

---

## 01. 玻璃浮艙 — RenderDock family

你第一個 reference 係 <strong>RenderDock</strong>：浮動 capsule 展開成 panel，headless Blender job cards、狀態 chip、segmented queue、CPU/GPU/RAM/溫度。同類生態最大：macOS menu bar／Dynamic Island／glass dashboard。<strong>最值得偷</strong>：capsule→panel 的層級、用色代表狀態、底部 metric strip 的密度。

**Origin**：[JarnoNiu/RenderDock](<https://github.com/JarnoNiu/RenderDock>) — 1 ★ · MIT · Swift · macOS 14+

浮動 capsule ↔ 展開 panel；headless Blender job cards、multi-shot 分段進度、latest-frame thumb、CPU/GPU/RAM/溫度；menu bar 進度環、snap 邊角、always-on-top。

本地 target 原件：[開啟](../../web_tools/ui_design/targets/renderdock-glass/pages/home.html)

| 同類來源 | ★ | 語言／授權 | 可以借咩 |
|---|---:|---|---|
| **[Nongfsq/ftop](<https://github.com/Nongfsq/ftop>)** | 469 | Swift · MIT | 一個浮動 glass panel 跟住 size 變 layout；cores 直柱＋arc badge；近乎無字。最接近 RenderDock。 |
| **[exelban/stats](<https://github.com/exelban/stats>)** | 44.2k | Swift · MIT | macOS menu bar 系統監控的事實標準：模組化 dropdown、圖表、風扇控制。 |
| **[TheBoredTeam/boring.notch](<https://github.com/TheBoredTeam/boring.notch>)** | 11.6k | Swift · GPL-3.0 | Mac notch 變 Dynamic Island；黑玻璃膠囊、live activity、檔案架。 |
| [kennss/SiliconScope](<https://github.com/kennss/SiliconScope>) | 1.1k | Swift · MIT | SwiftUI Apple Silicon monitor；ANE／Media Engine／memory bandwidth 都有。 |
| [byrencheema/airstats](<https://github.com/byrencheema/airstats>) | 544 | Swift · MIT | 輕量 menu bar CPU／memory／GPU／network／disk／battery／thermals。 |
| [jacklandrin/OnlySwitch](<https://github.com/jacklandrin/OnlySwitch>) | 6.1k | Swift · MIT | 18+ 模組一鍵 toggle＋system monitor；menu bar companion。 |
| [antonyshakirov/hop](<https://github.com/antonyshakirov/hop>) | 193 | Swift · MIT | 18 個工具放一個 panel；menu bar toolkit。 |
| [ryyansafar/MacMonitor](<https://github.com/ryyansafar/MacMonitor>) | 119 | Objective-C · MIT | menu bar app ＋ desktop widget。 |
| [lucacadalora/oyenza-studio](<https://github.com/lucacadalora/oyenza-studio>) | 203 | Rust · MIT | Windows／macOS 嘅 living notch（Dynamic Island）。 |
| [andrealo20/crest](<https://github.com/andrealo20/crest>) | 310 | TypeScript · GPL-3.0 | Windows／macOS 嘅 Dynamic Island + taskbar。 |
| [MuQY1818/OpenYoink](<https://github.com/MuQY1818/OpenYoink>) | 285 | Swift · MIT | macOS Dynamic Island ＋ drag/drop shelf。 |
| [Duoasa/QuotaView](<https://github.com/Duoasa/QuotaView>) | 276 | Swift · GPL-3.0 | Mac Dynamic Island 顯示 AI agent 任務／quota。 |
| [vladkens/macmon](<https://github.com/vladkens/macmon>) | 2.3k | Rust · MIT | Apple Silicon TUI monitor，無 sudo；JSON／Prometheus。 |
| [nokyan/resources](<https://github.com/nokyan/resources>) | 1.3k | Rust · GPL-3.0 | GNOME system resources monitor；chart／process list。 |
| [gethomepage/homepage](<https://github.com/gethomepage/homepage>) | 34.2k | JavaScript · GPL-3.0 | self-hosted dashboard，widgets／cards 排版。 |
| [homarr-labs/homarr](<https://github.com/homarr-labs/homarr>) | 5.6k | TypeScript · Apache-2.0 | 現代 dashboard，80+ integrations；卡片 grid。 |
| [glanceapp/glance](<https://github.com/glanceapp/glance>) | 38.8k | Go · AGPL-3.0 | self-hosted feed dashboard；極簡 card 排版。 |
| [Lissy93/dashy](<https://github.com/Lissy93/dashy>) | 27.3k | Vue · MIT | personal dashboard；widgets、狀態檢查。 |
| [netdata/netdata](<https://github.com/netdata/netdata>) | 82k | Go · GPL-3.0 | observability dashboard；gauge／topology／即時 chart。 |
| [simonpierreboucher02/pulsedesk](<https://github.com/simonpierreboucher02/pulsedesk>) | 0 | Swift · MIT | glassmorphism SwiftUI system dashboard（新 project，睇方向）。 |

- **可以偷落 320×240 嘅零件**：K04 狀態點、K05 chip、K12 segmented bar、K14 sparkline、K21 頁碼點；focus 用亮邊而唔用 hover。
- **我落嘅 query**：`macos system monitor swiftui · dynamic island macos · menu bar monitor`

---

## 02. 黑底行情 — A股 AMOLED family

你第二個 reference 係 <strong>A股 AMOLED 看板</strong>：480×480、純黑、紅漲綠跌、大號數字、mini sparkline、分時／K 線／五檔、成本虛線、彩色 group label。同類多數係 web 金融圖表／交易 dashboards；直接 LVGL 嘅 stock ticker 唔多，但圖表同「數字先決」的排版好值得抄。<strong>最值得偷</strong>：一行一數字、每行 mini chart、左 label 右 value 的對齊。

**Origin**：[Hunter-Han-SF/ESP32-S3-Touch-AMOLED-A-TradingView](<https://github.com/Hunter-Han-SF/ESP32-S3-Touch-AMOLED-A-TradingView>) — 1 ★ · GPL-3.0 · C · LVGL 9.4 · 480×480

480×480 AMOLED A股看板：時鐘／大盤（指數、板塊熱力）／自選／持倉／設定；分時、K 線、五檔、成本虛線；三鍵＋觸控＋重力轉向；手機網頁配網。

本地 target 原件：[開啟](../../web_tools/ui_design/targets/ashare-amoled/pages/home.html)

| 同類來源 | ★ | 語言／授權 | 可以借咩 |
|---|---:|---|---|
| **[tradingview/lightweight-charts](<https://github.com/tradingview/lightweight-charts>)** | 18.4k | TypeScript · Apache-2.0 | TradingView 開放源碼圖表引擎；K 線、面積、柱狀、crosshair；detail page 的參考。 |
| **[OpenBB-finance/OpenBB](<https://github.com/OpenBB-finance/OpenBB>)** | 76.8k | Python · OpenBB | open data platform for analysts／quants；dense financial terminal UI。 |
| **[ghostfolio/ghostfolio](<https://github.com/ghostfolio/ghostfolio>)** | 9.9k | TypeScript · AGPL-3.0 | wealth management dashboard；allocation／performance charts。 |
| [maybe-finance/maybe](<https://github.com/maybe-finance/maybe>) | 54.1k | Ruby · AGPL-3.0 | 個人財務 app；乾淨的 net-worth dashboard。 |
| [portfolio-performance/portfolio](<https://github.com/portfolio-performance/portfolio>) | 4.2k | Java · EPL-1.0 | portfolio tracker；allocation、performance、chart。 |
| [freqtrade/freqtrade](<https://github.com/freqtrade/freqtrade>) | 58.2k | Python · GPL-3.0 | crypto bot ＋ FreqUI trading dashboard。 |
| [giovi321/smalltv-mod](<https://github.com/giovi321/smalltv-mod>) | 230 | C++ · — | GeekMagic SmallTV firmware；stock／crypto modes。 |
| [LegendaryLionMan/m5stack-stopwatch-bearwatch](<https://github.com/LegendaryLionMan/m5stack-stopwatch-bearwatch>) | 1 | C++ · MIT | M5Stack Stopwatch 股票／指數／加密 dashboard，有 session chart。 |
| [mike-rankin/ESP32_Stock_Ticker](<https://github.com/mike-rankin/ESP32_Stock_Ticker>) | 44 | C · — | ESP32 multi-stock ticker。 |
| [kakosut91/StockTicker](<https://github.com/kakosut91/StockTicker>) | 19 | C++ · — | e-ink dual-page stock ticker。 |
| [First75/esp32-stock-tickers](<https://github.com/First75/esp32-stock-tickers>) | 1 | C++ · — | AMOLED touch card ＋ HUB75 matrix ticker。 |
| [laingyulee/esp32-stocktrac](<https://github.com/laingyulee/esp32-stocktrac>) | — | C++ · — | ESP32-C3 桌面 A股 股價監控（OLED）。 |
| [thelastoutpostworkshop/ESP32-C6-LCD-1.47_LVGL9_Crypto_Monitor](<https://github.com/thelastoutpostworkshop/ESP32-C6-LCD-1.47_LVGL9_Crypto_Monitor>) | — | C · — | 1.47" ESP32-C6 LVGL 9 crypto monitor：price cards ＋ line chart。 |
| [dngr2/fastapi-trading-dashboard](<https://github.com/dngr2/fastapi-trading-dashboard>) | — | Python · — | FastAPI real-time trading dashboard；candlestick、dark/light。 |
| [marketcalls/openalgo](<https://github.com/marketcalls/openalgo>) | — | TypeScript · — | open-source algo trading platform，React UI。 |
| [Asuta/TradeViewWeb](<https://github.com/Asuta/TradeViewWeb>) | 0 | JavaScript · — | TradingView Lightweight Charts demo；candlestick / line / area / histogram。 |
| [PicoPixel Market Pulse](<https://picopixel.io/zh/templates/stock-ticker/>) | — | LVGL template · free template | 1024×600 LVGL stock dashboard template：index、intraday、watchlist。 |

- **可以偷落 320×240 嘅零件**：K02 大數字、K14 sparkline、K05 chip、K07 列表行、K12 分段條；紅綠係語義色，唔係裝飾。
- **我落嘅 query**：`esp32 stock ticker · amoled stock ticker · trading dashboard · lightweight-charts`

---

## 03. 青玉金圓屏 — Dumpling Go family

你第三個 reference 係 <strong>餃子游</strong>：466×466 圓屏、青玉底＋奶油金、餃字護符、大圓掣、pills、彩色圓形入口。圓屏先係最大 constraint：全部 radial／ring／circular menu。同類開源唔少 round ESP32／M5Dial／watch UI；青玉金 exact match 少，但可以借仙俠風 token 同圓形控制。<strong>最值得偷</strong>：一個大圓 focus、七個同大小圓入口、邊緣粗圓環調節。

**Origin**：[alvin-whn/dumpling-go](<https://github.com/alvin-whn/dumpling-go>) — 0 ★ · Apache-2.0 · C · LVGL 9 · 466×466

ESP32-S3 圓屏翻譯掛件：中英日韓雙向語音翻譯，BLE 連接手機；青玉金視覺、餃字護符、粗圓環調音量／亮度、七個彩色圓形入口。

本地 target 原件：[開啟](../../web_tools/ui_design/targets/dumpling-jade/pages/home.html)

| 同類來源 | ★ | 語言／授權 | 可以借咩 |
|---|---:|---|---|
| **[lcoutodemos/figOS](<https://github.com/lcoutodemos/figOS>)** | 199 | C · Apache-2.0 | 圓屏 ESP32-S3 OS：8 個為圓屏而設的控制（carousel、twin wheels、thermostat、ring、slice chart、mode dial、dot dial、sliders）＋simulator；Wear OS／Material 3。 |
| **[cptkirki/PrintSphere](<https://github.com/cptkirki/PrintSphere>)** | 336 | C · — | 圓 466×466 printer companion：progress ring、latest snapshot、status。 |
| **[AntorFr/esphome-dial](<https://github.com/AntorFr/esphome-dial>)** | 1 | C++ · MIT | M5Dial circular dial menu；encoder rotate／click、平滑動畫、app 系統。 |
| [mzyy94/M5Dial-LVGL](<https://github.com/mzyy94/M5Dial-LVGL>) | 23 | C · MIT | M5Dial LVGL porting base。 |
| [Moge800/Claudial](<https://github.com/Moge800/Claudial>) | 12 | Go · MIT | M5Dial ＋ BLE ＋ Go daemon；Claude usage monitor。 |
| [sorryhumans/clawdmeter-plus](<https://github.com/sorryhumans/clawdmeter-plus>) | 95 | C · — | round AMOLED desk display：Claude usage、weather、agent health。 |
| [Shyam-Sangeeth/KnobHub](<https://github.com/Shyam-Sangeeth/KnobHub>) | 7 | C · — | round ESP knob display 的 PC controller，any size。 |
| [giobauermeister/waveshare-round-esp32-lvgl](<https://github.com/giobauermeister/waveshare-round-esp32-lvgl>) | 5 | C · — | Waveshare 2.1 round display 的 LVGL 9／IDF 5 template。 |
| [BasicPanther/esp32-adsb-airspace-radar](<https://github.com/BasicPanther/esp32-adsb-airspace-radar>) | 5 | C++ · — | 圓 LCD ADS-B 空中雷達；radar sweep、flight tags（好強嘅儀表構圖）。 |
| [Canterrain/round-weather-display](<https://github.com/Canterrain/round-weather-display>) | 17 | C · — | 圓屏天氣鐘，ESP32-P4／LVGL；大弧線與 forecast。 |
| [fbiego/esp32-c3-mini](<https://github.com/fbiego/esp32-c3-mini>) | 564 | C · MIT | 240×240 watch UI；watchfaces、weather、notifications。 |
| [giobauermeister/lvgl-round-thermostat-ui](<https://github.com/giobauermeister/lvgl-round-thermostat-ui>) | 3 | C · — | 兩個 round thermostat 的 LVGL UI。 |
| [guiguiyan930-source/game-ui-design-workflow](<https://github.com/guiguiyan930-source/game-ui-design-workflow>) | 561 | Python · MIT | moon-palace RPG style contract：午夜藍、鎏金、白玉、雲紋——可借色同紋樣邏輯。 |
| [rainlotus97/xianxia-ui](<https://github.com/rainlotus97/xianxia-ui>) | — | Vue 3 · MIT | 仙俠風 UI 組件庫：jade／gold／rose／stone tone、角花、9-slice、頭像框／HUD。 |
| [zeppos-zui](<https://www.npmjs.com/package/zeppos-zui>) | — | ZeppOS · MIT | Amazfit Balance 480×480 圓屏 watch UI component library。 |
| [muki01/Smartwatch-ESP32](<https://github.com/muki01/Smartwatch-ESP32>) | — | C++ · MIT | 368×448 手錶 firmware；4 錶面、11 app、70 頁畫廊。 |
| [Pan-wh/esp32-car-dashboard](<https://github.com/Pan-wh/esp32-car-dashboard>) | — | C++ · — | 466×466 圓 AMOLED 車用儀表：模擬／數字錶、速度、導航。 |

- **可以偷落 320×240 嘅零件**：K13 弧表、K04 狀態點、K18 鍵帽、K11 步進器、K21 頁碼點；但 320×240 係橫向，大圓掣要縮細做 72px。
- **我落嘅 query**：`round display lvgl esp32 · m5dial lvgl · lvgl watchface · xianxia ui`

---

## 04. 通用模板系 — 設計目標 → UI systems

第四格 <code>設計目標</code> 係工具模板，唔係真風格；我當佢係「通用、乾淨、tokens 化」嘅一系去搵。呢度係成套 UI 系統、design system、theme editor、LVGL component kit：<strong>幫你將上面 20 個風格真正砌成 pages</strong>。最有用的：shadcn／tweakcn 嘅 token 同 state；LVGL Pro／Brookesia／100ask 嘅 component；DSH Design Studio、TACTILE 嘅嵌入式 HMI 分類。

**Origin**：[設計目標（local template）](<../../web_tools/ui_design/targets/設計目標/pages/page-1.html>) — target：web_tools/ui_design/targets/設計目標

藍色按鈕、白卡、12px 字嘅 placeholder。唔算風格；只係 UI 工具嘅第四格。所以呢個 family 用「通用 UI 系統」去歸類。

本地 target 原件：[開啟](../../web_tools/ui_design/targets/設計目標/pages/page-1.html)

| 同類來源 | ★ | 語言／授權 | 可以借咩 |
|---|---:|---|---|
| **[shadcn-ui/ui](<https://github.com/shadcn-ui/ui>)** | 131.3k | TypeScript · MIT | copy-in components、CSS variables、theme tokens；現代 design system 的參考。 |
| **[jnsahaj/tweakcn](<https://github.com/jnsahaj/tweakcn>)** | 10.7k | TypeScript · Apache-2.0 | shadcn 的 visual no-code theme editor；preset、CSS export。 |
| **[tremorlabs/tremor](<https://github.com/tremorlabs/tremor>)** | 3.8k | TypeScript · Apache-2.0 | copy-paste React data viz 組件：KPI cards、charts、dashboard blocks。 |
| **[lvgl/lvgl_pro](<https://github.com/lvgl/lvgl_pro>)** | 687 | C · — | 官方 LVGL Pro workflow：Figma import、XML、design tokens、templates、reusable components。 |
| **[OrderG-X/dsh-design-studio](<https://github.com/OrderG-X/dsh-design-studio>)** | 370 | JavaScript · MIT | DSH plugin：155 templates／54 style cards／168 components／14 design specs；新加 10 個嵌入式 HMI 組件＋5 個 LVGL-safe 風格。 |
| **[center789/UI-COMPONENT-LIBRARY](<https://github.com/center789/UI-COMPONENT-LIBRARY>)** | 0 | HTML/CSS · — | TACTILE 實體觸感組件庫：64 組件、5 主題、800×480 設備頁、LVGL 9 設計說明＋材質配方。 |
| **[espressif/esp-ui](<https://github.com/espressif/esp-ui>)** | 879 | C++ · Apache-2.0 | ESP-Brookesia：HMI framework、system UI（status bar／nav）、JSON UI、app framework。 |
| [100askTeam/lv_lib_100ask](<https://github.com/100askTeam/lv_lib_100ask>) | 139 | C · MIT | LVGL 擴充組件：pinyin IME、page manager、calculator、sketchpad、file explorer、2048。 |
| [TactilityProject/Tactility](<https://github.com/TactilityProject/Tactility>) | 954 | C++ · — | ESP32 OS；Material 3 LVGL theme，用 LSS 寫。 |
| [mplogas/esphome-ui-kit](<https://github.com/mplogas/esphome-ui-kit>) | 2 | C++ · — | modular ESPHome LVGL UI framework；theme defaults、components。 |
| [mosaic-home/mosaic-home-design-system](<https://github.com/mosaic-home/mosaic-home-design-system>) | — | TypeScript · MIT | 主題、tokens、元件：web ＋（README 提 LVGL kit）；4 themes、device size 的 type scale。 |
| [figma2lvgl](<https://pypi.org/project/figma2lvgl/>) | — | Python · — | Figma -> LVGL converter；識別 frame／style／slider／bar，直接出 LVGL code。 |
| [aptumfr/awesome-lvgl](<https://github.com/aptumfr/awesome-lvgl>) | 23 | Markdown · Unlicense | curated LVGL 資源清單：components、projects、editors、bindings（我今次都掃過）。 |
| [NetADs/lvgl_ui](<https://gitee.com/NetADs/lvgl_ui>) | — | C · — | Gitee 上嘅 portable LVGL UI 組件庫，為 ESP-IDF 提供現成 screen 集合。 |
| [lvgl/lvgl](<https://github.com/lvgl/lvgl>) | 25.4k | C · MIT | 官方 LVGL：all widgets、demos（Widgets／Music／Benchmark）、examples。 |
| [lvgl/lvgl_editor](<https://github.com/lvgl/lvgl_editor>) | — | C/XML · — | 官方 LVGL Editor＋tutorials；viewer.lvgl.io 可以直接睇。 |

- **可以偷落 320×240 嘅零件**：全部 22 件：token 名、state 定義、variant、可重用 theme／元件規則。呢個 family 唔係視覺風格，係工程方法。
- **我落嘅 query**：`lvgl ui kit · lvgl component library · lvgl theme · shadcn / tweakcn`

---

## 2. 最值得先開嘅（我揀）

| 起點 | 第一站 | 為何 |
|---|---|---|
| RenderDock | [Nongfsq/ftop](https://github.com/Nongfsq/ftop) | 一個 single floating glass panel、adaptive size、per-core columns＋arc badges，最似 RenderDock 的互動模型 |
| RenderDock | [exelban/stats](https://github.com/exelban/stats) | menu bar monitor 長青樹；模組化 dropdown、圖表 |
| A股 AMOLED | [tradingview/lightweight-charts](https://github.com/tradingview/lightweight-charts) | 金融圖表 OSS 標準；K 線／分時／crosshair |
| A股 AMOLED | [ghostfolio/ghostfolio](https://github.com/ghostfolio/ghostfolio) | wealth dashboard 排版：allocation／performance |
| 餃子游 | [lcoutodemos/figOS](https://github.com/lcoutodemos/figOS) | 8 個圓屏控制＋simulator；最完整嘅 round ESP32 UI kit |
| 餃子游 | [cptkirki/PrintSphere](https://github.com/cptkirki/PrintSphere) | round 466×466 printer companion；progress ring／status |
| 通用 templates | [shadcn-ui/ui](https://github.com/shadcn-ui/ui)／[jnsahaj/tweakcn](https://github.com/jnsahaj/tweakcn) | token、主題編輯器、state 命名 |
| 通用 templates | [lvgl/lvgl_pro](https://github.com/lvgl/lvgl_pro)／[espressif/esp-ui](https://github.com/espressif/esp-ui) | 官方 LVGL UI workflow／ESP HMI 框架 |

## 3. 授權提醒

全部來源係公開 repo，但 licence 唔同：MIT／Apache-2.0／GPL-3.0／AGPL-3.0／source-available／未標 licence 都有。**要 copy code／asset／font 之前逐個核 LICENSE**；只借配色／排版／零件想法就唔受版權限制。展示頁 20 個風格都改咗用真 LVGL wasm 即場模擬（同一份 target fw JSON；唔用截圖）；LVGL 版用 obj／label／bar 近似（wasm 限制），唔再靠 CSS 扮 LVGL。

## 4. 下一步

1. 開 [`ui-style-warehouse.html`](../00_pm/ui-style-warehouse.html) 嘅「同類開源」tab，有搜尋。
2. 揀 family → 看「最接近」幾條 → 再返回 20 個風格對照。
3. 16 個方向已落成真 LVGL target：`web_tools/ui_design/targets/s01-…`–`s16-…`。WebMaster → LVGL → 設計項目揀 S01…S16，或開 `#lvgl?t=s01-signal-mono`。每個 `pages/home.html`＋`fw/home.json`（wasm 只用 obj／label／slider／bar）。
4. 想再開新 project：喺 `web_tools/ui_design/targets/` 開一個新項目，做一頁 320×240 HTML＋`fw/*.json`；`ui_spec.py check --ui-dir web_tools/ui_design`。
