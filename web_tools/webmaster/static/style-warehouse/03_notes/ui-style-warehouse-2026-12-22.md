# LVGL UI 風格倉庫＋零件目錄（2026-12-22 網上調研）

> **呢份係咩**：揀款用嘅「設計風格目錄」＋「零件目錄」＋來源清單。第一、二輪係調研；
> 第三輪（2026-12-22）已將 16 個方向做成 **真 LVGL wasm targets**
> （`web_tools/ui_design/targets/s01…s16`：`pages/home.html`＋`fw/home.json`）。
> 冇改 `firmware/components/ui/lvgl/`、build 或 baseline。
> 之前試過嘅 RenderDock 玻璃／A股 AMOLED／餃子游青玉金（`ui-style-directions-2026-12-06.md`）
> 唔再重複；呢份集中搵**未試過、又落到 320×240 旋鈕機**嘅方向。
>
> **2026-12-22 第二輪深挖**：由原本 4 個 target 出發，補咗 **70 個同類開源**（4 family）
> → 可展示頁 [`../00_pm/ui-style-warehouse.html`](../00_pm/ui-style-warehouse.html)
> ／文字版 [`ui-style-warehouse-deepdive-2026-12-22.md`](ui-style-warehouse-deepdive-2026-12-22.md)。
>
> **2026-12-22 第三輪（真 LVGL）**：用家指出展示頁第一版只係 HTML／CSS 預覽、唔係真 LVGL。
> 16 個方向已落成真 LVGL target（`s01`–`s16`；每個 `pages/home.html`＋`fw/home.json`）；
> 展示頁改用真 LVGL wasm 截圖＋WebMaster 真模擬器 link。
>
> **2026-12-23 第四輪（即場真 wasm）**：展示頁唔再用截圖；撳開每款，用同一個真 LVGL wasm
> iframe 現場載入 `fw` JSON。原本 4 個 target 收納為 H01–H04（RenderDock、A股、餃子游、
> 設計目標 template）；新增 `dumpling-jade/fw/home.json`、`設計目標/fw/page-1.json`，共 **20 個風格**。
>
> 所有風格只係**借語彙**（配色、排版、節奏、零件角色）；**唔好直接抄**人哋嘅圖片、字型、
> 版面或程式碼。要採用時，照 `web_tools/ui_design/targets/<名>/` 個格式自己重畫
> 320×240 HTML＋`fw/*.json`，用家揀咗才抄去 firmware。

## TL;DR — 先睇呢 6 個

| 代號 | 方向 | 一句 | 點解優先 |
|---|---|---|---|
| S01 | **Signal Mono 信號儀** | 黑底、一個信號色、數字為王 | 最清晰、改造成本最低；有 240×320 同級真實專案（Passport OS） |
| S02 | **Rack Panel 機架面板** | 音響／合成器面板；方角、細字絲印、橙點 | 同「實體旋鈕」最夾，最有 hardware 個性 |
| S03 | **Avionics Cluster 航電儀表** | 弧表、刻度、amber/cyan 儀表讀數 | 最啱 Pixel 控制／Lab（亮度、速度、通道）；要補 arc 綁定 |
| S06 | **Pixel Handheld 像素掌機** | 方角粗邊、pixel font、硬陰影 | 好玩、有辨識度；要加 pixel 字型 |
| S08 | **Bento Grid 便當盒** | 大細卡、每格一個重點 | 最啱做主頁／Lab dashboard；現有零件砌到 |
| S11 | **E-Ink Broadsheet 電子紙報** | 純黑白、大數字、粗線 | 幾乎零新零件、最反 RenderDock 玻璃；320×240 極度清楚 |

> 只揀一個：**S02 Rack Panel**（旋鈕＋pixel 裝置最有性格）／**S01 Signal Mono**（最穩陣）／
> **S11 E-Ink Broadsheet**（最平、最快出稿）。三個都可以今日嘅 spec 直接開工。

---

## 1. 設計邊界：呢部機唔係手機

引用：`firmware/components/ui/lvgl/project.json`（display 320×240、8 頁）、
`firmware/components/ui/lvgl/pages/*.json`、`docs/02_guides/ui-design.md`。

| 限制 | 事實 | 對風格嘅意思 |
|---|---|---|
| 畫布 | **320×240**，8 頁：`launcher`／`pixel_controller`／`pixel_lab_pca/rgb/apa`／`remote`／`now_setting`／`settings` | 一屏只裝得落一個主焦點；唔好抄手機長頁 |
| 操作 | **旋鈕為主**：轉＝focus、按＝confirm、返回＝back；冇 hover | focus 要一眼見到；唔可以靠 mouse hover、拖拽、雙擊 |
| 字 | `zh` 16px（cmap 1216）、`zh_s` 12px（cmap 267）、`icon` 16px；數字 `numS/M/L/XL`＝12/16/22/48（Montserrat） | 無 bold、無襯線、無等寬、無中文點陣；想要就要自己轉 `.bin` 字型並更新 baseline |
| Widget | 11 類：screen／obj／label／icon／switch／slider／bar／arc／button／list／chart；現用 4 類 | **7 類未用**：icon／switch／bar／arc／button／list／chart，零件潛力未掘 |
| 樣式 | `bg`、`bg2`、`grad`（hor/ver）`opa`、`radius`、`border*`、`shadow*`、`pad`、頁面 `focus_color` | 冇 backdrop blur；gradient 只兩色直線；shadow 係 LVGL 外陰影（唔係硬陰影） |
| 綁定 | text／checked／slider value／chart 已綁；**`arc`、`bar` 今日未綁 value**；`chart` 色由 theme 決定 | 弧表／進度條係「有 widget、未有用戶資料」；要加細改動才做到儀表 |
| 風格資產 | RenderDock 玻璃＝8 頁 fw；A股 AMOLED＝2 頁 HTML＋1 頁 fw；餃子游＝2 頁 HTML 冇 fw；traework light/dark 係舊 token theme | 真正可上機嘅「倉庫」暫時得一大套；要擴庫 |

**現況數字**（2026-12-22 數）：8 頁共 315 個節點＝**156 obj、150 label、1 slider、8 screen**。
7 種 widget 類別用都未用過。另一方面，RenderDock 稿每頁有 **43–74 個寫死 `0x…` 色值**，
所以「換 `theme.json` 就成個風格換晒」**今日唔成立**；一套風格＝一套 pages＋一套零件用法，
唔係淨係換 13 個 token。

### 風格評級

| 級 | 意思 |
|---|---|
| ★★★ | **今日 spec 直落**：用 obj／label／現有 slider／chart 等就得，主要改 pages JSON |
| ★★☆ | **加字型或 1–2 個細欄位**就得（例：arc value bind、letter_space） |
| ★☆☆ | 要新 widget／自繪／新字型先成立；只建議局部試 |

### 五條底線（所有風格共通）

1. **Focus 大過裝飾**：旋鈕轉到邊，一眼要見到；用框、反白、左側 bar 都得，唔好只靠少少色差。
2. **唔好只靠顏色**：狀態點要配文字／圖示（色弱／低對比都睇到）。
3. **正文 16px、12px 只做次要**；48px 大數字唔好用嚟砌字句。
4. **一屏一個主角**：320×240 淨係夠一個 hero number／一個主要操作；另外最多 2–3 個次級資訊。
5. **效果有價**：唔好成屏大 shadow／gradient；shadcn 的 LVGL 主題就特登用平色＋1px 邊、
   零 blur／shadow／gradient 去保持便宜。真正 backdrop blur 喺 16bpp ESP32 更加唔使諗
   （HelixScreen 文件都話 ESP32 firmware 唔 compile glass）。

---

## 2. 零件目錄（22 件）

> `現況` 係對 2026-12-22 嘅 `nc_ui_spec.c`／`ui_spec.py` 講。✅＝今日砌到；⚠＝要加細欄位或改少少；
> ❌＝而家 spec 冇。呢度係**設計模式**，唔係新 code。

| ID | 零件 | 砌法／用途 | 現況 |
|---|---|---|---|
| K01 | **Focus 框** | `nav` 次序＋`focus_color`；`focus.width`/`pad`；可加左側 4px accent 條 | ✅ 8 頁已用；每頁可設顏色 |
| K02 | **Hero 大數字** | `label`＋`numXL`(48)／`numL`(22)，旁邊配 `zh_s` 單位 | ✅ |
| K03 | **眉標／小字** | `label`＋`zh_s`/`numS`，例：「CH 03」「PIXEL ／ LIVE」；大寫字距要 `letter_space` | ⚠ 字距欄位未有 |
| K04 | **狀態點** | 8–10px `obj` 圓點＋同色 chip；**旁邊必有文字** | ✅ |
| K05 | **狀態 chip** | 圓角 `obj`＋淡色 `opa`＋`label`（RUN／IDLE／ERR） | ✅ |
| K06 | **卡殼** | `obj`：`bg`＋`opa`＋`radius`＋1px `border`；shadow 要克制 | ✅（冇真 blur） |
| K07 | **列表行** | `obj` 行（40–46px）＋icon 磚＋標題／副標＋右值／chevron | ✅ `launcher` 42px 行有現例 |
| K08 | **圖示磚** | 36–44px `obj`＋`icon`；淡 tint 底、1px 邊 | ✅ |
| K09 | **開關列** | 標題左、`switch` 右；`bind.checked`＋`on_change` | ✅ |
| K10 | **滑桿列** | 左標題、中 `slider`、右大數；`bind.value`＋`on_change` | ✅ `pixel_controller` 有實例 |
| K11 | **步進器** | 兩個 `button`/`obj`（−／＋）夾住大字；旋鈕 edit 模式 | ✅ |
| K12 | **分段條** | 8–16 個方塊 `obj` 一行，active 亮色；代表 level／電量／通道 | ✅（16 格＝16 個 obj） |
| K13 | **弧表** | `arc` widget：track＋indicator＋中心大字；顯示 %／FPS／亮度 | ⚠ `arc` 存在但**未綁 value**；起止角亦未可設 |
| K14 | **走勢線** | `chart`：`source`、`points`、`div`、`range_max`；無 axis 更好 | ✅ 綁定已有；顏色跟 theme、未能逐個自訂 |
| K15 | **頂部分段／tab strip** | 幾個 label＋1px 底線 `obj`；顯示頁名或步驟 | ✅ |
| K16 | **網格底** | 1px `obj` 橫直線，例如 8×8 線；做 graph paper／blueprint 背景 | ✅ 用 obj 砌；太多線就加自繪 helper |
| K17 | **終端日誌行** | 一行一個 label 放 scroll `obj`；等寬字要換字型 | ✅ |
| K18 | **鍵帽** | `button`（現有 default/secondary/danger）或 obj＋2px 邊＋底邊高光 | ✅ `button` 只 3 種 kind |
| K19 | **輪式 picker** | 中行大字、上下細字＋收窄；固定欄寬避免數字跳位 | ✅ `pixel_controller` 已有輪式選擇示範 |
| K20 | **連線** | 節點之間線段；正交折線／箭咀 | ❌ spec 無 `line`；要加 widget 或用 1px obj 砌 |
| K21 | **頁碼點** | N 個小 `obj` 圓點，現頁填實；`ui.pages.count` 可 bind | ✅ |
| K22 | **細進度** | 1–2px 高 `bar` 或 `obj`；顯示播放進度／busy | ⚠ `bar` 有 widget 但**未綁 value**（同 arc） |

### 想做大個「零件倉」，最抵補嘅 5 樣

1. **`bar`／`arc` 的 `bind.value`＋弧的起止角、反轉** → 一下子解鎖 K13 儀表、K22 進度，
   仲有機會做環形亮度。
2. **label 的 `letter_space`、`text_align`、可設闊度** → editorial、swiss、terminal 必備；
   依家 label 基本係左對齊、跟字數撐開。
3. **`line`／polyline widget** → 網絡拓撲（K20）、blueprint、圖表標線；比用 obj 砌折線正氣。
4. **一套 1-bit pixel 字型（＋pixel icon font）** → Pixel Handheld、Dot Matrix。
   LVGL 內建 `unscii_16`，或揀 OFL 嘅 Fusion Pixel／Ark Pixel／Cubic 11／Sarasa Mono TC。
5. **圖案背景／image／canvas** → dot matrix、grid、藍圖底；今日冇 `image` widget。
   可以先用大量 obj 頂住，但唔好量大到拖慢 LVGL。

> 以上全部**未做**。如果只揀「今日 spec 直落」嘅方向，首選 S01／S02／S07／S08／S10／S11／S12。

---

## 3. 16 個新風格方向

> 色值係**我為 320×240 調嘅起點**，唔係原 project 嘅原色；大細寫英文用作氣氛。
> 每個方向之後嘅「參考」係拎嚟睇語彙、截圖、零件，**唔係叫你照抄**。
> 「適合頁」：主控＝launcher；控制＝pixel_controller；Lab＝pixel_lab_*；網絡＝remote／now_setting；設定＝settings。

### 一覽表

| 代號 | 方向 | 一句 | 適合頁 | 成本 |
|---|---|---|---|---|
| S01 | Signal Mono 信號儀 | 黑底一色，數字最大 | 全頁 | ★★★ |
| S02 | Rack Panel 機架面板 | 音響面板嘅硬體感 | 控制／Lab／設定 | ★★★ |
| S03 | Avionics Cluster 航電儀表 | 弧表＋刻度＋amber/cyan 讀數 | 控制／Lab | ★★☆ |
| S04 | Cyber HUD 科幻儀表 | 弧形、角括號、掃描感 | Lab／控制 | ★★☆ |
| S05 | TTY Phosphor 螢光終端 | 等寬字、反白 focus、終端日誌 | 網絡／設定 | ★★☆ |
| S06 | Pixel Handheld 像素掌機 | 方角粗邊、pixel font、硬陰影 | 全頁 | ★★☆ |
| S07 | Metro Tiles 動態磚 | 彩色大磚，一磚一頁 | 主控 | ★★★ |
| S08 | Bento Grid 便當盒 | 大小不一嘅資訊咭 | 主控／Lab | ★★★ |
| S09 | Editorial Almanac 紙本編輯 | 米白紙、襯線大標、細線 | 主控／設定 | ★★☆ |
| S10 | Swiss Grid 瑞士網格 | 嚴格欄格、粗黑線、原色 | 全頁 | ★★★ |
| S11 | E-Ink Broadsheet 電子紙報 | 純黑白、大數字、粗線 | 全頁 | ★★★ |
| S12 | Neo-Brutalist 新粗野 | 粗黑邊、硬陰影、撞色 | 主控／Lab | ★★★ |
| S13 | Dot Matrix 點陣 | 黑底白光點、紅點警示 | Lab／狀態 | ★☆☆ |
| S14 | Blueprint 藍圖 | 網格底、標註、工程感 | 網絡／設定／Lab | ★★☆ |
| S15 | Node Map 網絡拓撲 | 節點＋連線，網絡一眼睇完 | 網絡 | ★★☆ |
| S16 | Bauhaus Blocks 包浩斯 | 圓／方／原色幾何構成 | 主控／設定 | ★★☆ |

---

### A. 儀器／深色數據系

#### S01 · Signal Mono 信號儀　★★★

**主打**：純黑底、一個信號綠；大數字＋細線；冇卡片、冇陰影。似精密儀器讀數。
**色盤**：`bg 000000` · `surface 0B0F0C` · `text E7F2E9` · `muted 7C8C80` · `accent 8CFF9E` · `warn FFB454` · `danger FF5D5D` · `line 1C2A20`
**招牌零件**：K02 大數字、K03 眉標、K04 狀態點、K14 走勢、K16 1px 網格。
**LVGL 落法**：直接。圓角 0–4；分隔用 1px `obj`；focus＝2px accent 邊＋左 4px accent 條；
唔用 shadow。文字用 zh 16／zh_s 12；數字 numXL 48。
**適合**：全頁，尤其 pixel_controller 上「模式／亮度／速度」大字。
**參考**：[Passport OS](https://github.com/iCurrer/Passport-OS)（240×320、LVGL 9.5、黑底 `#000000`＋`#4CD964`＋底部頁碼點；有完整 UI_DESIGN_SPEC）、[InfiniTime](https://github.com/InfiniTimeOrg/InfiniTime) 的錶面資料密度。
**唔好**：全部字都上 accent；7 個色一齊出。每個 screen 只留 1 accent + 1 warn。

#### S02 · Rack Panel 機架面板　★★★

**主打**：似 90 年代音響／合成器／OP-1：深灰面板、方角、1px 絲印、橙色同黃色小燈。
**色盤**：`bg 141618` · `panel 202326` · `text E8E4D8` · `muted 8D9398` · `orange F06A2D` · `yellow E4C948` · `green 7EE787` · `line 3A3F44`
**招牌零件**：K09 開關列、K10 滑桿列、K11 步進器、K18 鍵帽、K12 分段條、K04 狀態點。
**LVGL 落法**：直接。radius 0–2；1px border；label 貼左上（小標）＋下面 16px 中文；
開關用 `switch` 現成、滑桿用 `slider`。想「鍵帽」可以用 `button` + 1px dark border，或 obj 底邊高光。
**適合**：控制／Lab／設定——最夾你個旋鈕。可以用「橙色只代表可以轉嘅值，綠色＝運作中」做符號系統。
**參考**：[Teenage Engineering OP-1 field（官方 guide）](https://teenage.engineering/guides/op-1)、[OP-1 field 產品頁](https://teenage.engineering/store/op-1-field)。
**唔好**：一版太多橙色；彩燈只做狀態，唔好當 decoration。

#### S03 · Avionics Cluster 航電儀表　★★☆

**主打**：半圓弧表、刻度、對齊嘅數字讀數；像汽車/飛機儀表板。
**色盤**：`bg 080B0E` · `panel 11171C` · `text E9F0F5` · `muted 7A8995` · `amber F5B942` · `cyan 6FD3FF` · `danger FF6565` · `line 27333C`
**招牌零件**：K13 弧表、K02 大數字、K04 狀態點、K12 分段條、K10 滑桿列、K17 終端行。
**LVGL 落法**：要加 **arc `bind.value`**／起止角；刻度用 8–16 條小 `obj`；唔好做指針動畫，
直接大數字＋弧就夠。兩個弧並排（左：亮度，右：FPS／速度）最平衡。
**適合**：pixel_controller（模式／亮度／計時）、Pixel Lab（PWM 通道／RGB 亮度）。
**參考**：[SimpleVescDisplay](https://github.com/NetworkDir/SimpleVescDisplay)（320×240、speed hero＋5 cells＋chart）、[esp32-car-dashboard](https://github.com/Pan-wh/esp32-car-dashboard)（466×466 六表盤）、[Car-Dashboard-ESP32-CYD](https://github.com/muki01/Car-Dashboard-ESP32-CYD)。
**唔好**：齒輪感太重；320×240 只放得落 1–2 個主要 gauge。速度嗰啲裝飾刻度會變雜訊。

#### S04 · Cyber HUD 科幻儀表　★★☆

**主打**：深藍黑、cyan／amber 線條、角括號、十字線、layered 註解。最強世界觀、最易過火。
**色盤**：`bg 030A12` · `surface 071825` · `text D9F2FF` · `muted 6F90A0` · `cyan 29E3FF` · `amber FFB000` · `magenta FF336E` · `green 7CFF8A`
**招牌零件**：K13 弧表、K14 走勢線、K16 網格底、K02 大數字、K04 狀態點。
**LVGL 落法**：arc＋obj 邊框＋label；用 1px 線做角括號，唔好靠 blur glow。做完先睇 LVGL
重繪係咪仲順。**全部頁同一套 HUD** 才可以；如果得 Lab 一頁係 HUD、其餘係 RenderDock 會分裂。
**適合**：Lab／pixel effect 頁；或者索性成套。
**參考**：[fbiego/jarvis-lvgl-esp32](https://github.com/fbiego/jarvis-lvgl-esp32)、[Cyberpunk Nexus boilerplate](https://github.com/RTechAI/esp32-p4-cyberpunk-nexus-ui-boilerplate)（1024×600、**source-available**：只睇語彙）、[LVGL-AI-Studio](https://github.com/dazeb/LVGL-AI-Studio) 有 Cyberpunk／Midnight／Retro 主題 preset。
**唔好**：7 個色一齊閃；全部 label 都大寫加角括號（好快累）。

---

### B. 數碼／資料系

#### S05 · TTY Phosphor 螢光終端　★★☆

**主打**：綠／琥珀 phosphor、等寬字、命令提示 `>`、方塊 cursor、反白 focus 行、ASCII 進度。
**色盤**：`bg 020604` · `surface 06100A` · `text C8F5C8` · `muted 5D865D` · `accent 9BFF9B` · `amber FFD166` · `danger FF6B6B` · `line 18311D`
**招牌零件**：K17 終端日誌、K03 眉標、K12 分段條（ASCII block）、K02 大數字、K01 反白 focus。
**LVGL 落法**：**要新等寬字型**（LVGL `unscii_16`／Sarasa Mono TC／JetBrains Mono 等）。
焦點用反白 `obj`（亮底黑字）。中文 16px 保持 zh；唔好強求中文也等寬（本來就係全形）。
**適合**：網絡／設定／log 頁；放到全機反而太過 gimmick。
**參考**：[btop](https://github.com/aristocratos/btop)（終端 UI 配色／密度）。
**唔好**：三句唔埋就 `[OK]`；所有頁都開足 16 種綠。

#### S06 · Pixel Handheld 像素掌機　★★☆

**主打**：似 8-bit 掌機：方角、2px 邊框、硬陰影（offset 實色）、pixel font、有限色板、dither。
**色盤**：`bg 0D1321` · `panel 1B2433` · `text FFF1D6` · `muted A9B2C0` · `yellow FFD23F` · `red EF476F` · `teal 2EC4B6` · `line 3A4961`
**招牌零件**：K02、K07 列表行、K08 圖示磚、K12 分段條、K18 鍵帽、K15 頂部分段。
**LVGL 落法**：radius 0；2px border；硬陰影用另一塊錯位實色 obj（唔好用 LVGL `shadow`，
佢會 blur）。字型要 pixel（`unscii_16`；中文可考慮 OFL Fusion Pixel／Cubic 11）；圖示都要 pixel 一套，
唔好 line-icon 混 pixel font。漢字若保留 4bpp anti-alias 會唔夠 pixel，要諗清楚。
**適合**：全頁，尤其 launcher／Lab；最有「你呢個 project」個性。
**參考**：[esp_pomodoro_timer](https://github.com/khlebobul/esp_pomodoro_timer)（LVGL `unscii_16` pixel 風）、[FoloToy/ai-passport](https://github.com/FoloToy/ai-passport)（240×320 像素菜單、3 鍵）、[Playdate 設計指南](https://help.play.date/developer/designing-for-playdate/)（1-bit＋dither）。
**唔好**：anti-alias 字＋pixel 字一齊；太多 1px 線會糊。

#### S07 · Metro Tiles 動態磚　★★★

**主打**：大細不一嘅純色方磚、白字、黑白底；每一磚＝一個入口／一個 live 數字。
**色盤**：`bg 000000` · `text FFFFFF` · `blue 006CBE` · `green 4D7A00` · `orange B33C00` · `yellow 8A6A00` · `magenta 8C0078`
　（Windows 原色太亮，白字對比唔夠；上面係加深版，正文白字仍 ≥4.5:1。）
**招牌零件**：K08 大圖示磚、K02 live 數字、K05 小 chip、K04 狀態點。
**LVGL 落法**：直接。320×240 可做「2 大＋2 小」或 4×3 小磚；每塊 `obj` 有 `on_press`；
focus＝粗白邊／反白。可用 `nav` 次序保證逐格行。
**適合**：launcher（8 個入口）＋Lab tile 首頁。
**參考**：[fbiego/windows-10-mobile-lvgl](https://github.com/fbiego/windows-10-mobile-lvgl)（Start live tiles；LVGL；320×480 機）、[Metro 設計語言](<https://en.wikipedia.org/wiki/Metro_(design_language)>)。
**唔好**：大磚內再放細磚＋好多字；一磚一數字。白字只放在加深色上。

#### S08 · Bento Grid 便當盒　★★★

**主打**：大細唔同嘅圓角卡、8px gap、每格只做一件事；似 Apple 發佈會 bento。
**色盤**：`bg 0F1115` · `card 171B22` · `border 2A303B` · `text E6EDF3` · `muted 8B98A8` · `green 63E6BE` · `blue 5DA9FF` · `amber FFB86C`
**招牌零件**：K06 卡殼、K02 hero、K03 眉標、K14 走勢、K04 狀態點、K05 chip。
**LVGL 落法**：直接。320×240 用「1 大（約 196×112）＋2 細（約 96×112）」；radius 12–16；
`chart` 擺細卡；唔好每張卡都 shadow。
**適合**：launcher 的狀態總覽、Lab dashboard；**設定頁唔啱**（改成 list）。
**參考**：[HomeTiles](https://github.com/GalusPeres/HomeTiles)（ESP32 touch dashboard；tile/popups）、[Tesserae](https://github.com/dmellok/tesserae)（e-ink＋LVGL widget gallery；AGPL-3.0，抄 code 前要留意）。
**唔好**：9 張卡一齊、每張字細到 12px；一屏只留一個 hero。

---

### C. 紙本／平面系

#### S09 · Editorial Almanac 紙本編輯　★★☆

**主打**：米白紙、墨黑、朱紅；像雜誌／年鑑內頁：大型襯線標題＋細 rule＋編號。
**色盤**：`paper F4EFE4` · `ink 1D1B18` · `muted 6B6256` · `rule D8CDB9` · `accent B6442A` · `gold 9A7A2B`
**招牌零件**：K02、K03 編號（`01 / 06`）、K06 直角卡、K07 目錄行、K15 分段、細 rule 用 1px obj。
**LVGL 落法**：要**中文襯線字型**（例：Noto Serif TC subset）＋最好有多一個字重；加 `letter_space`。
冇襯線就只係「米白底嘅普通 UI」。兩色印刷（paper＋ink），朱紅只做章／警示。
**適合**：launcher／設定；一個 screen 只講一個故仔。
**參考**：[Editorial design](https://en.wikipedia.org/wiki/Editorial_design)、[TRMNL](https://usetrmnl.com/) 的電子紙頁面。
**唔好**：圓角卡＋shadow（會破壞紙本）；字太細。

#### S10 · Swiss Grid 瑞士網格　★★★

**主打**：嚴格欄格、齊左、粗黑線、原色色塊；objective、有數學感。
**色盤**：`paper F6F4EE` · `ink 111111` · `accent E5383B` · `blue 1D4ED8` · `yellow D9A400` · `grey 6A6964` · `line C9C6BD`
**招牌零件**：K02 大數字、K03 眉標、K12 分段、K14 走勢、K16 網格、K15 分段。
**LVGL 落法**：直接；不過你嘅 spec 係絕對座標，所以要自己定 8px 基準同 16px gutter。
圓角 0；可用大色塊做「章」。要 `letter_space` 嘅英文小標就係唯一小缺口。
**適合**：全頁——尤其 8×8 / 16 通道嘅 lab data 頁；table-like 數字對齊好看。
**參考**：[Swiss Style (design)](<https://en.wikipedia.org/wiki/Swiss_Style_(design)>)。
**唔好**：將瑞士格變成「好多線」；留白都要有。

#### S11 · E-Ink Broadsheet 電子紙報　★★★

**主打**：白底黑字、粗黑 header bar、48px 大數字、粗細 rule、最多一個紅 accent（嚴重警示）。
**色盤**：`bg FFFFFF` · `ink 000000` · `muted 595959` · `light E6E6E6` · `accent C62828` · `line BFBFBF`
**招牌零件**：K02、K03、K07 列表、K12 分段、K16 1px 網格、K18 方角鍵帽。
**LVGL 落法**：直接、最低成本；radius 0；零 shadow；大字＋粗線；黑 header band 用 obj 做。
同現有 RenderDock 完全相反風格，一睇就認得。
**適合**：全頁；特別想要「日光下都清楚」／省電感。
**參考**：[TRMNL Screen Templating](https://docs.trmnl.com/go/private-plugins/templates)（1-bit/4 灰階）、[Playdate 設計指南](https://help.play.date/developer/designing-for-playdate/)、[Tesserae](https://github.com/dmellok/tesserae)。
**唔好**：用灰色當「有型」；純黑白已經夠。

#### S12 · Neo-Brutalist 新粗野　★★★

**主打**：粗黑邊（3px）、硬 offset 陰影（4×4 純黑）、螢光撞色、超大標題、圓角 0。
**色盤**：`cream FFF6E5` · `ink 111111` · `yellow FFD400` · `pink FF4F9A` · `cyan 4CE0FF` · `violet 8B5CF6` · `muted 454545`
**招牌零件**：K18 鍵帽、K06 卡殼、K05 chip、K02、K12 分段、K20 連線。
**LVGL 落法**：直接。**硬陰影要靠後面一塊 offset 實色 obj**（LVGL `shadow` 係模糊嘅）；
邊用 3px border；按下可以將 obj 移入 2px 做「撳扁」感。focus 用雙線或反白。
**適合**：launcher／Lab；唔建議成個設定頁都螢光。
**參考**：[neobrutalism.dev](https://www.neobrutalism.dev/)；[lvgl_theme_shadcn](https://github.com/AlixANNERAUD/lvgl_theme_shadcn) 嘅 button variants/state 可以借邏輯（唔係抄neo風格）。
**唔好**：全部色一齊上；粗邊配超細字。

---

### D. 識別／圖解系

#### S13 · Dot Matrix 點陣　★☆☆

**主打**：黑底白點、像 LED 點陣屏；數字用點陣字、微字距、紅色小點做警示。
**色盤**：`bg 000000` · `text FFFFFF` · `muted 8A8A8A` · `red E60012` · `dim 333333`
**招牌零件**：K02 點陣數字（新字型）、K12 分段塊、K04 狀態點。
**LVGL 落法**：**要點陣字型**（只做英文／數字最實際）；中文點陣字型檔案大、要 subset。
靜態點陣圖可以用字型 glyph 或小圖，唔好開 16×16=256 個 obj 做數字（重繪成本）。
**適合**：Lab 頁的標題／副裝飾，「狀態」字。
**參考**：[Nothing 官方](https://www.nothing.tech/)（dot-matrix 品牌語彙）。
**唔好**：全套都用，因為中文字型同 320×240 成本最高；冇 font 就似殘缺。
**成本提醒**：呢個係咁多個方向中最需要預算嘅，唔好當「即用」。

#### S14 · Blueprint 藍圖　★★☆

**主打**：深藍底白色工程線、grid paper、箭咀標註、數字 callout、等寬字；像技術圖。
**色盤**：`bg 0A2647` · `text EAF2FF` · `muted 9EBBDB` · `grid 173B63` · `pale 9EC5FF` · `amber FFC857` · `cyan 6CE5E8`
**招牌零件**：K16 網格、K03 callout、K07 規格列、K20 連線、K02、K12。
**LVGL 落法**：grid 用線 obj（16 條都好）；虛線／箭咀要 repeated obj 或者等新 line widget。
`zh_s` 做 annotation；英文大寫做工程感。
**適合**：network 設定／診斷／NC4 route 解說頁，或者 Lab 參數。
**參考**：[Blueprint](https://en.wikipedia.org/wiki/Blueprint)；S10 嘅 grid 都可以互相參考。
**唔好**：成個 UI 都做圖；用太多 callout。

#### S15 · Node Map 網絡拓撲　★★☆

**主打**：節點咭＋連線、顯示 NC4 links／routes；一眼睇到「邊條線去邊」。
**色盤**：`bg 0A1220` · `card 132033` · `border 263B58` · `text E3EDF8` · `muted 8EA6BF` · `cyan 5AD8FF` · `green 64F0B0` · `amber FFC857` · `red FF7070`
**招牌零件**：K07 node tile、K04 狀態點、K05 chip、K20 連線、K17 日誌、K02 大數字。
**LVGL 落法**：節點 tile 現成；**連線今日 spec 冇**——要 `lv_line`／自繪，或 1px obj 正交折線。
若做動態 routes，要先諗 layout 同 scroll；先做靜態一頁最穩。
**適合**：remote／now_setting 嘅 network 頁，或新嘅「NC4 路線圖」頁。
**參考**：[React Flow](https://reactflow.dev/)（節點編輯器視覺／連線風格）；[openHASP](https://github.com/HASwitchPlate/openHASP)（頁面化 HMI 數據）。
**唔好**：3 條 link 整到滿屏線；一屏最好 3–5 個 node。

#### S16 · Bauhaus Blocks 包浩斯　★★☆

**主打**：圓、方、原色（紅／藍／黃）、粗黑線、非對稱平衡；構成主義的張力。
**色盤**：`paper EFE9DC` · `ink 111111` · `red C92A2A` · `blue 1D4E89` · `yellow D9A400` · `muted 57544E`
**招牌零件**：K13 圓弧、K06 方形卡、K02 大數字、K16 格線、K05 色塊 chip。
**LVGL 落法**：obj 圓／方／粗線直接砌；三角形／斜線要 self-draw（唔好為咗佢加 widget）。
大字＋幾何形要留白；唔好三原色全部大面積。
**適合**：launcher／設定／about；較藝術向。
**參考**：[Bauhaus](https://en.wikipedia.org/wiki/Bauhaus)。
**唔好**：細字都用原色；形狀搶走資訊。

---

### 灰名單：有 style 但 LVGL 唔划算

| 風格 | 為何唔建議全套 | 可以點做 |
|---|---|---|
| Claymorphism | 需要 inner shadow、多層柔陰影、超圓；LVGL 只有外陰影／線性 gradient，320×240 亦太細 | 只借「粉彩＋大圓角＋柔和語言」，唔做真立體；或者做少少裝飾卡 |
| Neumorphism | 同上（inner shadow 最重要），而且低對比對旋鈕 focus 致命 | 唔好；改用 S01／S10 |
| Glassmorphism | 真 backdrop blur 唔支援；HelixScreen glass gate 喺 16bpp ESP32 直接唔 compile | 你已經有 RenderDock 半透明版（`opa`），最多用嚟做 card，唔好追求真 blur |
| 3D／photoreal／大動畫 | 需要 images、GPU／大量重繪 | 最多用個 icon／背景；唔好做頁面主體 |

參考：[Claymorphism 解說](https://blog.logrocket.com/ux-design/what-is-claymorphism/)、[HelixScreen Theme System](https://github.com/prestonbrown/helixscreen)（glass 只喺可用硬件開）、[Glassmorphism](https://en.wikipedia.org/wiki/Glassmorphism)。

---

## 4. 若果要揀：頁 × 風格

| 頁 | 先考慮 | 避免 |
|---|---|---|
| launcher（主控） | S07 Metro／S08 Bento／S01 Signal Mono／S10 Swiss／S06 Pixel | 一開機太花；入口唔清楚 |
| pixel_controller（控制） | S02 Rack／S03 Avionics／S01 Signal Mono | 太多嘢爭 focus；弧表多過 2 個 |
| pixel_lab_pca/rgb/apa（Lab） | S03 Avionics／S02 Rack／S04 HUD／S10 Swiss／S14 Blueprint | 設定型表單式；太多色 |
| remote／now_setting（網絡） | S15 Node Map／S14 Blueprint／S05 TTY | 花巧動畫、太細字 |
| settings（設定） | S01 Signal Mono／S10 Swiss／S11 E-Ink／S05 TTY／S09 Editorial | 大量 hero＋藝術排版 |

**一機一套**先係正路：唔好一頁 RenderDock、一頁 HUD 咁砌（會唔似同一個產品）。
想做對比，就開兩個 `targets/` 項目各做一套，再揀。

---

## 5. 真・來源清單（可以繼續掘）

### 5.1 LVGL 官方／工具／主題（最少要先睇）

| 來源 | 攞咩 |
|---|---|
| [LVGL demos](https://lvgl.io/demos)／[demo 原始碼](https://github.com/lvgl/lvgl/tree/master/demos) | Widgets／Music／Benchmark 官方示範；Music 最啱 480×272 或 272×480 直向 |
| [LVGL examples](https://docs.lvgl.io/master/examples.html)／[Editor tutorials](https://github.com/lvgl/lvgl_editor/tree/master/tutorials)／[viewer.lvgl.io](https://viewer.lvgl.io/) | 100+ C／XML 例子；Online Viewer 直接試，唔使裝 |
| [lvgl_theme_shadcn](https://github.com/AlixANNERAUD/lvgl_theme_shadcn)（MIT） | **最值得讀**：LVGL 9.6 全 widget 的 state、badge/alert/card/skeleton 角色、9 基色×18 accent、dark/light，明言無 shadow/blur/gradient 都便宜好看；可以借 token／狀態命名 |
| [LVGL Style Sheets（LSS）](https://github.com/ByteWelder/LSS)（MIT） | 「靚 theme 可以用 CSS-like 文件寫」嘅做法；你個 design system 未來可參考 |
| [HelixScreen Theme System](https://github.com/prestonbrown/helixscreen) | 角色化 style、semantic tokens、responsive；glass family 只喺夠快硬件開（ESP32 16bpp 唔編） |
| [LVGL-AI-Studio](https://github.com/dazeb/LVGL-AI-Studio)（MIT） | 有 template library、Cyberpunk／Midnight／Retro theme preset；只當點子來源，AI code 要自己驗 |
| [EEZ Studio](https://github.com/eez-open/studio)／[SquareLine Vision](https://vision.squareline.io/) | 可拖 UI 再出 LVGL code；用嚟快速預覽，唔一定要入你個 JSON pipeline |
| [openHASP](https://github.com/HASwitchPlate/openHASP)／[ESPHomeDesigner](https://github.com/koosoli/ESPHomeDesigner) | 可配置嘅 HMI／頁面嘅真實產品樣式；openHASP 以 JSON 頁面為主，啱參考「資料驅動 UI」 |

### 5.2 完整 UI 專案（睇截圖／睇零件）

| 來源 | 平台／解像度 | 為何值得睇 |
|---|---|---|
| [Passport OS](https://github.com/iCurrer/Passport-OS)（MIT） | ESP32-C3／240×320／LVGL 9.5；3 鍵；8 頁 | 黑底極簡、page indicator、所有頁座標／字體／色值寫到足；S01 嘅藍本 |
| [Smartwatch-ESP32](https://github.com/muki01/Smartwatch-ESP32)（MIT） | ESP32-S3／368×448／LVGL 9.6 | 4 錶面＋11 app＋70 頁畫廊；widget kit／預渲染過場／quick settings 嘅做法 |
| [windows-10-mobile-lvgl](https://github.com/fbiego/windows-10-mobile-lvgl) | LVGL／320×480 | Live tiles、lock screen、settings；S07 嘅藍本 |
| [Jarvis LVGL ESP32](https://github.com/fbiego/jarvis-lvgl-esp32) | 7" 800×480 | Cyber HUD 的實際佈局；S04 |
| [fbiego/train_route](https://github.com/fbiego/train_route) | LVGL Editor／XML | 一個「車站 slider」嘅獨立 widget 點樣打包；零件思維 |
| [fbiego/esp32-lvgl-watchface](https://github.com/fbiego/esp32-lvgl-watchface) | LVGL | binary watchface → LVGL 的產生器；大量錶面點做 |
| [HomeTiles](https://github.com/GalusPeres/HomeTiles)（MIT） | ESP32／4–10.1" 觸控 | Tiles／popup／head bar／dark＋light；S08 嘅現實版；MIT |
| [Tesserae](https://github.com/dmellok/tesserae)（AGPL-3.0） | e-ink／LCD；LVGL 原生 renderer | 30+ 面板、widget gallery、e-ink dither；UI 零件同排版好成熟（但 AGPL，只參考） |
| [SimpleVescDisplay](https://github.com/NetworkDir/SimpleVescDisplay)（MIT） | ESP32 CYD／320×240 及 480×320／LVGL 9 | hero speed＋5 configurable cells＋chart；S03 嘅最佳同解像度參考 |
| [esp32-car-dashboard](https://github.com/Pan-wh/esp32-car-dashboard)（個人用途） | 466×466 圓 AMOLED／LVGL 8.4 | 6 種表盤：模擬鐘／速度表／導航／照片；要留意使用條款 |
| [Car-Dashboard-ESP32-CYD](https://github.com/muki01/Car-Dashboard-ESP32-CYD) | ESP32 CYD | 另一款 LVGL dashboard，可補充儀表風格 |
| [esp_pomodoro_timer](https://github.com/khlebobul/esp_pomodoro_timer) | ESP32-S3 AMOLED／LVGL | retro pixel、unscii_16；S06 參考 |
| [FoloToy/ai-passport](https://github.com/FoloToy/ai-passport) | ESP32-C3／240×320／LVGL | 像素風菜單＋角色動畫＋3 鍵（同 Passport OS 同源） |
| [InfiniTime](https://github.com/InfiniTimeOrg/InfiniTime) | PineTime／LVGL | 大量 watchface；高密度資料排版 |
| [X-TRACK](https://github.com/FASTSHIFT/X-TRACK) | STM32 單車碼表／LVGL | GPS 離線地圖、速度／軌跡；資料密度極高 |
| [halo](https://github.com/yashmulgaonkar/halo) | ESP32 空氣品質監測 | RGB ring＋touchscreen；儀表＋環境感 |
| [Monica](https://github.com/Forairaaaaa/Monica)／[OV-Watch](https://github.com/No-Chicken/OV-Watch) | DIY 手錶 | 更多小屏 UI style |
| [cyd-weather-station](https://github.com/nicholaswilde/cyd-weather-station) | ESP32 CYD | Catppuccin 主題天氣站；可借 palette／卡片節奏 |
| [M5-Tab5-ESPHome-LVGL](https://github.com/Axellum/M5-Tab5-ESPHome-LVGL) | ESP32-P4 Tab5／ESPHome LVGL | 較新嘅大屏 Home Assistant 面板 |
| [marine-display-theme-studio](https://github.com/Sail-Tech/marine-display-theme-studio) | HTML＋LVGL 主題工作室 | 海事儀錶風、單文件 theme studio；啱 S03/S04 類 |
| [openHASP](https://github.com/HASwitchPlate/openHASP) | ESP32 HMI | 全 JSON 可配置頁面；同你個資料驅動方向近 |

### 5.3 純風格／排版參考（唔係 LVGL code）

| 來源 | 對應 |
|---|---|
| [Swiss Style (design)](<https://en.wikipedia.org/wiki/Swiss_Style_(design)>) | S10 |
| [Bauhaus](https://en.wikipedia.org/wiki/Bauhaus) | S16 |
| [Metro (design language)](<https://en.wikipedia.org/wiki/Metro_(design_language)>) | S07 |
| [Editorial design](https://en.wikipedia.org/wiki/Editorial_design) | S09 |
| [Blueprint](https://en.wikipedia.org/wiki/Blueprint) | S14 |
| [Teenage Engineering OP-1 field guide](https://teenage.engineering/guides/op-1)／[產品頁](https://teenage.engineering/store/op-1-field) | S02 |
| [Playdate：Designing for Playdate](https://help.play.date/developer/designing-for-playdate/) | S11／S06（1-bit、dither 限制） |
| [TRMNL Screen Templating](https://docs.trmnl.com/go/private-plugins/templates) | S11／S08（1-bit、4 灰階、e-ink 排版） |
| [neobrutalism.dev](https://www.neobrutalism.dev/) | S12 |
| [shadcn/ui](https://ui.shadcn.com/)／[tweakcn](https://tweakcn.com/) | 主題／state／component token 參考（lvgl_theme_shadcn 係佢嘅 LVGL 版） |
| [Nothing](https://www.nothing.tech/) | S13 dot-matrix |
| [btop](https://github.com/aristocratos/btop) | S05 terminal |
| [React Flow](https://reactflow.dev/) | S15 node graph |
| [Claymorphism 解說](https://blog.logrocket.com/ux-design/what-is-claymorphism/) | 灰名單 |
| [Catppuccin palette](https://catppuccin.com/palette/) | 配色靈感（例：cyd-weather-station） |

### 5.4 字型（要新風格就靠佢）

| 用途 | 字型 | 授權 |
|---|---|---|
| 中文像素（S06/S13） | [Fusion Pixel](https://github.com/TakWolf/fusion-pixel-font)、[Ark Pixel](https://github.com/TakWolf/ark-pixel-font)（16px 已廢棄）、[Cubic 11](https://github.com/ACh-K/Cubic-11) | OFL 1.1 |
| 中文襯線（S09） | [Noto Serif CJK／TC](https://github.com/notofonts/noto-cjk) | OFL 1.1 |
| 中文等寬（S05/S14） | [Sarasa Gothic](https://github.com/be5invis/Sarasa-Gothic)（Mono TC） | OFL 1.1 |
| ASCII pixel | LVGL 內建 `unscii_16`／`unscii_8` | LVGL 跟佢 licence |
| 數字 font | 現有 Montserrat 12/16/22/48，或自轉 | 睇 LVGL 的授權 |

轉字型：用 `lv_font_conv`（LVGL 9 要 `bitmap_format=1`）出 `.bin`，放
`firmware/components/ui/lvgl/fonts/`，改 `project.json.fonts`，跑 `ui_spec.py check`／
`ui_spec.py baseline`。字庫只包用到的字（尤其中文），細啲又唔會缺字。

### 5.5 授權提醒

- 上面列嘅 MIT／OFL 只係嗰個 repo 自己寫嘅；**用之前要逐個再核**（特別係冇明確 LICENSE 嘅 repo；
  例如 `esp32-car-dashboard` 係「個人用途」、`Cyberpunk Nexus` 係 source-available、Tesserae 係 AGPL）。
- 做法：**只借 idea／語彙／配色**，唔 copy code／image／font，咁就唔關人哋 license 事；
  真要 copy，就逐個保留 attribution 同 license，亦唔好 commit 人哋嘅截圖落公開 repo。
- 風格本身唔受 copyright 保護；版面、程式碼、字型檔、圖就受。

---

## 6. 下一步（等用家揀款）

1. 由 16 個入面揀 **1–2 個**（建議：S01、S02、S03、S11 先）。
2. 我照 `web_tools/ui_design/targets/<名字>/` 格式做 HTML 320×240 一頁主控＋一頁控制／設定
   → 做 `fw/*.json` 復現 → `python3 tools/ui_spec.py check --ui-dir web_tools/ui_design`。
3. 用家睇過 HTML／模擬器，至決定係唔係抄去 `firmware/components/ui/lvgl/`；到時才跑
   `ui_spec.py check`、baseline、build、上板。
4. 想「倉庫」持續大：每次見新 style 照下面模板加一段；累積夠就做一個 style 選擇器（覽表）。

### 新風格卡模板

```yaml
id: S17
name: "<中文名> / <English name>"
family: instrument | print | digital | diagram
fit: "★★☆"            # ★★★ 即用、★★☆ 加字型／小欄位、★☆☆ 只局部
one_liner: "<一句命題>"
palette:               # 6–8 個，標明角色
  bg: "0x......"
  surface: "0x......"
  text: "0x......"
  accent: "0x......"
  ...
parts: [K02, K04, K14] # 招牌零件
pages: [launcher, pixel_controller]
lvgl:
  ready: "label/obj/slider..."
  needs: "arc bind.value；pixel font..."
sources: ["https://..."]   # 只列你睇過、確認存在嘅
caution: "<唔好咁做>"
```

---

*調研日期：2026-12-22；16 個方向、22 件零件、59 個來源連結。呢份冇改任何 firmware UI 或 build 資產。*
