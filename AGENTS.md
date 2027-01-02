# 雷霆大文件 — esp_Net-Core 專案總覽（所有 AI 必讀）

> **這份是咩**：呢個 repo 的 AI onboarding 總文件。任何人（AI 或新維護者）第一次接觸
> 這個專案，**先由頭讀到落尾**，再開始改任何東西。細節文件在 `docs/`，但方向、鐵律、
> 工作流程、最常踩的坑全部在這一份。
>

> **最後更新**：2027-01-02（player compositor：player_mix_task 最終合成器、資源 channel／DIRECT／BLEND、LVGL page 交接；prepare barrier 修正）
> **2027-01-02（LV 文字／字型）**：`feat/lv-json-base` 補回 `origin/main` 字型修正
> （`zh_hant_16` cmap 遮蔽甦／覺／戰、`zh_hant_12` 補 179 字、`pixel_controller` mode labels
> 改 zh／zh_s）；再補 `›`／`…類＋`、`zh_s` 1 s 熱載入＋`status display.ui.font_s`、
> `tools/ui_fontbin.py` LVGL 9.6 cmap lookup、`ui_spec.py check` runtime C 字串缺字閘門、
> `ui_font_extend.py` loca／kern 修正。動態 mode 名由 mode catalog／page meta 提供；
> `ui_registry.ncst` 係可重建 page metadata cache，唔係字型註冊表。詳
> [`status §7.1004`](docs/00_pm/status/page-11.md#7-1004)／[`ui-design.md`](docs/02_guides/ui-design.md) §11。
> **2027-01-02 真機**：CP-F 經 `tools/ota.py` OTA `fw=v0.1.0-92-g3393047f`／`app=16adabf4`
> （image 2,595,504 B sha `5de34a82…`）；FAT 頁面文字／zh_hant_16／zh_hant_12 改檔約 1 s 熱載入
> （log `UI 熱載入：fonts → page home 已重建`／`registry gen → 重建 home`），毋須 OTA；
> `display.ui` `font=fat/fat`、`font_s=fat`、errors=0。備份還原只還原 config／tasks／state，
> **唔還原舊 `/ui/**`**；CP-F seed `usb0 msc` 改 0（commit `3393047f`）避免 OTA 後交 FAT 黑屏。
> 詳 [`status §7.1005`](docs/00_pm/status/page-11.md#7-1005)。
> **2027-01-02 再修**：冇模式提示拿掉全形括號（`（未有任何模式）`→`未有任何模式`，
> 120 px cell：128→96 px 一行）；CP-F OTA `fw=v0.1.0-94-ga0c3d3cb`／`app=151a6e80`，
> 入 `pixel_controller` 真機驗 0 筆模式 errors=0。詳
> [`status §7.1006`](docs/00_pm/status/page-11.md#7-1006)。
> **2027-01-02（player 分層）**：mode JSON video／audio 播放控制權搬回 `player_task`
> （新 `player_mode_loop` 10 ms → `nc_player_mode.c`）；`render_task/nc_mode_media.c`
> 已刪，`nc_px_content` 只發佈 `sys/mode` 的 `nc_mode_media_state`（seqlock）；
> `audio_task` 只做 sink／pump，`pixel.tracks` raw `.bin` 留 `pixel_paint_task`
> （pixel-only build 的 LED 輸出層）。Host tests 全過；CP-F／Matrix build 過；CP-F OTA
> `fw=v0.1.0-96-g338dde56`／`app=904f3172` 真機見 `player_mode_loo` loop。詳
> [`status §7.1007`](docs/00_pm/status/page-11.md#7-1007)。
> **2027-01-02（prepare barrier）**：先量 C 版預備時間（CP-F：video 160×120
> first_frame ~217–225 ms，其中 200 ms 係 `mix_begin` 固定 wait；AVI 8→200 格檔案
> 大細唔影響；start_frame=100 +50 ms；audio 1 軌 3.9 ms／4 軌 14 ms；pixel open+首讀
> ~2 ms；舊 MPY 冇 request→READY 實測）。再實作 **所有檔案真正 prepared 才 release
> 時間軸**：`sys/mode/nc_mode_media_prep` owner ack＋`nc_mode_media_state.phase/
> prep_id`；content PREPARING（timeout 3 s fail-closed）；player_task video 首幀
> decoded park／audio prepare armed；paint apply 時 prebuf pixel 第一格。
> Host tests 全過；CP-F／Matrix／combined build 過；CP-F 真機 PREPARE→RUN 驗
> video prepare ack 225.8 ms、缺檔 11.7 ms fail。詳
> [`status §7.1008`](docs/00_pm/status/page-11.md#7-1008)／
> [`mode-media-tracks.md`](docs/03_notes/mode-media-tracks.md) §4.3–§4.4。
> **2027-01-02（修正）**：用家指正 display／fullscreen 模式通常冇 LVGL；prepare
> barrier 改用**既有 PAUSED＋prep gate（prep_id／valid）**，刪除
> `NC_CONTENT_PREPARING`／`NC_MODE_PLAY_PREPARING`／`phase`（唔新增 playback
> state）。display mode 用通用 UI suspend 機制（`lvgl_task` strong hook＋
> `player_mix` weak ref）：有 LVGL 就等 display_loop ack；冇 LVGL build／UI 未起
> 就跳過；移除固定 200 ms wait。CP-F 真機 `player.play 0` action→
> `session begin（UI=suspended）` 83 ms（舊 direct-track ~212 ms）；NoLvgl build
> 成功。詳 [`status §7.1009`](docs/00_pm/status/page-11.md#7-1009)／
> [`mode-media-tracks.md`](docs/03_notes/mode-media-tracks.md) §4.4–§4.5。
> **2027-01-02（player compositor）**：用家定案 LV／player 分開、pixel 系列只管理
> state／係 player 用家（唔直接交 compositor resource）。`player_mix_task` 成為
> 最終合成器：`nc_player_comp`（純 C、host 測）管理 VIDEO／UI／EXTRA 輸入通道與
> resources；單一 opaque 緊湊 layer→DIRECT（原 buffer 直推，零 copy）、多層→BLEND
> （PSRAM output、clip／z／alpha，同一 `blend565`）。player video 經 VIDEO channel；
> LVGL 頁面經 async `nc_player_mix_ui_page()` 交合成器（UI channel lazy；fullscreen
> begin 釋放 UI channel → 合成器只見 VIDEO→DIRECT；返 UI 第一頁再 lazy 申請）。
> `status comp` 可見決策／counts／channels；host `playerComp_test` 290 checks、全套
> 52 支過；CP-F／Matrix／combined／NoLvgl／UiOnly build 過；CP-F 真機（app c48e6afe）
> 驗 UI 換頁、fullscreen video 81 ms action→session、OSD fallback；BLEND 臨時 instrumentation
> 8 frames blend_us 7.4–9.1 ms（已刪）。**已本地 commit**（`75c12301`，未 push）；詳
> [`status §7.1010`](docs/00_pm/status/page-11.md#7-1010)／
> [`player-compositor.md`](docs/03_notes/player-compositor.md)。
> **2026-12-30（sys／status 搬遷）**：`0x10xx`（0x1002／0x1005／0x100D／0x100E／0x100F／0x1016）
> ＋discovery 靜態／FF 節流搬入 `components/action/sys_action/`；`0x1101`／`0x1103`／`0x1105`
> 搬入 `components/action/status_action/`（0x1103 原住 file_action；0x1104 只係回覆號，
> FILE_MKDIR 沿用）；`main.c` 的 `s_core_actions[]` 已刪，只餘 PXBENCH（0xF062）一個測試
> handler。所有產品域（file／hw／ota／pixel／sys／status）而家都住 `components/action/`。
> **2026-12-30**：`0x31xx` pixel.json 8 條集中到 `components/action/pixel_action/`
> （0x3101／0x3102／0x3107／0x3108 永遠編入；0x3103／0x3105／0x3106 要 render_task
> ＋`CONFIG_NETCORE_CONTENT`）。`sys/mode` 只留 0xF085／0xF086，`render_task` 只留
> 0xF06D／0xF06F／0xF087。action/ 各 schema 群組盤點見 `docs/01_protocol/commands.md` §4。
> （2026-12-22 AGENTS 重整：舊「最新更新」堆疊、~900 行歷史表已刪——
> 歷史睇 [`docs/00_pm/status.md`](docs/00_pm/status.md) 分頁索引同 git；AGENTS 只講**現況＋規則**）。
> **2026-12-23（dve）**：USB MSC 加 media-ready 閘門——FAT 經 `/ro` 驗證可讀前唔報 ready；
> disconnect 後才 arm，再由新一輪列舉見客。詳情 [`fat-ownership.md`](docs/03_notes/fat-ownership.md) §7。
> **2026-12-23（feat/lv-json-base）**：JSON→LVGL 翻譯器第一刀——current page 的 FAT
> override 即時熱更新／刪檔回內嵌／壞 spec rollback 上一頁（CP-F build 過，當時未上板）。
> 計劃見 [`lv-json-base-plan.md`](docs/00_pm/lv-json-base-plan.md)。
> **2026-12-23 晚（feat/lv-json-base 真機驗收）**：CP-F COM11 已上 `lv-json-base-2`
> （app `cbcc5516`）並真機過 hot-reload／rollback／ui.json／USB NC4 OTA；舊 pixel
> mixed_demo 與 18 個非 cache 舊檔已還原。詳情 status §7.931。
> **2026-12-23 晚 correction**：final 已 OTA `lv-json-base-4`（app `30535984`）——
> 8 頁原檔＋theme/icons/OSD/fonts 自動 seed 去 `/data/ui`，真機 `ui.src=fat`、
> `font=fat/fat`。詳情 status §7.932。
> **2026-12-23 late**：`launcher` 正名 `home`（標題主頁）；final `lv-json-base-5`
> （app `3f5e6a30`）真機 `page=home`、FAT 只有 `home.json`。WebMaster 檔案頁
> `.bin` 可直接開 binfont inspector（cmap／缺字）；詳情 status §7.933。
> **2026-12-23 深夜**：WebMaster 開 `.bin` 唔再自動下載（只用主動下載掣），cache-bust
> c；詳情 status §7.934。
> **2026-12-23 晚（UI log 分層＋`log_debug_mode` 真正控制）**：修 theme／icons 共用
> 同一個 `struct stat` 導致每秒全層熱載入；每圖層獨立 stamp、只重載真變嘅層、
> 成功才重建 page 一次；routine parse／per-pass detail 落 `ESP_LOGD`。
> `firmware/sdkconfig.defaults` 開 `CONFIG_LOG_MAXIMUM_LEVEL_DEBUG=y`；
> `nc_log.c` 把 `system.json:log_debug_mode`（0=簡 E/W/I、1=詳含 DEBUG）同時
> 套去 IDF runtime level＋mask；quiet 連 hook 都唔入、full 即時見細節。
> final CP-F `lv-json-base-8`（app `959e3098`）真機 quiet 8 s 0 行、full 3 s 186 行、
> 切返 quiet 6 s 0 行；詳情 status §7.935／§7.936。
> **2026-12-23 晚（16 MB CP-F WiFi 要編入、但 runtime 唔啟動）**：project defaults 用
> 原生 S3 WiFi（`NETCORE_WIFI=y`、`ESP_WIFI_REMOTE_ENABLED=n`、關 WiFi IRAM opts），
> `network.json:wifi.enable=0` 時連 `nc4_espnow_boot()` 都唔會偷 `esp_wifi_init`；
> 用 heap／PSRAM 放 UI parse temp、`s_cmd_binds`、WiFi scan buffer，final
> `lv-json-base-9`（app `e4ab5425`，2,613,696 B）真機 `wifi.compiled=1/state=off_config/
> enabled=0`、heap 30,871、`ui.page=home errors=0`、mixed_demo 播放中；詳情 status §7.937。
> **2026-12-23 晚 v10（CP-F 所有系統級 capability 預設有；USB 改 OTG CDC）**：
> 用家要求 USB CDC 預設可用；CP-F `wiring.json` USB.phy `usj-fs`→`otg-fs`，
> `board.json console=none`，`sdkconfig.defaults` `CONFIG_ESP_CONSOLE_NONE=y`；
> 舊 COM11 USJ 303A:1001 **消失**，Windows 現在見 **COM6 303A:4003（CDC+MSC）**；
> WebMaster `127.0.0.1:8011` active=COM6。S3 USJ／OTG 共用 FS PHY 只能二選一，
> 要返 USJ 必須同時改 wiring＋console 再 rebuild。`system.json usb.cdc_log=1`、
> `usb0 kind=usb index=0` 已解析成 CDC（`nc_port.c` `s_usb_kinds[0]=NC_LINK_CDC`）。
> TinyUSB runtime 食 internal heap：加 `CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY=y`
> ＋ `nc4.c s_parse_scratch EXT_RAM_BSS_ATTR`，`.ext_ram.bss` 30,196 B（包括 NC4
> parse scratch 16,410 B 同 IDF 自動搬 lwip/net80211/libpp BSS）。final
> `lv-json-base-10` app `60ea5c8f`／image 2,610,624 B／sha256 `001688d4…17b433`，
> 真機 COM6 USB CDC OTA 16.12 s；`wifi.compiled=1/state=off_config/enabled=0`、
> heap 55,343、`ui.page=home errors=0 reloads=1`、mixed_demo 142/144；詳情 status §7.938。
> **2026-12-23 v11（所有系統級 capability 預設 active；ESP-NOW 恢復系統能力）**：
> PSRAM BSS 解決 heap 後，移除 v9 的 `nc4_espnow_boot` WiFi gate；`nc_wifi_boot` 仍因
> `network.json wifi.enable=0` 而係 `off_config`（STA/AP 唔啟動），但 `nc4_espnow_boot`
> 照舊開 radio 做 ESP-NOW（`display.ui.espnow={ready:1,stage:99,err:0,enabled:1}`）。
> final `lv-json-base-11`（app `e80b05f4`、2,610,352 B、sha256 `d79b9880…ec9a7a3`），
> COM6 USB CDC OTA 15.94 s；還原後 `heap=24,067`、`ui.page=home errors=0 reloads=1`
> `draws=21`、mixed_demo 109/144；`status wifi` 仍 `{compiled:1,state:"off_config",
> enabled:0}`。註：機器上 WiFi driver 因 ESP-NOW 系統能力而初始化；如果「WiFi 唔啟動」
> 要嚴格到連 driver 都唔 init，就必須另外 gate ESP-NOW（會冇 ESP-NOW）。詳情 status §7.939。
> **2026-12-24 v16（tasks.json：-2 = build gate；-1 = runtime 開關）**：
> `ports/project/<...>/data/config/tasks.json` 的 `level`：`-2` → 該 `*_task` **唔編入 firmware**
> （無 component／板上 0x1005 冇）；`-1` → 已編入，但 runtime 預設唔啟動（普通開關）；
> `>=0` → 編入，runtime 再按 level/affinity 決定跑唔跑。`-2` 只喺建立 project／build 時用；
> firmware runtime 冇 build gate，見到 `-2` 只當負數（<0）→ 唔跑。所有 14 個 project 原本做
> build gate 嘅 `-1` 已改 `-2`（build 清單不變）。`CMAKE_CONFIGURE_DEPENDS` 保留：改
> tasks.json 後普通 idf.py build 會自動 reconfigure，唔使改 CMakeLists／`--fresh`。
> 全部 default project tasks.json 列齊 7 個 `*_task`（缺條目仍「加入」）；`lvgl_task` 仍要
> NC_DISPLAY。CP-F：render/lvgl 4、trigger 2，pixel 3 條＋schedule -2（唔編入）、watchdog false。
> 詳情 status §7.941。
> **2026-12-24 project 設定盤點（CDC 統一）**：14 個 default project 逐個對 capability。
> S3 9 塊全部改 USB OTG FS CDC（N16R8／SuperMini usj-fs→otg-fs、console none；
> FireBeetle2 用 USB.list[1] otg-hs＝usb1／index 1）；有效 CDC 8/14→11/14（C3 冇 OTG、
> P4-ETH 冇 USB PHY、P4-NANO USB 未開）。FireBeetle2／WIFI6-DB wifi.enable 回 0＋清
> NETCORE-TEST 憑證；CP-F pixel task 回 -2（CONFIG_NETCORE_PIXEL=n）；N16R8 刪 hello；
> seed list／CP-F hardware.json／driver 死 USB 段／cID／Mini-Nano msc 清埋。
> **未決**：WiFi／pixel capability 係唔係所有 S3 都開、共用 profile 化、network.json
> canonical 形狀。詳情 status §7.942。
> 註：pixel 有兩層閘——`CONFIG_NETCORE_PIXEL`（＋`CONFIG_NETCORE_CONTENT`）係 Kconfig
> 的 compile-time gate，tasks.json level 只係 task 開關；Kconfig 未開時 task source
> 係空 object，level 4 都唔會登記。兩層都要開先真正有 pixel task。
> **2026-12-24 project.json 簡單開關**：top-level bool `"pixel"` → `CONFIG_NETCORE_PIXEL=y`
> （CONTENT default y）／false → pixel＋content not set；`"wifi"` → `CONFIG_NETCORE_WIFI=y`。
> Builder 寫 `<build>/project_features.defaults` 經 `NC_EXTRA_DEFAULTS` 最後追加；開關同
> sdkconfig 唔一致會自動刪 sdkconfig 重套 defaults。`display` 原本已有。**pixel flag 係
> compile gate**；要真跑仍要 tasks.json level>=0。14 個 project 已加 flag（同原 capability
> 一致，行為不變）。詳情 status §7.943。
> **2026-12-24 USB-CDC OTA**：CP-F cid `0x9830` 由 `fw=7c953a5c-dirty`／`app=01eb1b1e`
> OTA 到 `fw=v0.1.0-22-g621b68f2`／`app=ccc5624c`（image 2,477,952 B、sha256
> `3a81b901…`）；BEGIN 3.1 s、WRITE 44.9 s（53.9 KB/s）、END ok、APPLY reboot；
> reboot 後 port 變 `/dev/cu.usbmodem68EE8F4198301`、`heap=81,783`、display en1
> errors0、wifi compiled1 off_config。詳情 status §7.944。
> **2026-12-24 CP-F USB 磁碟模式**：用家要 USB 手指（MSC）；CP-F `system.json` usb0
> `msc:0→1`（同一 link 仍係 CDC），build 再 OTA → `fw=v0.1.0-26-gbc5e3863-dirty`
> `app=b7f6ce43`；macOS 見 `/Volumes/NC-9830`（host 讀寫 OK）、`storage.mode="usb"`、
> `app_ready=0`、CDC 仍在 `/dev/cu.usbmodem68EE8F4198301`、display src cache fail0、
> UI embed fallback errors0。host 有 FAT 時裝置寫檔要 claim `file_mode=1`→`0`。
> 2026-12-24 晚用家要全部 S3 都有 USB 磁碟：其餘 8 塊 S3 system.json 都 `usb0 msc=1`
> （config 已改；只有 CP-F 連接住所以已 OTA）。詳情 status §7.946／§7.947。
> **2026-12-24 WebMaster 建置 backend＋WSL 修復**：`#env` WSL 自動探測可用
> （Ubuntu WSL2、`/home/user/esp/esp-idf` v6.1.1）。之前 `Wsl/E_ACCESSDENIED`
> 真因＝workspace exe 繼承 Low Mandatory Level（DSH 沙箱）；`.venv\Scripts\python.exe`
> 設 Medium integrity 後正常（唔使 admin／UAC）。亦修 WSL probe stdin、`idf_env`
> 的 `or`／if 優先次序、repo `.idf` 候選、WSL build dir `__wsl`。真 build：
> Windows 原生 97 s＋WSL 111.77 s（Matrix，兩邊 1,084,944 B、rc=0）。
> 詳情 status §7.948–§7.949。
> **2026-12-24 WebMaster Build 即時進度**：固件頁 Build 改 background job
> `POST /api/build/start` → `GET /api/build/job?since=N`（sync `/api/build` 保留給
> API／AI）；進度條由 ninja `[k/n]`（最大 n 為主）出 %、configure 顯示已讀行數／
> elapsed；reload 會自動 reattach running job。經網頁 UI 真 build
> `ESP32-S3-Matrix --fresh`（WSL · Ubuntu）：ok rc=0、128.58 s、1,084,944 B、
> sha256 `476ae4a3…`。詳情 status §7.950。
> **2026-12-24 用家指示：auto 改 WSL 優先**（本機 Windows 裝唔到 ESP-IDF 6.1.1）：
> `_pick_build_backend("auto")` 先揀 `ok` 嘅 `wsl:*` backend，冇可用 WSL 才 fallback
> 本機 `make`；`defaultBackend` 而家係 `wsl:Ubuntu`，UI auto 字樣「WSL 優先，本機後備」。
> 詳情 status §7.951。
> **2026-12-24 WebMaster 中央工具：ports 副本隔離**：build 選項同 build 輸入改用
> 網頁內部自己嗰份 `web_tools/webmaster/catalog/ports/`（224 檔完整副本＋
> `catalog/meta.json` treeHash）；正常 build 傳 `NC_PORTS_ROOT` 指住副本
> （`tools/board.py` 同 `firmware/CMakeLists.txt` 識讀），唔讀主程式 `ports/`。
> 只有 `POST /api/build/catalog/sync {confirm:true}`（UI「⟳ 匯入 ports」）才由主程式
> ports 快照覆蓋副本（唔寫主程式）；`sourceChanged` 係唯讀比較提示。
> 真 build via UI（auto→WSL）：70.64 s、1,084,944 B、rc=0；build log 證實
> SDKCONFIG defaults 來自 catalog。詳情 status §7.953。
> **2026-12-24 WebMaster 中央工具：Project 細節設定**：Build 卡下面新增
> `#projCatalogCard`（`62-catalog.js`）——跟 board/project 顯示 project.json
> （display/pixel/wifi/seed）、可編輯 data/config/*.json＋sdkconfig.defaults、
> 「＋新增 project」（由同板模板 copy 入 web catalog，default:false）。
> APIs `/api/build/catalog/project(+ /save /new /file)` 只寫 web 副本；name 2–64
> 字元、JSON 先 validate、build 進行中寫入→409；主程式 ports 不變。真 UI 測過
> 儲存 project.json 同新增 `WebMaster-Test`（之後已還原）；pytest 454 passed。
> 詳情 status §7.954。
> **2026-12-24 WebMaster 固件頁引導流程（第一版）**：`63-flow.js`＋HTML wrapper，
> Step 0 揀「燒錄」（預設）或「建立固件」；`#flowFlash` 顯示來源卡（`#flashBoard`／
> `#flashProject` → `/api/build/artifacts` 已 build 映像，或自己上傳 .bin）＋
> 方法 tabs（NC4 OTA 預設／Server ESPTOOL／Web Serial）；`#flowBuild` 保留
> buildCard＋projCatalogCard。用 artifact 會同步 `state.fwFile`＋`state.espFile`；
> `65-browser-flash` 用 `state.fwFile || bfPickBin()`。新 API
> `GET /api/build/artifacts?board=&project=`。真 UI 驗證過 mode／method／來源，
> 冇真 flash；pytest 479 passed／2 skipped／2 failed（同一對舊 lvgl assert）。
> 未做：新增版型、更細 config 表單。詳情 status §7.955。
> **2026-12-24 WebMaster 新增版型（建立固件 flow）**：`64-board.js`＋`#newBoardCard`
> （template board → 新名，要 chip 前綴；copy 成個 board folder＋template default
> project 做同名 default project 入 web catalog；board.json 改名、清 aliases）。
> API `POST /api/build/catalog/board/new {template,name,confirm:true}`；寫入限 web 副本。
> 真 UI 新增 `ESP32-S3-WebTest` → 15板/15project/237檔 → UI WSL Build **ok rc0
> 128.8s 1,084,944 B**；途中發現 `firmware/main/CMakeLists.txt` component-context
> fallback 仍用 repo ports，已改讀 NC_PORTS_ROOT（PORT_DIR／NC_PROJECT_DIR／_chips）。
> board.py check 0 errors；之後已刪測試版型+artifact 還原 catalog。pytest 488 passed。
> 詳情 status §7.956。
> **2026-12-24 method tab 綠色 highlight 修復**：`63-flow.js setMethod()` 只 toggle
> `.active`，但綠色係 `.btn.primary`；已改為同時 toggle `.primary`（cache-bust b）。
> 真 browser 驗證 initial/切 ESP／browser／OTA 時只有 active 掣係 rgb(47,224,168)。
> 詳情 status §7.957。
> **2026-12-24 已 build 映像只列 WebMaster build**：映像全部喺 repo `artifacts/`
> （.gitignore，git ls-files artifacts=0，永不 commit）；`_finalize_build` 成功寫 sidecar
> `origin=webmaster`＋webmaster{actor,board,project,backend,tests,fresh}；
> `_list_build_artifacts` 只收呢個 marker → CLI `make.py build` 唔列，舊冇 marker 唔列。
> UI label/hint 改（63-flow v=20261224c）；真 UI 重新 build 65.4s ok 後清單 1 item。
> 詳情 status §7.958。
> **2026-12-24 再隔離：WebMaster 自己 build 映像庫**：唔再改主程式 sidecar 的
> origin marker（已移除及清走）；改為 `NC_ARTIFACTS_DIR=<repo>/web_tools/webmaster/builds`
> ＋`NC_BUILD_ROOT=<...>/builds/build`（`tools/ncbuild/env.py` env override）。WebMaster
> build 全部寫 `web_tools/webmaster/builds/`（.gitignore 第 56 行）；主程式 artifacts/
> 不變；`_list_build_artifacts` 只掃 builds/（CLI build 唔列）。真 UI Build rc0 116.1s
> → artifact web_tools/webmaster/builds/ESP32-S3-Matrix.bin；pytest 491 passed。
> 詳情 status §7.959。
> **2026-12-24 API 全流程審核**：`/api/ai` 43→49 entries（加 `/api/ports`／
> `/api/connect`／disconnect／port state／release／reclaim），artifact 例子改
> `web_tools/webmaster/builds/...`；加 `guided_flow` mapping（flash sources／ota／
> esptool／web_serial、build info/start/poll/catalog/project/board new）；
> `/api/build/info` 加 `webBuildsDir`。API-only 實測：POST /api/build/start →
> 202 job b-1798098010586 → poll ok rc0 99.8s、artifact web builds → list 2 items。
> UI-only：Step0／method tab／browser Web Serial。pytest 492 passed。詳情 §7.960。
> **2026-12-24 環境頁 server 控制**：`#env` 加 `#serverCtlCard`（`#btnServerRestart`／
> `#btnServerStop`）；API `POST /api/server/restart`／`/api/server/stop {confirm:true}`；
> `run.py` 用 uvicorn.Server 存 app.state.uvicorn_server，endpoint 0.35s 後 set
> should_exit；`server_ctl.py` detached helper 等舊 PID／port 再開 run.py --no-open；
> guard build／installer running→409；90-env v=d。真 UI 試過重啟（PID 6008→13924）
> 自動 reload、停止（listener 消失）再手動 run.py（PID 20452）回 `#env`；pytest 499 passed。
> 詳情 status §7.961。
> **2026-12-28 WebMaster 續整理**：catalog 重新同步主程式（14 project×11 task，含 player
> tasks；`sourceChanged=false`）；`#flash` 顯示 project.json 的 LVGL(TFT)／WiFi／pixel
> 開關（唯讀 chip；改 flag 去建立固件 0b 再 Build）；新增結構化 tasks／WiFi／GPIO
> 表單（`62-config.js`＋`project_config.py` server validation，成功回 warnings；raw 儲存
> 都會提示）；Build 成功 dispatch `espwm:build-done` → 自動切燒錄、預選並載入新映像。
> 真 UI Build Matrix ok 78.09 s／1,087,264 B；pytest 551 passed／2 skipped／2 failed
> （同一對舊 lvgl_studio assertion）＋6 errors（tmp_path ACL 環境）。詳情 status §7.991。
> **2026-12-28 WebMaster+firmware project flags 分拆**：`project.json` 舊單一 `display`
> 拆成 `tft`／`lvgl`／`player` 三個 flags（lvgl／player 要 tft；舊 display 仍兼容
> map 做 tft=lvgl）；新播放器入 `player`（TFT＋player 可以唔要 LVGL）。`NC_TFT`／
> `NC_LVGL`／`NC_PLAYER` CMake options；display page ring＋亮度由 lvgl_task 搬入
> `sw/tft`，render／player 唔再 require lvgl_task。14 個 default project.json 已 migrate。
> 真 build：CP-F（tft+lvgl+player）ok 366 s／2,576,528 B；Matrix（off）ok 129 s／
> 1,085,440 B；temp CP-F-NoLvgl（tft+player、lvgl=false）ok 94 s／1,660,864 B。
> pytest 575 passed／2 skipped／2 failed（同一對舊 lvgl_studio）；host 48/49（media_test
> 既有 nc_media.c warning）。詳情 status §7.992。
> **2026-12-29 WebMaster 固件建立頁 UI 重整**：`#flowBuild` 改三步驟（Step 1 版型／
> Project → Step 2 Project 設定 → Step 3 Build 與結果）；「新增版型」／「新增 project」
> 由原本堆喺卡片入面的表單，改為 Step 1 管理列的兩個展開面板（`btnToggleNewBoard`／
> `btnToggleNewProject`，預設收起，`aria-expanded`＋`toggleManage()`）；Project 設定
> 改三分頁（功能開關／結構化設定／原始檔案，`projTabs`、`setProjTab()`、支援左右鍵）。
> 保留全部舊 id／API／Build 行為；新增前端測試。詳情 status §7.993。
> **2026-12-29 WebMaster seed 欄位移除（自動推導）**：`seed` 只係 manifest，實際
> build 用 `data/config/*.json`；UI 功能開關分頁唔再顯示 `#projSeed` 輸入（只留
> `#projSeedAutoHint` 唯讀提示）。`web_catalog.project_seed_names()` 由實際 config
> 檔案推導 seed，GET／save／新 project／新版型自動寫回；save API 唔再收 `seed`
> patch（400）。flags 不變。詳情 status §7.994。
> **2026-12-29 WebMaster：Step 2 與新增 project 分工**：功能開關只留 Step 2
> （所選 project 的 flags；儲存只改該 project 的 WebMaster 副本）；「＋ 新增 project」
> 表單移除重複 flag checkbox，只做名稱＋模板複製（模板預設目前 project），建立後
> 自動揀新 project、收合面板、切 Step 2「功能開關」。API `/project/new` 仍接受
> optional `fields`（工具兼容），UI 唔再送。詳情 status §7.995。
> **2026-12-29 WebMaster flag→tasks 聯動**：儲存 Step 2 flags 時自動更新
> `data/config/tasks.json` level——pixel→pixel_*、lvgl→lvgl_task、player→player_*、
> render_task→tft OR pixel；關 flag→-2，開 flag（原本 -2）→4，原本 -1／>=0 保留；
> affinity／prio／watchdog 不動；tasks.json 缺失／壞不改；只在 flag 改變時觸發。
> save API 回 `taskSync[]`；UI hint 顯示聯動結果並通知結構化分頁 reload。詳情 status §7.996。
> **2026-12-29 WebMaster OTA 中斷自動清理／APPLY 自動重連／完整更新掣**：
> OTA BEGIN 前查 0x221A STATE，殘留 writing／verified session 自動送 0x2205
> OTA_ABORT 清走；BEGIN 回 partition conflict 會清一次再試。APPLY 後 server
> 即刻放低 link，UI 用最後成功 port 自動 `/api/connect` + STATUS_GET 確認才重連；
> `state.lastPort` 防止 port 暫時消失時選單跳去 debug-console。`#flashOtaPanel`
> 加「完整更新」掣：`POST /api/flash/full?path=<WebMaster build .bin>` 用同一
> build folder 的 `flash_args`，一次過 esptool 寫 bootloader＋分割表＋
> ota_data_initial＋app（要 download mode／ROM port；未在真機 ROM 模式實燒）。
> 真板 CP-F 已驗證自動 ABORT、OTA APPLY 後自動重連；詳情 status §7.997。
> **2026-12-29 CP-F 黑屏**：catalog CP-F `system.json` `usb0 msc=1` 會在開機
> 交 FAT 給 host，LVGL UI 未載完 → `ui.spec=0` 黑屏；catalog 改 `msc=0` 後
> OTA／reboot 係 mode=app、`ui.spec=1 src=fat page=home`。五個 flags 全部
> true；`pixel_*` tasks 仍 -1（試 level 4 會再次黑屏，待處理）；詳情 §7.998。
> **2026-12-29 CP-F 黑屏真因（§7.999）**：CP-F `driver.json` 冇 LED 宣告；
> `pixel=true` 時 render 用 Kconfig 預設 i80+mock lanes，pixel I80 lane 搶
> TFT SPI data GPIO14 → 有背光但全黑。最終唔用假 LED 宣告：`render_task`
> `plan_lanes()` 在 driver 冇 LED 宣告且 hardware 冇 enabled I80 時只留 mock lane；
> `i80_src()` 用 hardware 腳位／冇 enabled I80 就停用（legacy 才 Kconfig fallback）。
> `NETCORE_PIXEL_I80` Kconfig 預設改 `n`（只有明示要 I80 的板才開）；CP-F clean
> build sdkconfig 已冇 I80／PINS，關 I80 的 timing 編譯依賴亦已修好。配合
> `msc=0`，pixel=true／五個 flags true 有正常 UI；pixel_* tasks 仍 -1。
>
> **2026-12-22 現況快照**（詳細數字見 status 最後一頁 §7.9xx）
> - 板上（ESP32-S3-Matrix）：**release 映像** `fw=398b34b4-dirty`／`app=2307712f`、idf v6.1.1；
>   mode **`dvd8`**（NCE `dvd_effects`，brightness=85、8×8、ncm bad0）；`/pixel`＝`example/matrix-dvd8/pixel/`。
> - **NCE／NCM／WAMR 已入 release**（2026-12-22）：`ncm_boot` 搬入 `components/sys/ncm_boot/`；
>   plugin／ncm 一律加入；`NC_ENABLE_TESTS` 只再控制**由 `test_*` component 提供**嘅測試
>   指令＋lab components（production component 內嘅 0xF0xx 唔受佢控制，見鐵律 11）。
> - **`tasks.json` 係 task 唯一 build 開關**：所有 default project 列齊 7 個 task；build 讀 project
>   `tasks.json`——`level:-2` → 該 task component 唔 build（`status tasks` 見唔到）；runtime `-1` → 關閉、
>   `-2` → 都當負數（唔跑）。
> - Matrix default project 而家 build 到 pixel＋NCE（`CONFIG_NETCORE_CONTENT` default y；hardware 加返
>   stack/PSRAM 設定、`system.json` msc 0）。新 image：release 1,054,032 B／tests 1,081,712 B。
> - 大掃除：`ports/project` 14 default；`modules/lab` 一次性 lab 已刪；`status` 分頁；`example` 完整範例。
> 細節 §7.916–§7.924；方向 §0.7。
> - **v0.1.0 預設全部 project 單 decoder（decode0）**；`decode1` 只保留 code／opt-in。
>   若自行開啟 `decode1`，部分 handler 共用 function-static 的 known limitation 見
>   `docs/03_notes/dual-decoder-reentrancy.md`。

---

## 0. 30 秒摘要

- **專案**：ESP32-P4（另有 ESP32-S3 port）上的 **NC4 通訊核心**：多條 transport →
  分核解碼 → 指令執行；外加 **pixel 效果 → 抖動＋配對 → 編碼 → 推送 → I80／SPI／RMT／PARLIO 送燈** 管線。
- **語言／工具**：C17、ESP-IDF（macOS／Windows `.idf`／WSL **全部 v6.1.1**；見 §0.5，
  **三個環境版本要統一**）、FreeRTOS、`python3 make.py`、host 測試（唔需要板）。
- **兩個世界**：
  1. **NC4／緩衝／任務／網絡**：協議、通道、分核、`nc_buf`。
  2. **Pixel**：12-bit 效果 → 抖動／配對 → 8-bit 環 → I80／SPI 後端。
- **板子差異**在 `ports/hardware/`，**跑咩**在 `ports/project/`，**runtime 設定**在
  裝置 FAT 的 `/data/config/*.json`。**冇中央 `ports/presets/`**（2026-12-17 移除；用 project 自己 config 做 template，見 §7.790）。
- **快取系統（統一 cache key 字典）**：`/data/cache` 派生快取（唯一例外：`store.ncst` 係權威 DB）；
  payload 全部 ID-addressed `.ncst`；`keys.ncst`（NCDICT v1）做 `(kind,id)` 字典（fixed 9＋
  dynamic `MODE`／`LAYOUT`）；`sys/cache`（`nc_cache` NCRED 檔層＋`nc_cache_tbl` registry／diagnostics，唔係 cache owner＋`nc_cache_dict` `keys.ncst` 字典）＋7 slot；
  layout `layout_<mode_id:04x>.ncst`（NCLAYOUT ver 5）＋FAT LRU／cleanup；manifest CRC／reconcile＋
  自動入索引（`keys.ncst` 除外）。**權威文件：[`docs/03_notes/cache-files.md`](docs/03_notes/cache-files.md)
  ＋[`docs/03_notes/cache-dictionary.md`](docs/03_notes/cache-dictionary.md)**；舊 final v2 設計
  [`docs/00_pm/px-cache-plan.md`](docs/00_pm/px-cache-plan.md)（歷史）；更舊 plan 在
  [`docs/04_evolution/cache-plan-history.md`](docs/04_evolution/cache-plan-history.md)。
- **TFT／顯示**：型號＝**descriptor JSON**——firmware 唔打包驅動；來源 `/data/tft/<ID>.json`；boot
  由 `tft_cache.c` 打包 `/data/cache/tft.ncst`（NCTFT；多 profile）；**loader 只讀 cache**
  （`TFT.profile`＝檔名、JSON 冇 `id`、`src` 一律 `cache`）；有 cache 後刪來源照 boot；來源改→
  rebuild；來源同 cache 都冇＝明示 `panel <ID> 唔存在`；repo 型號庫 `ports/TFT/`（9 個 controller）；
  出廠預置＝project `data/tft/`（每次開機缺檔補回 seed 去 FAT；已有檔唔覆蓋）；切換／微調＝
  `tools/panel_use.py` 或複製改檔名；型號 class 層已移除；冇 embed／fallback／`_panels`／
  `_panel_lib`／`panel_pack`／labs。**ST7789 cache 流程／seed／`panel_use` 真機驗證 PASS（§7.789）**；其餘 8 個／QSPI 未上板。
- **UI 設計（2026-12-17 工具／firmware 分家）**：`firmware/components/ui/lvgl/`＝firmware 正式版本 snapshot（build 唯一來源；
  冇 targets／variants）；`web_tools/ui_design/`＝WebMaster 工具工作區（targets／variants／工具 pages；獨立、
  唔自動入 build）。喺工具揀 `targets/<name>/fw/*.json` → 抄去 `firmware/components/ui/lvgl/pages/`（＋project pages）→
  `ui_spec.py check` → build；`tools/ui_*` 預設讀 `firmware/components/ui/lvgl/`（工具工作區用 `--ui-dir web_tools/ui_design`）。
  `fonts`：三顆 `.bin`（zh 16／zh_s 12／icon 16）FAT 有就用、1 s 熱載入；`ui_spec.py check`
  用 LVGL 9.6 cmap lookup 擋遮蔽＋掃 runtime C 中文字串，要求 zh／zh_s 兩顆都覆蓋。
  動態文字（mode 名、頁面 title／desc）由 mode catalog／page meta 提供；`ui_registry.ncst`
  係可重建 cache，唔係字型註冊表。
  `firmware/components/ui/lvgl/` **只係 design data snapshot**（唔係 IDF component；冇 CMakeLists）；UI runtime／task 仍
  由 `firmware/components/tasks/lvgl_task/` 一手處理；**冇 `components/sw/lvgl`**。見 §7.791／§7.792。
- **平時更新 firmware 用 USB NC4 OTA**（`tools/ota.py`），**唔使** download mode／
  唔使叫用家按 BOOT。詳見 §8。

---

## 0.5 快速開始：環境、更新、測試

### 環境（三個地方；**版本一定要統一**）

| 環境 | 用途 | ESP-IDF | IDF 路徑 | 工具鏈 |
|---|---|---|---|---|
| macOS（Apple Silicon） | 主要開發／量測 | **v6.1.1** | `~/esp/esp-idf` | `~/.espressif` |
| Windows | 這台機的 repo `.idf/` | **v6.1.1** | `<repo>/.idf/esp-idf` | `<repo>/.idf/tools`（Windows exe） |
| WSL Ubuntu 24.04（20 核） | 跑 host test／build | **v6.1.1** | `/home/user/esp/esp-idf` | `~/.espressif`（Linux） |

- Python 3.10+（本機 3.14）；建置入口 `python3 make.py`（**不要**直接跑 `idf.py`）。
- 板子：ESP32-S3（4 MB flash／2 MB PSRAM；USB CDC）；另有 P4／C3 port。
- ⚠ **三個地方版本唔同 = 兩個唔同的 image**（統一前實測同一份 code：Matrix 差 9,584 B、
  P4-ETH 差 24,688 B）。2026-11-25 起三個環境都係 **v6.1.1**；記錄仍然要寫
  `idf=` 同**邊個環境**（見 §0.5「版本一致性」與鐵律 12）。

### Windows 主機：先確認 PATH 上的 `bash` 係邊個

`make.py`／`doctor`／host test 全部用 `bash -c` 跑，而且會傳 **Windows 絕對路徑**
（`cd "<repo>\firmware"`、`-B "<repo>\artifacts\build\…"`）。所以：

| PATH 上的 bash | 會發生咩 | 點做 |
|---|---|---|
| **Git Bash**（MSYS） | bash 讀唔到 `C:\…`（會當成檔名）→ build 前置就失敗；`doctor` 的 board check 會**誤報 FAIL**（顯示「0 個錯誤」）、pyserial 也讀不到 | 改用 WSL：見下一行 |
| **WSL 的 bash**（`C:\Windows\system32\bash.exe`） | Windows 側下指令傳 `C:\` 進去一樣失敗 | 建置／host test **在 WSL 內跑**：<br>`bash -lc 'cd /mnt/c/<repo> && IDF_PATH=/home/user/esp/esp-idf python3 make.py build …'`<br>OTA／NC4／board 用 Windows 側 `python3 tools/…` ＋ `COM*` |

- 2026-11-26 實測：這台 Windows 機是後者（repo `.idf/esp-idf` 也是 v6.1.1，但 Windows 側
  `make.py` 的 bash 指令帶 `C:\` 一律失敗）。建置記錄一樣要寫 `idf=v6.1.1 (WSL)`。
  **2026-12-24 起**：`make.py build`／`doctor` 已改 direct subprocess（`ncbuild/env.py`
  `idf_run()`／`idf_capture()`），Windows 原生用 IDF 自己的 Python＋bundled 工具鏈，
  唔經 bash；上面 bash 問題只再影響 host test／舊 script。WebMaster 亦會自動探 WSL。
- 判斷方法：`bash -c 'uname -a'`（見到 `microsoft-standard-WSL2` 就是 WSL）＋
  `(Get-Command bash).Source`。
- **版本要小心 `-dirty`**：Windows 的 git 通常 `core.autocrlf=true`（checkout 成 CRLF）；
  WSL 的 git 預設冇設，會把整棵樹當成「改過」→ WSL 內 build 的 `PROJECT_VER` 永遠帶
  `-dirty`（2026-11-26 實際撞到：乾淨樹出 `fw=61293b7-dirty`）。
  修法：在 repo 內 `git config core.autocrlf true`（Windows／WSL 共用同一份 `.git/config`），
  之後 `git describe --dirty` 在兩邊一致。
- 這台機的實際值記在 `.testenv/machine.json` 的 `notes`（`tenv set notes …`），
  不進 git。


**升級／重裝 IDF（2026-11-27 macOS 實做過 v6.0.3 → v6.1.1）**：

```bash
git -C ~/esp/esp-idf fetch --tags
git -C ~/esp/esp-idf checkout v6.1.1
git -C ~/esp/esp-idf submodule update --init --recursive   # ★ 一定要
cd ~/esp/esp-idf && ./install.sh esp32s3 esp32p4 esp32c3
```

- **`checkout` tag 唔會更新 submodule**（lib_esp32／nimble／openthread…11 個）→
  `idf.py --version` 會變成 **`v6.1.1-dirty`**、lib 版本同 tag 對唔上。跑完
  `submodule update` 就乾淨。
- 換 IDF 版本之後，舊 build dir 的 sdkconfig 一律當失效 → 建置加 `--fresh`。
- 實測版本差（2026-11-27，同一份 code、`--fresh`）：`SuperMini-LED-Textkit`
  **702.6 KB → 729.0 KB（+27,008 B）**。所以跨版本 build size 唔可以當「有冇改到 code」用。

```bash
python3 make.py doctor          # IDF／esptool／板子／磁碟
python3 make.py ports           # /dev/cu.usbmodem*
python3 make.py projects        # 板 × project
```

> `make.py doctor` 如果話找不到 `.idf/esp-idf`，係因為它預設看 repo 內的路徑；
> 用 `IDF_PATH=$HOME/esp/esp-idf` 或在 `make_config.json` 設 `idf.path`。

### 更新 firmware（USB NC4 OTA；唔使 BOOT）

```bash
# 1) 建置（default project；舊 LED-Textkit project 已刪，pixel／NCE 見 §7／§0.7）
IDF_PATH=$HOME/esp/esp-idf python3 make.py build ESP32-S3-Matrix

# 2) OTA 推上板（image 在 artifacts/<board>__<project>.bin）
python3 tools/ota.py --port /dev/cu.usbmodemXXXX \
    artifacts/<board>__<project>.bin

# 3) 驗證
python3 tools/nc4.py --port /dev/cu.usbmodemXXXX status sys
python3 tools/nc4.py --port /dev/cu.usbmodemXXXX status tasks
```

- 預期：`BEGIN` 2–4 s（同步抹分區）→ `WRITE` 約 150 KB/s → `END` 驗 SHA →
  `APPLY` 重啟；`status sys` 的 `app` hash 會變、`rst=3`。
- **速度睇 transport（唔再係「macOS 慢」）**：CDC（TinyUSB）映像 ~158 KB/s；
  **USJ（USB-Serial-JTAG）PULL** 上限 ≈64 KB/s（64 B／1 ms），2026-11-30 修完
  decode-loop poll bug 後實測 **51–55 KB/s**（709,824 B／12.7–13.6 s，status §7.473）。
  以前 macOS 側量到 ~6.4 KB/s（64 B／10 ms）已追到係 **firmware** `last_data_us`
  變數 lifetime（每輪重設）令 1 ms 快速輪詢失效，唔係主機排程——舊講法已撤回。
  量測記錄要寫 `port=`、`transport=`（cdc／usj）。
- OTA 失敗先 `tools/ota.py --port <PORT> --abort`，再重推。
- ⚠ **OTA＝factory reset**（2026-12-10 用家定案）：`fw_hash` 一變，下次開機就抹 `/data`
  再 seed——config／pixel 資產／cache／WiFi 憑證全部清。要保留資料就唔好換映像。
- **唔好**因為 `esptool` 連不上就叫用家按 BOOT；見 §1 鐵律 1。

### 做測試

```bash
# 主機測試（唔需要板；49 支，全部 -Werror）
bash tools/hosttest/run_all.sh

# 上板 smoke
python3 tools/nc4.py --port <PORT> status sys
python3 tools/nc4.py --port <PORT> status tasks
python3 tools/nc4.py --port <PORT> status mem

# render 統計（要 tests 映像；NC_ENABLE_TESTS）
python3 tools/nc4.py --port <PORT> raw 0xF061 00

# EffectPerf／量測（舊 EffectPerf project 已喺大掃除刪；tools 仍在，要自建 project 先 build 到）
# 舊指令： python3 modules/lab/i80_pack_lab/run_ab.py --port <PORT> --px 9600 --variant 17 --reps 8
#          python3 tools/effect_bench.py --port <PORT>
```

- **NCE 流程（用家 2026-12-22 釐清）**：`python3 tools/ncm_build.py dvd_effects` 只 build 個 `.nce`
  （`modules/out/`）——**唔使 rebuild 映像／OTA**；上載 `.nce`＋mode JSON＋registry → **reboot**。
  NCE runtime 已入 release（2026-12-22；§0.7）。

- Show 映像要 `pixel_effect_task`／`pixel_paint_task`／`pixel_encode_task`／`render`
  全部 `level=4`、`started=1`、`running=1`；否則 `fs_format` 重 seed。
- 量測要記錄：同一塊板、同一映像、reps、min/median、`bus_ok`／checksum。
- 冇板就明講「未上板」，唔好把 host 數字外推。

### 版本一致性（每次測試都要對）

- **只有一個韌體版本來源**：`PROJECT_VER`（build 時 `git describe --tags --always --dirty`）。
  以下三者必須一樣：
  1. `status sys` 的 `fw`
  2. OTA `0x2207` 回的 version
  3. image app descriptor 的 version（`tools/ota.py` 的 `version:` 行）
- `make.py` 每次 build 都明確傳 `-DPROJECT_VER=...`，所以 build dir cache 不會
  沿用舊版本（今次真係撞過：同一份 code，EffectPerf 係 `197e1e0`、release 係
  `197e1e0-dirty`）。
- `tools/ota.py` 預設讀 image 的 app descriptor；要例外覆寫用 `--fw-ver`。
- 每次測試記錄：image path＋sha256、`fw`、`app`、`idf`、板 MAC；
  A/B 一定要同一 image、同一板。
- **IDF 版本以 `idf.py --version` 為準，而且三個環境要統一**（用家 2026-11-25 明確要求）：
  - 現時：macOS `~/esp/esp-idf`、Windows `.idf/`、WSL **全部 v6.1.1**（2026-11-25 實測
    `git -C ~/esp/esp-idf describe --tags`；見 §0.5 環境表）——**已統一**。
  - 唔同版 = 同一份 code 出兩個 image（實測 Matrix 差 9,584 B、P4-ETH 差 24,688 B），
    **數字唔可以互相對比**。
  - 升級／降級要**一次過升齊**；未升齊之前，每次記錄都要寫 `idf=` 同喺邊個環境跑。
    記錄格式：`idf=v6.1.1 (WSL)`。
  - `v6.1.0` 這個 tag **不存在**（只有 `v6.1`／`v6.1.1`）；以 `git describe --tags` 為準。

### 0.6 測試環境：每台機唔同（開工第一件事）

同一個 repo 會喺 macOS／Windows／WSL 之間走，三邊的 IDF、有冇板、板上 image／task 都
唔同。**唔可以靠記憶或上一節的版本表當成「現在」**；先跑：

```bash
python3 tools/tenv.py brief        # 一頁：IDF／板／image＋邊條 lane 跑得
python3 tools/tenv.py plan -v      # 每條 lane 的前置、指令、閘門
```

- 三層：`tools/testenv/policy.json`（團隊政策，進 git）／`.testenv/`（這台機的
  `machine.json`＋`last-probe.json`，**唔進 git**）／每次 probe（IDF、serial、
  `status cmds`、`status tasks`、`status ncm`）。
- `runnable` 才照 `command` 跑；`blocked`／`unknown` **唔等於測過**，唔可以寫「應該得」。
- 回報任何數字前貼 `python3 tools/tenv.py stamp`（`env=`／`idf=`／`board=`／`cid=`／
  `fw=`／`app=`／`img=`）。跨 IDF 版本數字唔可以互相對比（鐵律 12）。
- 第一次在這台機：`python3 tools/tenv.py init --label "…"`；接板後
  `python3 tools/tenv.py bind <board> [--project …]`。主機型機器（WSL／CI）：
  `python3 tools/tenv.py set absent-ok true`。
- 完整協議（狀態語義、lane 表、`machine.json` schema、故障排查）：
  [`docs/02_guides/test-environment.md`](docs/02_guides/test-environment.md)。

---

## 0.7 第一個版本方向（2026-12-22 用家定案；**已實作**）

> 用家原話重點：pixel 係最主要核心功能、所有固件都應該有；NCE 通過咗測試就應該畀人用，
> 唔應該永久綁 `--tests`；build 跟 `tasks.json` 直接管理（**全部 task 都列出**）；歷史用 status
> 就夠，唔好另開重複文件。

| 題目 | 定案 | 實作（2026-12-22） |
|---|---|---|
| Pixel pipeline | 核心功能；所有（支援 pixel 嘅）固件都有；唔用就 level=-2（唔編入） | `CONFIG_NETCORE_CONTENT` 改 **default y**；Matrix hardware 補 `CONFIG_ESP_MAIN_TASK_STACK_SIZE=8192`／`CONFIG_NETCORE_PIXEL_PACK_PSRAM=y`、`system.json` msc 0 → **default `ESP32-S3-Matrix` project 直接 build 到 pixel**。`CONFIG_NETCORE_PIXEL` 仍逐板 hardware（5 個 S3 板；CP-F／SuperMini／N16R8 等未開 pixel） |
| task 開關 | **所有 default project 嘅 tasks.json 列齊 7 個 task**（render_task／pixel_encode_task／pixel_paint_task／pixel_effect_task／lvgl_task／trigger_task／schedule_task）；`level:-2` = project build 時唔加入；`level:-1` = build 時加入但 runtime 唔啟動；≥0 = build＋跑（再要 affinity 非 [0,0]） | **已實作**：`firmware/CMakeLists.txt` 讀 project tasks.json → `NC_TASK_OFF`（只認 `-2`）；task components、main PRIV_REQUIRES、main.c 嘅 schedule/render include/call 都按 `NC_TASK_OFF` 條件化。合法 level -2..7；`65535` 唔係 magic（invalid → 當冇寫）；`-2` 只係 project build gate，firmware runtime 當負數（唔跑）。已編譯而 runtime level=-1 仍會喺 status 見到（只係唔跑） |
| NCE | 唔應限 `--tests`；release 都要用到 `.nce`；NCM／WAMR 係系統基礎能力 | **已實作**：`sw/plugin`＋`sys/ncm` 一律加入；`modules/lab/components/test_ncm_action/` → **`firmware/components/sys/ncm_boot/`**（production、IDF 自動掃到）；S3 一律讀 WAMR defaults／補丁；刪 `EXCLUDE_COMPONENTS ncm`。**release 實測 `.nce` 正常**（見下） |
| `--tests` | 只係測試／量測 bundle，唔關 NCE 事 | 現在只加：`modules/lab/components`、`test_*` 指令、`test_action` 等。**新 Matrix 對照**：release **1,054,032 B** → tests **1,081,712 B**（**+27,680 B ≈ +27 KB**）。NCE 入 release 嘅成本：舊 release 950,416 B → 新 release 1,054,032 B（**+103,616 B ≈ +101 KB／+10.9%**，主要 WAMR） |
| 歷史 | 用返 status 分頁＋git，唔另開 | 已刪 AGENTS 舊歷史；睇 `docs/00_pm/status` |
| 大掃除 | ports/project 只留 default；一次性 lab 唔留 | 已做（§7.916／§7.918） |

**真機驗證（2026-12-22 晚，default `ESP32-S3-Matrix` project build）**：
- tests `fw=398b34b4-dirty`／app `ddcbe5c2`（1,081,712 B）；release 同 fw／app `2307712f`（1,054,032 B）。
- release `0x1005`：`render_task`／`pixel_encode_task`／`pixel_paint_task`／`pixel_effect_task` started=1、
  **冇 `lvgl_task`／`schedule_task`**（tasks.json level=-2 過濾走）；`ncm` 已登記。
- 上載 `example/matrix-dvd8/pixel/`（12 檔）→ reboot → `mode=dvd8`、1 粒非黑、85 scaled palette；
  `status ncm` live `dvd_effects`、backend wamr、**bad0 strikes0**、`nce.pub` 增長、`0xF079` jobs1 skipped0。
- 備份（唔入 git）：`artifacts/backup/matrix_tests_new_398b34b4_20261222.bin`（sha `6c8f3c16…`）、
  `matrix_release_new_398b34b4_20261222.bin`（sha `70fc5d82…`）；舊 `matrix_tests_4308f150_20261222.bin`、
  `matrix_release_ab592876_20261222.bin` 仍留。

**仲未做（唔係第一批阻塞）**：`CONFIG_NETCORE_PIXEL` 未開到全部板（CP-F／SuperMini／N16R8 等）；
AOT 未定 → 仍然唔包；`schedule_task` 而家喺所有 default 都 level=-2（唔編入；要用就改 level＋rebuild）。

---

## 1. 使用者反覆提醒的鐵律（先讀這一節）

> 以下係用家最常要提醒 AI 的幾件事。**違反任何一條，就算功能「做到」都算做錯。**

### 鐵律 1：更新 firmware 用 USB NC4 OTA，唔好叫用家按 BOOT

**正常情況**（99%）：

```bash
# 1) 建置（會自動出 artifacts/<board>__<project>.bin）
IDF_PATH=$HOME/esp/esp-idf python3 make.py build <board> --project <project>

# 2) 用 NC4 OTA 推上板（唔使 download mode、唔使拆線）
python3 tools/ota.py --port /dev/cu.usbmodemXXXX \
    artifacts/<board>__<project>.bin
```

- OTA 走 **NC4 0x22xx**：`BEGIN`（同步抹目標分區）→ `WRITE`（4 KB chunk）→
  `END`（驗 SHA-256）→ `APPLY`（寫 boot 旗標＋重啟）。
- 實測速度：**Windows 側 150–174 KB/s**（663 KB 的 `BEGIN` 約 2.9 s、`WRITE` 約 4.3 s）；
  **macOS 側 ~6.4 KB/s**（729 KB 要 ~110 s，`--window` 冇用；見 status §7.290）。
  `BEGIN` 等幾秒係正常，唔係死機。
- 推完之後 port 可能短暫消失再出現；用 `status sys` 確認 `app` hash 變了、
  `rst=3`（software reset）係正常。
- 中斷／超時：先 `python3 tools/ota.py --port <PORT> --abort` 清 session，
  再推。否則下一次 `BEGIN` 會回 `err_begin_partition_conflict`。
- 只想驗證唔切換：加 `--no-apply`。

**為什麼唔用 esptool／`make.py flash` 做日常更新**：

- S3 的 app 跑 **TinyUSB composite（MSC+CDC）**，唔會實作 Espressif download mode
  的 reset 序列。`esptool` 會回 `No serial data received`——**呢個係預期，唔係壞板**。
- 只有以下情況才需要 download mode：
  - 換 bootloader／分割表／flash 大小；
  - OTA 推咗壞 image，板卡在 boot loop；
  - 第一次由完全空白／Arduino 韌體轉過來。
- 入 download mode 的方法（今次實測有效）：
  1. **拔 USB**；
  2. **按住 BOOT（IO0）**；
  3. **插回 USB**，保持按住 2–3 秒；
  4. 放開 BOOT。ROM 會用另一個 USB 介面（今次係 `/dev/cu.usbmodem111401`），
     `esptool`／`make.py flash` 就連得到。
- 之後：
  ```bash
  IDF_PATH=$HOME/esp/esp-idf python3 make.py flash <board> --project <project> \
      --port /dev/cu.usbmodemXXXX --full
  ```
  `--full` 會寫 bootloader＋分割表＋app；只換 app 可用 `app-flash`（`make.py flash`
  預設），但**分割表唔同就一定要 `--full`**。
- 文獻有寫 CDC 收字串 `DFU` 可以入 download mode；**今次未驗證**，唔好當主要方法。
  最可靠仍然係 BOOT＋插電。

> **AI 行為要求**：唔好一遇到 `No serial data received` 就叫用家按 BOOT。
> 先問「有冇 NC4 port？可唔可以 OTA？」；只有 OTA 都做唔到才要求 recovery。

### 鐵律 2：改完一定要跑全套 host 測試

```bash
bash tools/hosttest/run_all.sh
```

- 49 支測試（權威清單＝`run_all.sh` 的 `TESTS`；2026-12-23 加 `uiWatch_test`），全部 `-Wall -Wextra -Werror`。
- 每次跑之前會 `rm -rf <test>/build`，所以 header 改動唔會被舊 binary 遮住。
- **唔好只跑你改的那一支**；共用 header／codec／config 的影響經常在別處爆。
- 測試失敗先修，唔好「先 commit 再算」。

### 鐵律 3：要真機數字，唔要估算

- 用家講過好多次：「唔好講估算，直接用 USB（OTA＋nc4）驗證」。
- 量測工具：
  - `tools/nc4.py raw <cmd> <payload>`（任何 0xF0xx）
  - `tools/nc4.py status ...`（sys／tasks／mem／storage）
  - `tools/layout_bench.py`（0xF077）／`tools/effect_bench.py`（0xF065）——要一個 build 咗
    `effect_bench` 嘅 project（舊 EffectPerf 已刪，要自建 project 名含 EffectPerf）
- 冇板／冇某個配置就**明講未量**，唔好把 host x86 數字外推成 S3 數字。
- 每次量測記錄：同一塊板、同一映像、reps、min/median、`bus_ok`／checksum 之類的
  正確性閘門。

### 鐵律 4：Pixel 管線零拷貝、唔清畫布、唔補黑

- 配對層直接寫「硬件即將讀取的環槽」：
  `nc_px_ring_begin()` → `nc_px_layout_apply*()` → `nc_px_ring_commit()`。
- **冇 canvas、冇 memset、冇「畫完再複製」**。開機只寫黑一次（初始化）。
- 用户寫什麼就顯示什麼；唔好加「自動黑畫面」「自動補黑」「每幀清畫布」。
- 搜尋 `memset(s_content.canvas` 應該係 0 筆。
- 呢個係定案，唔係 optimisation 建議；改動前先讀
  [`docs/00_pm/pixel-tiers-plan.md`](docs/00_pm/pixel-tiers-plan.md) 的「已定案」。

### 鐵律 5：文件要同步，`status.md` 已分頁（每頁 100 個 §）

- 完成一個 Task：勾計劃的 `- [x]`，並在 `docs/00_pm/status.md` 所指嘅**最後一頁**
  （`docs/00_pm/status/page-NN.md`，現 page-10）加一節（§7.x）；前面加 `<a id="7-N"></a>`。
  然後跑 `python3 tools/status_pages.py index`（重建索引）＋`check`。
- **`status.md` 已分頁（2026-12-22，§7.917）**：`status.md` 本身係分頁索引（最新節／頁碼表／
  全 § 目錄）；內容頁係 `docs/00_pm/status/page-NN.md`，每頁 100 個 §。
  舊節保留（歷史）；新數字寫新一節。搵舊 §：`python3 tools/status_pages.py find 780`。
- 新設計／量測 → `docs/03_notes/`；協議 → `docs/01_protocol/`；操作 → `docs/02_guides/`。
- 用戶看的文件用**繁體中文／粵語書面**；code comment 也一樣，解釋「為什麼」。

### 鐵律 6：換 project／config 舊了，用 `fs_format` 重新 seed

換 project 後 `/data/config/tasks.json` 可能仍是舊 level（`render`／`pixel_encode_task = -1`），
板子起來但唔點燈。處理：

```bash
python3 tools/nc4_file.py --port <PORT> set '{"System":{"fs_format":1}}' 1
python3 tools/nc4.py --port <PORT> reboot
```

- 會**清空 `/data`** 並重建 FAT，再由 project 的出廠預置重新 seed。
- 只在「換 project／config 壞／要出廠狀態」時用；一般更新 firmware 唔會清 `/data`。
- 之後用 `status tasks` 確認四條 pixel 任務 `level=4`、`started=1`、`running=1`。

### 鐵律 7：用 `make.py`，唔好自己亂跑 `idf.py`

- 建置入口：`python3 make.py build <board> [--project <name>] [--tests] [--fresh]`。
- 每塊板有自己的 build dir／sdkconfig：`artifacts/build/<chip>_<board>/sdkconfig`。
- 改 `sdkconfig.defaults` 後唔生效 → `--fresh`（只清這塊板的 build dir）。
- 唔好把 `firmware/sdkconfig` 留低；`make.py clean` 會清舊物。
- 建置前可跑 `python3 make.py doctor`、`python3 make.py projects`、`python3 make.py ports`。

### 鐵律 8：Decode handler／中斷路徑唔好放大的 stack buffer

- `decode0` 任務 stack 只有 **3,072 B**；`main` 預設 3,072 B（Show 類 project 覆寫成 8,192）；`pixel_encode_task` 4,096 B、`render`（push）3,072 B。
- 任何 handler 的 JSON／大暫存用 `static` 或 heap，**唔好** `char j[1200]` 放 stack。
- 2026-11-24 真的爆過：`on_layoutbench` 的 `j[1200]` 令 frame 2,272 B，
  任何 `0xF077` 都 panic。改成 `static` 後 1,168 B 正常。
- 同類教訓見 `nc_effect_bench.c`、`nc_file_action.c` 的註解。

### 鐵律 9：唔好靜默降級／靜默截斷

- 記憶體唔夠、表太大、欄位超限：**明示失敗**（`skipped++`、`err_*`、log），
  唔好靜靜行另一條更慢的路或截斷資料。
- 例：`nc_px_layout_flatify()` 只准 internal；唔夠就唔建表、行 runs，
  唔會靜默放 PSRAM（放 PSRAM 實測慢過 runs）。
- 例：舊 `nc_px_plan_t` 容量唔夠會計 `skipped`，唔會靜靜 drop。

### 鐵律 10：未經同意唔好 push

- 可以本地 commit（repo 文化係每個 Task 一個 commit），但 `git push` 前要問。
- Commit message 用繁中，講「為什麼」＋量測數字；唔好只寫 "fix"。
- 改完先 `git diff --check`、`git status`，確認冇 build artifact／暫存檔。

### 鐵律 11：測試／實驗唔污染主體；一次性 lab 唔需要留

- **`firmware/` 只放產品**：測試 C 組件（`test_action`…）只喺
  `modules/lab/components/`，`--tests` build 才加入；`effect_bench` 係 EffectPerf 專用
  （`CONFIG_NETCORE_EFFECT_BENCH=y`＋project 名含 `EffectPerf`），唔靠 `--tests`。
  唔好喺 `components/**/test_*` 開新測試。
  （`ncm_boot` 已經係 production，住 `components/sys/ncm_boot/`——NCM 係基礎能力。）
- **一次性 lab（量測 script／設定）唔使跟 release 留**（2026-12-22 用家定案）：方法／數字寫入
  `docs/`（`status`、`test-register.md`、`03_notes`），code 用完可刪；現存對照表在
  [`modules/lab/README.md`](modules/lab/README.md)（已刪 12 個、保留 build 依賴＋細 golden）。
- **`tools/` 只放永久主機工具**（`nc4.py`、`ota.py`、`layout_bench.py`…）；一次性流程唔好加進去。
- 檢查：`bash tools/lab_gate.sh`（firmware 出現 `test_*` 目錄／`components/bench/` → fail）。
- 例外（暫留）：`firmware/main/main.c` 內仲有 `#ifdef NC_ENABLE_TESTS` 小量 block；release 唔會編。
- **release 都會編嘅 0xF0xx（2026-12-30 盤點；歷史包袱）**：`0xF0xx` 唔等於「只喺 `--tests`」：
  - `sys/mode/nc_mode_action.c`：`0xF085`／`0xF086`（無 gate，永遠）；
  - `render_task/nc_px_content_action.c`：`0xF06D`／`0xF06F`／`0xF087`
    （`CONFIG_NETCORE_CONTENT`＋render_task 有 build）；
  - `pixel_paint_task/nc_px_paint_task.c`：pair 10 條（`0xF06B`／`0xF071`／`0xF073`／
    `0xF075`／`0xF079`／`0xF07B`／`0xF07D`／`0xF07F`／`0xF081`／`0xF083`）；
  - `main.c`：`0xF062` PXBENCH（`CONFIG_NETCORE_PXBENCH` 或 `NC_TEST_ALLOW_0`；
    `PXBENCH` default n）。
  - 即係：**有 content 嘅 release 仍有 15 條 0xF0xx**；WebMaster 生產 UI 實際依賴其中
    `0xF06B`／`0xF06D`／`0xF06F`／`0xF087`／`0xF071`，唔可以當「可隨時刪」。要清就要先
    搬 lab 或加 gate／改 UI（見 `docs/01_protocol/commands.md` §3「release 仍會註冊嘅 0xF0xx」）。

### 鐵律 12：版本要統一（IDF ＋ 韌體）

- 同一個 repo 有**三個環境**（macOS／Windows `.idf`／WSL），**IDF 版本必須一致**。
  現時 macOS／Windows `.idf`／WSL **全部 v6.1.1**（已統一；見 §0.5 環境表）。
- 升級／降級要**一次過升齊**；唔好長期兩版並存，更唔好一邊 6.0 一邊 6.1 去比數字。
- 記錄任何 build／量測／OTA 之前，先寫 **`idf=`**（`idf.py --version`）同**邊個環境**：
  `idf=v6.1.1 (WSL)`。冇寫 = 呢個數字唔可以同其他數字比較。
- 統一前實測：同一份 code，6.0.3 vs 6.1.1 的 image 差 **Matrix +9,584 B、P4-ETH +24,688 B**
  （歷史數字；而家三個環境同版，唔再有這個差）。
- 韌體版本仍然只有一個來源：`PROJECT_VER`（見 §0.5），`status`／OTA／image 三者要一樣。
- 部機**冇板**時唔緊要（build 唔需要板），但 `idf=` 唔可以漏。

### 鐵律 13：`.nce`／`/pixel` JSON 上載完 → reboot（唔靠熱 reload）

- 改 effect／mode／map／registry：上載去 `/pixel/...` → **reboot**（正常程序）；唔好靠 auto-reload／0xF06F。
  2026-12-22 實測：tests 映像嘅 pixel 指紋 auto-reload 喺大量上載時同 NCE 搶佔 → timeout／`rst=4`／
  `plan 冇有效 job`。`example/matrix-dvd8/upload.py` 會先清 `.nce`→reboot→上載→reboot 避開。
- `.nce` 用 `python3 tools/ncm_build.py <name>` 單獨 build（唔使 rebuild 映像）；NCE 已入 release（§0.7）。

---

## 2. 這個專案是什麼（給第一次接觸的人）

### 2.1 一句話

**NC4** 是一條「多通道 → 分核解碼 → 指令 → 回應」的通訊核心；**Pixel** 是建在它上面的
一條即時管線：效果層算 12-bit 值 → 配對層寫環 → 編碼層出該硬件的線材格式
（I80／SPI／RMT／PARLIO）→ 輸出層送燈。

### 2.2 兩個子系統

| 子系統 | 做什麼 | 主要位置 |
|---|---|---|
| **NC4** | USB／UART／TCP／UDP／WS／ESP-NOW／I2C／SPI／CAN 收幀；CRC；分核 decode；router；回覆 | `firmware/components/sys/nc4/`、`main.c` |
| **Pixel** | 效果（program interpreter）→ 抖動＋配對（layout）→ 編碼（encode，多種硬件格式）→ 推送 → I80／SPI／RMT／PARLIO → 燈 | `firmware/components/sw/pixel/`、`tasks/pixel_effect_task/`、`tasks/pixel_paint_task/`、`tasks/pixel_encode_task/`、`tasks/render_task/`（公用）、`driver/drv_i80/` |

### 2.3 不是什麼

- 不是 Linux／POSIX 應用；冇 file system API 之外的抽象。
- 不是「全部 config 都可以 runtime 改」：build-time（L1/L2）與 runtime（L3）分開，
  見 §9。
- 不是「所有板子都有同一組 capability」：ETH／WiFi／PSRAM／USB 人格由板子決定。

---

## 3. 目錄地圖（去哪裡找什麼）

```text
esp_Net-Core/
├─ AGENTS.md                 ← 你在這裡（AI 總文件；只講現況＋規則）
├─ README.md                 人類入口／目錄地圖
├─ make.py                   建置入口
├─ example/                  ★ 完整小範例（matrix-dvd8：/pixel 12 檔＋upload.py＋README）
├─ docs/
│  ├─ 00_pm/                 現況、計劃、量測、路線圖
│  │  ├─ status.md           ★ 分頁索引（最新節／頁碼表／全 § 目錄）
│  │  ├─ status/             ★ 分頁內容 page-01…10＋overview（原頭部）；歷史都在這裡
│  │  ├─ px-cache-plan.md    ★ 快取 final 設計（歷史）
│  │  ├─ pixel-tiers-plan.md ★ pixel 三層落地計劃（Task 1–8）
│  │  ├─ effect-perf.md      EffectPerf 量測紀錄（舊 project 已刪）
│  │  ├─ tft-driver-unification.md ★ TFT 驅動統一＋FAT 來源＋cache 流程
│  │  └─ night-report-*.md   夜間執行報告
│  ├─ 01_protocol/           frame、commands、transports
│  ├─ 02_guides/             build/flash、testing、configuration、connectivity
│  ├─ 03_notes/              架構／設計／量測筆記（cache-files ★ 快取權威、cache-dictionary ★ NCDICT、task-model、buffers、config-layers、file-placement ★ 檔位分類…）
│  └─ 04_evolution/          進化日誌（tech-evolution ★、pixel-evolution ★、cache-plan-history 舊 plan）
├─ firmware/
│  ├─ main/main.c            開機 B01–B11、USB、router 裝配
│  ├─ components/sys/nc4/    framing、decoder、bus、router、link
│  ├─ components/sys/task/   任務模型＋loop＋管理器
│  ├─ components/sys/core/   nc_core（核數／指定核初始化）
│  ├─ components/sys/cache/  nc_cache＋nc_cache_tbl＋nc_cache_dict
│  ├─ components/sys/mem/    nc_buf、plan arena
│  ├─ components/sys/ncm/    載入器政策（release 都有）
│  ├─ components/sys/ncm_boot/  NCM 開機接線＋effect load hook（2026-12-22 由 lab 搬入）
│  ├─ components/sys/mode/   NCMODES 目錄（0x3101／0x3107）；state／store／config／hw／nc_clock／nclog
│  ├─ components/action/     file_action／hw_action／ota_action／pixel_action／sys_action／status_action（產品域；0xF0xx 歷史例外見鐵律 11）
│  ├─ components/sw/pixel/   ★ 共用 codec base（format table／dither／lane order）、環、layout、engine
│  ├─ components/sw/effects/ ★ 內建效果（pixel_effects）
│  ├─ components/sw/plugin/  .nct／.nce 解碼＋WAMR（S3 release 都有；非 S3 stub）
│  ├─ components/sw/tft/     tft＋tft_cache＋nc_disp_stage
│  ├─ components/tasks/      pixel_effect_task／pixel_paint_task／pixel_encode_task／render_task／
│  │                         lvgl_task／schedule_task／trigger_task
│  ├─ components/driver/     ESP32 內建周邊／匯流排：drv_i80、drv_spi、drv_rmt、drv_uart、drv_usb、drv_sd、drv_i2c、drv_pwm
│  ├─ components/exdriver/   外部硬件 driver：drv_ws2812、drv_apa102、drv_pca9685、drv_enc
│  ├─ components/bus/        通用 bus
│  └─ components/ui/lvgl/    UI 設計正式版本 snapshot（data only；runtime 喺 tasks/lvgl_task）
├─ ports/
│  ├─ hardware/<chip>/<board>/   board.json／wiring.json／driver.json／sdkconfig
│  ├─ project/<chip>/<board>/    **只餘 14 個 default project**（2026-12-22 大掃除）：project.json＋data/config＋data/pixel＋data/tft
│  ├─ TFT/                       面板型號庫（9 個 controller descriptor；唔入 firmware；seed 來源）
│  └─ _profiles/、_chips/        能力碎片／晶片別名
├─ tools/                    主機工具（nc4.py、ota.py、panel_use.py、panel_check.py、layout_bench.py、ui_spec.py、hosttest/…）
├─ web_tools/                ESP WebMaster（REST／WS／檔案／OTA）＋ui_design/ 設計工作區
├─ modules/effects/          8 個 NCE effect 源碼（dvd_effects ★ example）
├─ modules/lab/              components（tests build）＋native_effects_lab＋data＋細 golden；一次性 lab 已刪（§7.918）
├─ modules/tasks/            test_hello_tasks（L0 golden）；modules/actions/ 指令模組
└─ artifacts/                建置產物（gitignore）
```

**找東西的優先次序**：

1. 想知「現在點」→ `docs/00_pm/status.md`（分頁索引；最新一節）
2. 想知「下一個 Task」→ `docs/00_pm/pixel-tiers-plan.md`（或 `roadmap.md`／`next-steps.md`）
3. 想知「快取系統（cache／字典／索引／manager）」→ `docs/03_notes/cache-files.md`（**權威**）＋
   `docs/03_notes/cache-dictionary.md`（NCDICT 格式／API）；舊 final v2 設計
   `docs/00_pm/px-cache-plan.md`（歷史）；更舊 plan 歷史 `docs/04_evolution/cache-plan-history.md`
4. 想知「協議」→ `docs/01_protocol/commands.md`、`frame.md`；
   狀態系統（NCSTATE）→ `docs/03_notes/state-system.md`（總結）
   規格 → `docs/03_notes/state-storage-format.md`
5. 想知「點 build／flash／test」→ `docs/02_guides/`
6. 想知「為什麼這樣設計」→ `docs/03_notes/`
7. 想知「為什麼變快／每一步試過什麼／失敗過什麼」→ `docs/04_evolution/`
   （`tech-evolution.md` 全樹 9 條主線；`pixel-evolution.md` pixel 逐階段細節，含 8×8 SWAR 圖解）

---

## 4. 開機流程 B01–B11（main.c）

| 階段 | 名字 | 做什麼 | 失敗的意義 |
|---|---|---|---|
| B01 | banner+nvs | 印 banner、開 NVS | NVS 壞 → 後面全部受影響 |
| B02 | storage+cfg | 掛 FAT／WL、boot record、seed 出廠 preset、讀 config | 失敗 → config 唔 give，B03 之後 SKIP；B11 仍跑 |
| B03 | capability | 核數收斂、USB 人格（OTG vs USJ）由晶片＋config 定 | 人格錯 → 冇 USB／燒錄／console |
| B04 | hwcheck | claim 範圍檢查（SDIO／ETH／PIN／PWM／UART） | 腳位衝突 |
| B05 | hardware | 安裝 driver（PWM、ETH enable…） | 硬件起不來 |
| B06 | declare | 登記任務、讀 `tasks.json` 的 level／affinity | 任務唔 declare |
| B07 | commit | 資源 commit（`nc_buf` arena／plan） | 記憶體不足 |
| B08 | start | `on_start()`、按 layer 開 loop | 任務起不來 |
| B09 | usb | USB service（MSC／CDC） | 冇 USB 通道 |
| B10 | channels | net lines start（TCP／UDP／WS／HTTP）＋ bus | 冇網絡通道 |
| B11 | account | 印記憶體帳、boot 摘要 | 只影響報告 |

- Log 例：`boot[B02] storage+cfg 126.92 ms ok`；摘要 `B01 9.66 | B02 126.92 | …`。
- **B02 總閘**：storage+cfg 失敗 → CONFIG 唔 give；但壞 config ≠ storage 失敗，
  degraded 仍會開機（核心任務照跑）。
- 核心任務（`nc4`／`net`／`core`）**不受 `tasks.json` 管**；config 只管租戶。
  NCM 引擎唔係租戶 task：`sys/ncm`＋`sys/ncm_boot`＋`sw/plugin`（release 都有，NCE 係基礎能力）。

---

## 5. 任務模型（房東／租戶）

- **核心（房東）**：`nc4`、`net`、`core`；`kind=NC_TASK_SYSTEM`；
  （NCM 引擎唔喺核心清單；NCM／WAMR 已入 release。）
  C 宣告；**唔係 tasks.json 定義嘅 task**，唔會自動入清單。
- **任務（明確判定）**：`nc_task_t.is_task == true` —— `firmware/components/tasks/<name>_task`
  嘅 task component（`lvgl_task`／`pixel_encode_task`／`pixel_effect_task`／
  `pixel_paint_task`／`render_task`／`schedule_task`／`trigger_task`），
  以及 runtime `.nct` attach（`nc_mod.c` 設 `is_task=true`）。main 嘅 `nc4`／`net`、
  tests 嘅 `ncm`、lab 工具（例如 `effect_bench`）唔係 task。
- **租戶**：一般任務、`.nct` 載入的模組；`kind=NC_TASK_NORMAL`／`EFFECT`；
  `tasks.json` 管 `level`／`affinity`／`prio`（1–6）。`trigger_task` 係
  `is_task=true` 但 `kind=SYSTEM`：清單會列（照 C 宣告鏡像），`load_cfg` 仍然唔套用 config。
- `level=-1` = runtime 唔啟動；`level=-2` = project build gate（唔編入；runtime 只當負數→唔跑）；
  同一 level 按註冊次序。
- `affinity=[core0,core1]`，只可以一個 1；`[0,0]` = 唔跑；**`[1,1]` 係非法**
  （parser 當整條 affinity 無效 → 寫返 `(0,0)`＋`invalid++`，唔會靜靜揀一核）。
- **未設定 = `[0,0]`**：條目缺失／冇寫 affinity → `on_start` 照跑、loop 唔開。
- **2026-12-24 起 build-time**：project `tasks.json` 條目 `level=-2` → 該 task component 唔 build
  （板上 `status tasks` 見唔到）；所有 default project 已列齊 7 個 task。runtime 仍會為缺條目
  （例如 runtime `.nct`）自動補寫；
  **只加不改**；每個條目固定四欄 `name`／`level`／`affinity`／`prio`。
  **2026-12-26 更新**：default project tasks.json 已列 11 個 task（新增 player_mix_task／player_read_task／player_decode_task；CP-F level4，其餘 -2）。
  租戶新條目 `level=-1`、`affinity=[0,0]`、`prio` 跟 loop 宣告；`trigger_task`（SYSTEM）
  係 declared 鏡像（level 2／[1,0]／prio 6）但 config 改唔到佢。
- Pixel 四層四任務（2026-11-25 正名）：`pixel_effect_task`（效果值）→
  `pixel_paint_task`（抖動＋配對）→ `pixel_encode_task`（編碼）→ `render_task`（公用推送／渲染）。
  `render_task` order 10 先 on_start（建立環／lane／節拍），其餘按 order 跟；
  四條都要 `level=4`、`running=1`；少一條就唔點燈。舊名 `effect`／`pair` 由
  `nc_task.c` 的 alias 讀取（`render` 係現名），OTA 後不會被關掉。

### `.nct` / `.nce`

- `/data/pixel/effects/*.nce`（效果）、`/data/tasks/*.nct`（任務）。
- 掃到 → 載入器 `nc_mod_load()` → 驗證 → 切 arena → `nc_task_attach()`。
  接去開機框架那一段住 `components/sys/ncm_boot/`（2026-12-22 由 lab 搬入 production）。
  `.nce` runtime 已入 release；改完 → reboot。
- 改容器格式／manifest 先讀 `docs/03_notes/ncm-contract.md`、`ncm-loader.md`。

---

## 6. NC4 協議與主機工具

### 6.1 Frame

```text
"NC" | VER=4 | ADDR(2 LE) | CMD(2 LE) | LEN(2 LE) | DATA | CRC32(4 LE)
CRC 範圍 = VER..DATA（不含 SOF、不含 CRC）
```

- 回覆 JSON 上限 **2,600 B**；超過回 `{"err":"reply_too_big","need":N,"cap":2600}`。
- `STATUS_GET` 很多 key 會令回覆超過上限；要分批問。
- 詳細：`docs/01_protocol/frame.md`。

### 6.2 常用主機命令

```bash
ls /dev/cu.usbmodem*                      # 找 port；每次插拔可能改名
python3 make.py ports                     # 哪個 port 空閒
python3 tools/nc4.py --port <PORT> status sys
python3 tools/nc4.py --port <PORT> status tasks
python3 tools/nc4.py --port <PORT> status mem
python3 tools/nc4.py --port <PORT> status storage
python3 tools/nc4.py --port <PORT> reboot
python3 tools/nc4.py --port <PORT> raw 0xF061 00
```

- `status sys`：`app`（image hash）、`up_s`、`rst`、`heap`、`h_int`、`h_dma`、`h_ps`。
- `status tasks`：每任務的 `level`／`cfg_level`／`started`／`running`／`b`。
- `status pages`：顯示頁大小直方圖（7 bucket：pages／bytes／stage／out，累計）；
  配 `tools/bench/page_sizes.py` 取兩次差額＝每種大小的成本。
- `status rt`：每任務 `prio`／`core`／`hwm`（stack 剩餘）。**量測映像**（要 project 開
  `CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS`；舊 ModeTest project 已刪）另有 `rt_us`＋每任務 `run`（累計 µs）；
  用 `python3 tools/bench/cpu_tasks.py --port … --seconds 10` 取兩次差額算每任務 CPU%。
- `rst` 代碼：1=power-on、3=software、4=panic、5=int WDT、6=task WDT、11=USB。
- `status cfg`：parse 錯／預設數；`status storage`：FAT／MSC 狀態；
  `status display`（`display:true` 的 project）：panel／src（一律 `cache`）／w·h／rotation／MADCTL／fmt／draws／fail／ui。

### 6.3 命令域

| 域 | 用途 | 權威 |
|---|---|---|
| `0x10xx` | system／reboot／discovery／task query | `sys_action`、`commands.md` |
| `0x11xx` | STATUS_GET／SET／ACK／ROUTE | `status_action`（0x1104 只係回覆號，FILE_MKDIR 沿用） |
| `0x14xx` | hw（HW_CTL／HW_QUERY） | `hw_action` |
| `0x18xx` | bench（BENCH_READY／DATA／RESULT） | release 未註冊；`--tests` 時喺 `modules/lab/components/test_action` |
| `0x20xx` | FILE（FAT 上傳／查詢） | `file_action` |
| `0x22xx` | OTA（BEGIN／WRITE／END／APPLY／ABORT） | `ota_action` |
| `0x31xx` | pixel 模式（MODE_LIST／GET／SET／STOP／DETAIL） | `pixel_action`（0x3103／0x3105／0x3106 要 render_task） |
| `0xF0xx` | **測試／量測指令**（release 有 content 時仍有 15 條歷史 handler；F062 另由 PXBENCH gate） | `test_action`、各 bench；release 例外見鐵律 11／commands.md §3 |

- **`0xFxxx` 區段係測試域**：唔好把 production 功能加進去；新指令先查舊 schema，
  唔好開新域。
- 常用測試指令：
  - `0xF060 MATRIX`：效果生產者 stats／設定（pixel 任務）
  - `0xF061 RENDER`：render stats（**只在 `NC_ENABLE_TESTS` 映像**）
  - `0xF062 PXBENCH`：編碼吞吐（`CONFIG_NETCORE_PXBENCH`）
  - `0xF065 EFBENCH`：效果層量測（EffectPerf）
  - `0xF06B SHOWFRAME`：檔案驅動 show 的 live frame
  - `0xF077 LAYOUTBENCH`：配對／I80 合成量測（EffectPerf）
  - `0xF079 PIXDIAG`：pixel 記憶體／配置診斷（pair）

### 6.4 USB 的兩個世界

- **USJ／USB-Serial-JTAG**：ROM 的；download mode 用；console 可走這裡。
- **TinyUSB OTG composite**：app 的；MSC（FAT 隨身碟）＋ CDC（NC4／log）。
- 兩者共用 PHY，一次開機只會有一個人格；由 B03 決定。
- **2026-12-24 起**：S3 9 塊全部預設 OTG FS CDC（console=none）；P4 FireBeetle2／WIFI6-DB
  用 OTG HS CDC（FireBeetle2 link=`usb1`、index 1）；P4-NANO USB 未開（HS 同 ETH ref_clk
  撞腳）、P4-ETH 冇 USB PHY、C3 只有 USJ 冇 OTG → 呢 3 塊冇 CDC。
- **MSC 開關**係 per-link：`system.json` 的 `links[].msc`（預設 0）。
- FAT 擁有權：host 掛載 vs device；寫檔前要 `file_mode=1`（`nc4_file.py claim`）。
- 詳細：`docs/03_notes/usb-layers.md`、`usb-config.md`、`fat-ownership.md`。

---

## 7. 建置（make.py）

```bash
# 環境
python3 make.py doctor
python3 tools/board.py projects   # 板 × project（大掃除後 14 個 default；make.py projects 亦可）
python3 make.py ports             # 連接的序列埠

# 建置（release，用 default project）
IDF_PATH=$HOME/esp/esp-idf python3 make.py build ESP32-S3-Matrix

# 建置（tests：多 0xF0xx 測試指令、lab components、NCM/WAMR）
IDF_PATH=$HOME/esp/esp-idf python3 make.py build ESP32-S3-Matrix --tests --tests-ids 0,3,4

# 改過 sdkconfig.defaults 唔生效
IDF_PATH=$HOME/esp/esp-idf python3 make.py build <board> --fresh
```

- 產物：
  - `artifacts/<board>__<project>.bin`（**OTA 用這個**）；`artifacts/<board>.bin`（最新 app）
  - `artifacts/build/<chip>_<board>[_tests]/`（build dir／sdkconfig）；`artifacts/logs/...`
- **Project**：2026-12-22 大掃除後只有 14 個「同板同名」default project（`tools/board.py projects`）；
  舊 `ModeTest`／`EffectPerf`／`Matrix-LED-Textkit`／`Matrix-Show`／`SuperMini-16lane*`／`Zero-Show*` 已刪。
- **Matrix default project 而家 build 到 pixel＋NCE**（2026-12-22）：`CONFIG_NETCORE_CONTENT` default y；
  Matrix hardware 加 stack 8192／PACK_PSRAM、`system.json` msc 0；tasks.json 列齊 7 個 task
  （pixel 4 個＋render 4、trigger 2、lvgl／schedule -1 → 唔 build）。
  新 image：release **1,054,032 B**（`fw=398b34b4-dirty`／app `2307712f`）；tests **1,081,712 B**（app `ddcbe5c2`）。
  備份：`artifacts/backup/matrix_release_new_398b34b4_20261222.bin`、
  `matrix_tests_new_398b34b4_20261222.bin`（舊 `matrix_tests_4308f150_20261222.bin`、
  `matrix_release_ab592876_20261222.bin` 仍留）。
- **task build filter**：build 時讀 `ports/project/<...>/data/config/tasks.json`：
  條目 `level == -2` → 該 task component 唔加入 build（`status tasks` 見唔到）；`level == -1`
  → 加入 build，runtime 預設唔啟動；`>=0` → 加入（跑唔跑再由 runtime level／affinity 定）；
  冇 entry 或 `--no-project` → 舊行為（加入）。main 嘅 REQUIRES 與 schedule/render
  include/call 跟 `NC_TASK_OFF`。改 level 後直接 build `CMAKE_CONFIGURE_DEPENDS` 會自動
  reconfigure（log 見 `tasks.json level=-2 → 唔編 task：...`），唔使改 CMakeLists／清 build。
  firmware runtime 唔認 build gate：`-2` 同任何負數一樣＝唔啟動。
- **`--tests` 加咩／影響（2026-12-22 新數字）**：只加 `modules/lab/components`、`test_*` 指令
  （`test_action` 等）；`sw/plugin`＋`sys/ncm`＋`ncm_boot`＋WAMR 已經 release 都有。
  Matrix 新對照：release 1,054,032 B → tests 1,081,712 B（**+27,680 B ≈ +27 KB**）。
- **NCE 模組**：`python3 tools/ncm_build.py dvd_effects` → `modules/out/dvd_effects.nce`——只 build 個 `.nce`，
  **唔使** build firmware／OTA；上載 `.nce`＋mode＋registry → **reboot**。
- 建置前確認 `IDF_PATH`：macOS `$HOME/esp/esp-idf`（v6.1.1）；WSL `/home/user/esp/esp-idf`（v6.1.1）——記錄寫 `idf=`。
- **Windows 原生建置（2026-12-24）**：`make.py build`／`doctor` 唔再經 bash——`tools/ncbuild/env.py`
  的 `idf_run()` 用 IDF Python（`IDF_PYTHON_ENV_PATH`）＋`idf_env()` PATH（bundled
  cmake／ninja／gcc）直接跑 `tools/idf.py`；WebMaster `/api/build/info` 會回
  `backends[]`（`make`＝本機；`wsl:<distro>`＝WSL 探到 IDF）＋`defaultBackend`。
  WSL 用唔到會逐個 distro 顯示原因、backend disabled；UI `#env` 有「WSL 建置環境
  （自動查找）」卡。**auto 優先次序（2026-12-24 用家指示）：WSL 可用先用 WSL**，
  冇可用 WSL 才 fallback 本機 `make`（原因：本機 Windows 裝唔到 6.1.1）；指定
  `backend:"make"` 仍可强制本機。真 build：Matrix 97 s（backend=`make`，Windows 原生）＋
  111.77 s（backend=`wsl:Ubuntu`），兩邊 1,084,944 B、rc=0。WSL build dir 係
  `artifacts/build/<slug>__wsl`（`NC_BUILD_SUFFIX=__wsl`；CMakeCache 絕對路徑
  唔可以同 Windows 原生共用）。**Low integrity**：DSH workspace-write 沙箱會令
  workspace 內 exe 繼承 `Low Mandatory Level`；由此 exe 啟動嘅 Python 叫 wsl.exe
  會 `Wsl/E_ACCESSDENIED`（唔係唔夠 admin）。修法：`icacls <python.exe>
  /setintegritylevel Medium`，再由佢啟動 server（要 Medium integrity 先得）。
  UI Build 用 background job：`POST /api/build/start`（202，即刻回 job）→
  `GET /api/build/job?since=N`（新行＋running／elapsed／result）；`/api/build/info`
  有 `buildRunning`／`buildJobId`。子進程 `PYTHONUNBUFFERED=1`；async worker 用
  Popen 逐行讀，600s timeout kill；sync `/api/build` 仍係 blocking API。
  舊 `.testenv/idf.cmd` 只係歷史應急方法。見 status §7.948–§7.951。

---

## 8. 燒錄、OTA、回復（最重要的一節）

### 8.1 日常：NC4 OTA

```bash
python3 tools/ota.py --port /dev/cu.usbmodemXXXX \
    artifacts/<board>__<project>.bin
```

流程與預期：

1. `caps`／`state`：`idle=1`、`max_chunk=4096`。
2. `BEGIN`：裝置先 `esp_ota_begin()` **同步抹目標分區**，663 KB 約 2.9 s；
   工具 timeout = `10 s + size/100 KB`。
3. `WRITE`：4 KB chunk，stop-and-wait；CDC ~158 KB/s、**USJ 51–55 KB/s**（2026-11-30
   修完 poll bug 之後；以前 macOS 的 6.4 KB/s 係 firmware bug，見 status §7.473）。
4. `END`：`esp_ota_end()` 驗 SHA-256＋image；失敗回 `err_end_validate_fail`。
5. `APPLY`：設 boot 分區＋重啟；`rst=3`。
6. 驗證：`status sys` 的 `app` hash 變了、`up_s` 重新計、`status tasks` 正常。

> ⚠ **換版＝factory reset**（2026-12-10 定案）：`fw_hash`（app ELF SHA 前 4 bytes）一變，
> 下次開機就抹 `/data` 再 seed——config／pixel 資產／`/data/cache`（含 `store.ncst`）／
> WiFi 憑證全部清。**同版重推**才會保留 data；見 §0.5、§9。

失敗處理：

| 症狀 | 原因 | 處理 |
|---|---|---|
| `BEGIN` 回 `err_begin_partition_conflict` | 上次 OTA 中斷，state=writing | `tools/ota.py --abort`，再推 |
| `BEGIN` 等很久／no reply | erase 比估算慢 | 先 `status` 查 state；必要時加大 timeout |
| `WRITE` 中途斷 | USB 拔線／host timeout | `--abort` 後重推；image 已驗 SHA，唔會半截切換 |
| `APPLY` 後板唔起 | image 壞／分區唔夠 | 入 download mode，`make.py flash --full` 重燒 |
| `END` SHA 不符 | 檔案傳輸錯／讀錯 image | 重推；確認 image 與 build 一致 |

> **Rollback 未開**：`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE` 冇開，推壞 image 會卡住。
> 所以 OTA 前要保留可入 download mode 的方法（BOOT 按鍵）。

### 8.2 Recovery：入 download mode

1. 拔 USB；
2. 按住 **BOOT／IO0**；
3. 插 USB，保持按住 2–3 秒；
4. 放開。port 會變成 ROM 的 USJ（今次係 `111401`，app 的 CDC 係 `24EC...`）。
5. 燒：
   ```bash
   IDF_PATH=$HOME/esp/esp-idf python3 make.py flash <board> --project <project> \
       --port /dev/cu.usbmodem111401 --full
   ```
6. 燒完拔插一次（唔好按 BOOT）返 app。

- `--full` = bootloader＋分割表＋app；換分割表／flash 大小一定要。
- app-only = `make.py flash` 預設（`app-flash`）：flash 本身唔抹 NVS／`/data`；
  但若 app ELF SHA 變（換版）→ 下次開機 `fw_hash` 變仍會 factory reset `/data`（見 §0.5、§9）。
- `tools/flash.sh` 會自己找 ROM port＋watchdog-reset，但本專案日常用 OTA 就夠。

### 8.3 什麼時候**不要**用 OTA

- 換 bootloader／分割表／flash size；
- OTA 分區放唔落（image > slot，Matrix 係 1.5 MB）；
- 板卡在 boot loop／panic loop，USB CDC 起不來；
- 第一次由 Arduino／空白板轉過來。

---

## 9. 配置四層（改哪裡？）

| 層 | 檔案 | 換它要 rebuild？ | 例子 |
|---|---|---|---|
| L1 硬體事實 | `ports/hardware/<chip>/<board>/board.json`＋`sdkconfig.defaults` | ✅ | flash/PSRAM/CPU/ETH/console |
| L2 能力碎片 | `ports/_profiles/*.defaults` | ✅ | `eth-rmii`、`nc4-ws`、`nc4-udp` |
| L3 project 預置 | `ports/project/<chip>/<board>/data/config/*.json` | ❌（build 時 embed，但 runtime 可覆蓋） | 腳位、links、tasks |
| L3 live | 裝置 `/data/config/*.json` | ❌ | 用戶改過的值 |

- **`F.live` 永遠最高優先**；檔案存在就唔會被 seed 覆蓋（只建立、不覆蓋）。
- `fs_format=1` 會清 `/data` 並重新 seed；**換韌體（`fw_hash` 變）亦一樣**（2026-12-10 定案，
  見 §8.1，OTA 即 factory reset）。
- `wiring.json` 在 build 時生成 `nc_port.c`；改完要跑
  `python3 tools/sync_hardware_presets.py`（如有）。
- `tasks.json` 只自動列 `nc_task_t.is_task==true` 嘅 task component（`firmware/components/tasks/*`）
  同 runtime `.nct`；四欄齊全。`nc4`／`net`／`ncm`／lab 工具唔入；config 只影響租戶，
  `trigger_task`（SYSTEM、is_task）照 C 宣告鏡像但 config 改唔到。`affinity [1,1]`、`prio 0/7–15`
  都係非法輸入（parser 當 invalid）。
- `system.json` 的 `links[].enable` 控制通道存在性；未 enable = 唔宣告緩衝、唔建 bus。
- `system.json` 的 **`links[].echo: 1`** = 一線半雙工的回音抑制（TX／RX 同一條線時，
  自己送出的幀會被自己的 RX 收回；`nc4_link` 用 `(長度, CRC)` 認出並整幀丟棄）。
  預設關：USB／TCP 冇回音，UART TX↔RX 迴路測試反而要靠回音。觀察：`status net`
  的 `links.echo_drop`。設計見 [`transports.md`](docs/01_protocol/transports.md) §3.1。
- WiFi **兩道閘**：build-time `CONFIG_NETCORE_WIFI`＋runtime `network.json wifi.enable`。
- `hardware.json` 已 typed：ETH／SDIO／PIN／PWM／UART／**I80／SPI／TFT**（TFT 2026-12-05 加入）；
  `I2C`／`I2S`／`XL9555` 仍然未 parse；**`ENC` 由 2026-12-06 已 typed**（2026-12-14 起
  A/B 交 PCNT 硬件正交計數，`phases`／`filter_ns` 可調；見 §7.769）。**`I80` 由 2026-11-24 起真的生效**：
  `/data/config/hardware.json` 的 `I80.list[]`（`data`／`wr`／`dc`／`cs`／`freq`；
  `bus_width` 由 `len(data)` 推出）開機由 `nc_cfg_apply_hardware()` 讀，改腳位唔使重 build。
- **應用硬件（device）層（2026-11-26）**：`/data/config/driver.json`（runtime **最高權威**，改完 reboot 生效；壞檔／缺檔才回 build-time `driver.json`）；`nc_cfg_devices()` 解析，render 優先讀它；未支援 device 寫 `enable=1` 會大聲 warn。目前 runtime device 支援 **LED＋TFT**（TFT 2026-12-05 起）；**LED 的定案形狀 = `LED_WS2812`**（每 item 一條線、`bus` 引用 hardware 的 list；`i80`／`rmt` 都收），完整規則見 [`driver-config.md`](docs/02_guides/driver-config.md) §1.5；**TFT＝FAT 來源＋cache 流程（來源 `/data/tft/<ID>.json` → boot `tft_cache.c` 打包 `/data/cache/tft.ncst`（NCTFT）；loader 只讀 cache、`src` 一律 `cache`；repo 型號庫 `ports/TFT/`；`TFT.profile`＝檔名、可寫 `<ID>`／`<ID>.json`、JSON 冇 `id`；project `data/tft/` seed），切換用 `tools/panel_use.py`**，見該文 §2.5。
- **硬件能力要 per-chip**：大表（[`hw-matrix.md`](docs/03_notes/hw-matrix.md)）＋真實資源對照
  （[`hw-coverage.md`](docs/03_notes/hw-coverage.md)）；S3 冇 ETH MAC（只可 SPI PHY）、C3 冇
  PCNT／MCPWM／SDIO／LCD／PARLIO／touch，RMT 只有 4；用單一最大值會靜默越界。
- **key id 佈局（2026-11-27）**：u32 = `domain(8b)｜unit(8b)｜index(8b)｜field(8b)`；
  例 `0x00070005`＝i80 的 freq、`0x000C0005`＝LED 的 px。PIN 49 支、P4 多 bus 都放得落；
  id 0 保留＝未設定／未啟動。生成器驗「id≠0」＋「unit byte 對齊」。
- **設定值的 key 名單／型別／範圍只有一份**：`schema/state-keys.json`（schema registry，
  2026-11-26）。加／減能力＝改呢個 JSON＋跑 `python3 tools/gen_state_keys.py`；
  firmware 經 `nc_state_schema`／`nc_state_api` 查表、驗證、讀寫，見
  [`state-schema.md`](docs/03_notes/state-schema.md) §8。
- **可以設定什麼＝一份表**：`docs/02_guides/config-schema.md`（key 一覽由
  `schema/state-keys.json` 生成）＋圖 [`config-layers.svg`](docs/00_pm/config-layers.svg)／
  [`schema-registry.svg`](docs/00_pm/schema-registry.svg)（`python3 tools/config_diagram.py`）。
  開新 project 用**現有 project config 做 template**（例 `ports/project/<chip>/<board>/data/config/`；
  `ports/presets/` 已於 2026-12-17 移除，見 §7.790）；`tools/schema_coverage.py` 可重生
  [`docs/03_notes/schema-coverage.md`](docs/03_notes/schema-coverage.md)（coverage 範圍＝project configs）。
  **driver.json 微調**（LED 10 個 key、實際 parser 範圍、範例、陷阱）→
  [`docs/02_guides/driver-config.md`](docs/02_guides/driver-config.md)。
- `driver.json` **`LED`＋`TFT` 段會被讀**（LED：build 時 `ncportgen` → `nc_led_cfg_t`＋runtime
  `nc_cfg_load`；TFT：2026-12-05 起 `apply_dev_tft()` 讀 profile／尺寸／rotation／`pipeline`；
  **FAT 來源＋cache 流程**——來源 `/data/tft/<profile>.json`；boot 由 `tft_cache.c` 打包
  `/data/cache/tft.ncst`（NCTFT；多 profile）；loader 只讀 cache（`src=cache`）；`TFT.profile`＝
  檔名、JSON 冇 `id`；project `data/tft/` 只係每次開機缺檔補回 seed 去 FAT（已有檔唔覆蓋）；
  有 cache 後刪來源照 boot）；其餘段（SDcard／PCA9685／
  GT1151Q…）仍然冇人讀。規矩：**driver 層唔准寫腳位**，腳位只在 hardware 層；`driver.json` 用
  `bus:{type,index}` 引用。

---

## 10. Pixel 管線（效果 → 抖動＋配對 → 編碼 → 推送）

### 10.1 四層四任務＋環

```text
pixel_effect_task（50 fps；core 由 tasks.json）
  └─ 每條 aprog evaluate program → 12-bit 值流（雙 pool＋ack，防撕裂）
        │  只傳指標（nc_pipe_effect_frame_t），唔複製值流
        ▼
pixel_paint_task（core 由 tasks.json）
  └─ nc_px_layout_apply()／apply12()／apply4()／apply_dither()
        │  抖動在配對內圈（9,600 px 5.4 ms、零中間 buffer）
        ▼
環（i80.prd；64 B 前綴（24 B 表頭＋padding）＋px×4 B）        ← 零拷貝：直接寫硬件即將讀的格
        │
pixel_encode_task（core 由 tasks.json；order 11）
  └─ 取最新格 → 該硬件格式（I80 bus word／SPI bit／RMT symbol／PARLIO word）
     → 入「格索引」隊列（8 格，唔 copy）
        │
render_task（公用輸出層；core 由 tasks.json；order 10；環／lane／節拍的主人；
             push loop 亦跑 nc_px_content 模式 manager）
  └─ DMA 完成還格 → submit → I80／SPI／RMT／PARLIO → 燈
     lcd_out loop：lvgl_task 交頁面 job → stage 鏈 → nc_tft_submit → TFT 面板
```

- **核心唔係 C 寫死，係 `tasks.json` 決定**（2026-11-30 用家定案；之前圖中的
  core0／core1 只係測試階段的預設示例）。`tasks.json` 的 `affinity:[a,b]`＝
  「准唔准跑 core0／core1」，只可以一個 1；冇 entry＝`(0,0)`＝唔跑。
  **2026-12-22 起所有 default project 嘅 tasks.json 都列齊 7 個 task**（包括
  `trigger_task`（SYSTEM，level 2，config 改唔到但照列）同 `schedule_task`）；
  **build 時 level=-2 → 該 task component 唔加入 build**（見 §0.7／§7）。
- 四個任務要 `tasks.json` 有 entry、`level≥0`（default `4`）＋affinity 非 `[0,0]`；
  `render_task` 先 on_start（建立環／後端／節拍），其餘按 order 跟。少一條就唔點燈。
  **build 時 level=-2 已經唔存在**；runtime -1 = 關閉（已編譯但唔跑）；runtime -2 都當負數（唔跑）。
- `pixel_effect_task`／`pixel_paint_task` 只在 `CONFIG_NETCORE_CONTENT=y` 存在
  （2026-12-22 起 default y）；
  `pixel_encode_task`／`render_task` 屬 `CONFIG_NETCORE_PIXEL`，release 都有；
  `render_task` 係公用輸出層（LCD 共用），唔屬 pixel 系列。
- **Mode manager（2026-12-16）**：`nc_px_content` 同六條模式指令搬入 `render_task`
  （push loop 叫 tick）；`pixel_paint_task` 仍然係 layout＋抖動＋配對＋ring commit，
  亦係步數權威（每視覺幀 `steps_done++`，寫 `nc_px_hdr_t.mode/step/gen`，到
  `steps_total` 停）；render 讀 ring metadata 的 observed step，滿足後發布下一個
  mode／cycle。`pixel_effect_task` 只 evaluate aprog。LVGL 的 `lcd_encode`／`lcd_out`
  loop 保持獨立；`NC_TASK_LOOPS_MAX` 仍係 3。詳細見
  [`mode-frame-tag-consensus.md`](docs/03_notes/mode-frame-tag-consensus.md)。
- **LCD／TFT 通道（S2a，2026-12-09）**：`lvgl_task` 只生產頁面 job（2 個整頁 slot、
  PSRAM）；`render_task` 的 display backend 擁有 panel boot、stage 鏈、OSD overlay、
  背光、`nc_tft_submit`。詳細邊界見 [`task-boundaries.md`](docs/03_notes/task-boundaries.md)
  §1.1、[`tft-generic-architecture.md`](docs/00_pm/tft-generic-architecture.md)。
- 後端支援矩陣：`i80`／`spi`／`rmt`（2026-12-03 起，S3／P4／C6）已實作；
  `parlio`（P4）嘅 adapter／pins 仍然待做，見
  [`pixel-output-backends.md`](docs/03_notes/pixel-output-backends.md)。
  `driver.json` 寫了未實作的 backend 會大聲報錯、停用 lane，唔會靜默退 mock。
- 環契約：`begin_ex()` 拿的那一格才寫；`commit()` 只發布同一格；
  encode 不可再 peek；**DMA 完成才 reclaim**（reclaim 在 push loop）。
  四段 handoff、三種「滿了」策略同待拍板問題見
  [`pixel-ring-flow.md`](docs/03_notes/pixel-ring-flow.md)。
- 舊 `pixel`（8×8 內建引擎）2026-11-25 **已退役**：它只是測試用生產者。
  舊 `effect`／`pair` 任務名由 `nc_task.c` 的 alias 讀取；`render` 係現名，
  OTA 後不會熄燈。

### 10.2 零拷貝／唔清畫布

- 舊路徑（已刪）：canvas 寫入 → 複製到環；每幀 memset。
- 現在：`nc_px_ring_begin()` → `nc_px_layout_apply()` → `nc_px_ring_commit()`。
- 開機只寫黑一次（init），之後每幀覆蓋；用戶寫什麼就顯示什麼。
- 冇「補黑」、冇「自動黑畫面」、冇隱藏行為。

### 10.3 配對表

- `nc_px_layout`：runs → 6 B 單表（`dst16/src16/write8/aprog8`）。
- 6 B 表**只准 internal**；唔夠就唔建表、行 runs（唔靜默降級去 PSRAM）。
- 9,600 px 的 6 B 表 57.6 KB；`flat_int` 可查位置。
- `apply`（8-bit）／`apply12`（12-bit）／`apply4`（4 子幀一次掃）／`apply_dither`（單子幀）。
- 重疊語義：dst 升序、後寫覆蓋先寫；唔可以按 write 分組（會改畫面語義）。
- 快取（統一字典）：`/data/cache/layout_<mode_id:04x>.ncst`（`NCLAYOUT` **ver 5**）；字典
  `LAYOUT` entry（`id=mode_id`、`source_fp=content key`、`payload_ver=5`）＋`MODE` metadata
  entry（attrs：name_id／mapping_id／assets_hash／layout_key）。content key 由**完整內容**
  （mode hash＋map hash＋px＋assets hash＋ver 5＋NCE runtime 值數；**冇 `assets_gen`**）計，
  存 header／字典，**唔再係檔名**；內容變 → 同一個 mode id 檔覆寫（唔會累積 content-key 檔）。
  Save 係 atomic（tmp→rename）；開機／切 mode 缺檔重建；cleanup（失效／刪 mode）＋LRU
  （動態總預算＝FAT 剩餘＋現有 layout cache−96 KB）刪檔後 `forget_file` → manifest DEL，
  並移除 dictionary `LAYOUT` entry；`NETCORE_PIXEL_LAYOUT_CACHE_FILE_KB=0`＝8 MB 實務上限
  （唔係 32 KB）。細節見 [`docs/03_notes/cache-files.md`](docs/03_notes/cache-files.md) §2.8／§4
  同 [`docs/03_notes/cache-dictionary.md`](docs/03_notes/cache-dictionary.md) §7。

### 10.4 I80 波形合成（Task 6，已接 production）

- 舊：每條 lane `wave_pack` 成 packed bitstream（16×600：16×5,400 B），再 `merge8` 轉置。
- 新：`nc_px_codec_pack_bus()` 每顆即時取 lane 位元組 → 8×8 SWAR 轉置 → 逐 tick 寫 bus word。
- 8-bit／無抖動：廣播快路徑；有 dither：完整轉置。
- **1 lane／8-bit 例外**：逐 tick 廣播比舊 `merge8` 慢，所以用
  `nc_px_codec_wave_frame()` 的 LUT memcpy（64 px：840 → 139–165 µs）。
- 實測（ESP32-S3、EffectPerf）：9,600 px 24,018 → **6,365 µs（3.77×）**；
  2,400 px 4,765 → **1,166 µs（4.09×）**；`bus_ok=1`。
- 16-lane × 16-bit 實機仍未做（冇板）；bench 係同一份 C 在板上跑。
- **pipeline 冇固定 32 上限**：aprog／frame 按 naprog 動態配置（40 個效果真機驗證）。
- **playlist 預建**：`registry.list` 次序預測下一個 mode，播放時預建 layout＋flat；
  切換 swap 實測 **246 µs**（原本 rebuild 40–150 ms）。
- **MSC 預設 0**：`nc4.links[].msc=1` 會把 FAT 交畀 USB host，之後上傳／刪檔全部
  `err_busy`。recovery：`CONFIG_NETCORE_USB_MSC_FORCE_OFF=y` 臨時唔交碟。
- **I80 只有自家直驅實作**（2026-12-22：esp_lcd 路完全移除；`nc_i80_drv.c` 已刪，
  `CONFIG_NETCORE_PIXEL_I80_DIRECT` Kconfig 亦刪）：`nc_i80_drv_direct.c` 直接寫
  LCD_CAM（`hal/lcd_ll.h`＋AHB GDMA），只 route 真正用到的 lane（Matrix 只需 GPIO14
  一支）。同一個 driver 兼顧 LED lane 同 LCD 面板：`nc_i80_drv_submit_cmd(slot,
  lcd_cmd, bytes)`、**`nc_i80_drv_tx_param(lcd_cmd, params, n)`**（cmd phase＋可選
  params，n=0 純命令；sync 等 slot done）、`cmd_bits`、DC 四段電平、CS；`wr`／`dc`／
  `cs` 全部可選（≥0 才 route）。`tft_bus_i80` 已解 DIRECT gate，面板 backend 都行直驅。
  面板**仍未上真 I80 面板**（host i80_backend_test 22/22；LED 真機經 I80 已驗，見
  status §7.888）。見 [`pixel-i80-pin-schema.md`](docs/03_notes/pixel-i80-pin-schema.md) §8.4。
- 16-bit 高位 byte 用 store（唔用 OR），否則 lane 變暗會殘留。
- **每一步的歷史（含失敗實驗與數字）見
  [`docs/04_evolution/pixel-evolution.md`](docs/04_evolution/pixel-evolution.md)**；
  本節只講現況。

### 10.4b RMT（單線歸零碼；2026-12-03）

- 分層同 I80 一樣：`driver/drv_rmt` 只管 channel／tick／記憶體／encoder／完成；
  `render_task/nc_pixel_backend_rmt.c` 才是「WS2812 應用」（波形、reset、環）。
- `drv_rmt` 對外係通用 RMT：`nc_rmt_drv_set_bits(bit0,bit1,msb)` ＋
  `submit_bytes()`／`submit_symbols()`（copy encoder）＋ `slot_done()`；
  driver 唔知 WS2812／IR／DShot 的分別。
- **IDF v6.1.1 的 API 同舊版好唔同**：冇 `rmt_config_t`／`rmt_item32_t`；要
  `rmt_new_tx_channel()` ＋ `rmt_new_bytes_encoder()`／`rmt_new_copy_encoder()`
  ＋ `rmt_transmit()`，完成由 `on_trans_done` 回呼通知。`rmt_transmit` 明文
  要求 payload 在 **internal RAM**（唔可以靜默放 PSRAM）。
- 時序：`driver.json` 的 `timing`（`clk_hz`／`bit_cells`／`t0h`／`t1h`）換成
  RMT tick（40 MHz＝25 ns；0.4／0.8 µs＝16／32 tick，bit 週期 48 tick）。
- **reset 唔寫入波形**：bytes encoder 送完保持 `eot_level=0`（低），而 render 節拍
  20 ms（4 子幀 5 ms）遠大於 50 µs。後端只做兩件事：上一幀未送完唔准排隊
  （`busy_drop`）、距上一幀送完 < reset 唔交（`gap_drop`）—— 排隊會令兩幀之間
  冇 low gap，燈鏈會當成同一幀。
- 一條 RMT 通道＝一條 lane。腳位在 `hardware.json` 的 `RMT.list[]`
  （`gpio`／`mode`／`dma`；schema 由 2026-11-27 大表已有 `rmt0..7`）。
  裝置用**定案形狀** `LED_WS2812.list[].bus={type:"rmt",index:N}` 引用
  （一個通道一條線，`list` 只可以 1 項）；`CONFIG_NETCORE_PIXEL_RMT_PIN`
  只係未型別化 project 的過渡。形狀全文見
  [`driver-config.md`](docs/02_guides/driver-config.md) §1.5。
- **`dma` 係模式開關，唔係分配**：GDMA 通道／descriptor／緩衝由 IDF 喺
  `rmt_new_tx_channel()` 動態攞（同 i80 共用同一個 AHB GDMA 池：S3 5 對 TX／RX）。
  **2026-12-03 起唔使喺 wiring 寫 `dma`**：driver 按「一幀幾多 symbol」（bytes × 8）
  自動決定——≤ 48（通道自己的 RAM）就 no-DMA、唔佔 GDMA；更大才攞 GDMA，攞唔到
  明示降級（W＋照跑）。wiring 的 `dma` 只留做 escape hatch（0／1 強制）。
- **成本**：600 px 一幀 ≈ 17.3 ms（800 kHz 歸零碼），50 fps 只剩 2.7 ms 餘裕；
  9,600 px 要 288 ms —— RMT 係小鏈直路，大畫面仍然用 I80。開後端
  （`CONFIG_NETCORE_PIXEL_RMT=y`）令 Matrix image **+21,008 B**（esp_driver_rmt）。
- `drv_spi_led` 同日改名 **`drv_spi`**：同 I80 一樣，driver 通用；
  「用 SPI 推 WS2801／APA102」係 `nc_pixel_backend_spi.c` 的應用決定。

### 10.5 抖動

- `CONFIG_NETCORE_PIXEL_DITHER=0`、`DITHER_BITS=8` 預設：8-bit 直出。
- 4 子幀只用於 2,400 px（16×150）＋子幀率 ≥200 Hz；9,600 px 用單子幀。
- `apply4` 一次掃 4 份；production 逐子幀 `apply_dither`。
- **點開、要改幾多處、推導公式同物理上限**（`subframes / interval_ms / ring_slots / px/lane`
  四個數要一致，錯咗唔會響）→ [`03_notes/pixel-subframe-modes.md`](docs/03_notes/pixel-subframe-modes.md)。
- 環的取格政策：多子幀＝逐格 FIFO（背壓，四格全部送）、單子幀＝最新優先；
  見 [`pixel-ring-flow.md`](docs/03_notes/pixel-ring-flow.md) §2.3。

### 10.5b FPS 穩定度（時間緩衝）

- 節拍**仍然由 `esp_timer_start_periodic(frame_interval_ms)` 控制**；唔會追趕、唔改週期。
- `nc_fps_clock`：早完成存 slack、遲到由 slack 吸收；上限
  `CONFIG_NETCORE_PIXEL_SLACK_MS`（預設 50 ms，**初始全滿**）。
- 長期 `overrun` → 改效果或降 FPS，**唔好加大 cap**。
- 量測：`0xF081` → `0xF082`（`avg/sd/min/max/bad/slack/catchup/overrun/hist`）。
- 工具：`tools/fps_trace.py`（快測）、`fps_drift.py`（ppm）、
  `fps_longrun.py`（小時級）、`fps_night.sh`（一鍵）。
- 指南：`docs/02_guides/fps-stability.md`；整合報告：
  `docs/00_pm/fps-report-2026-11-25.md`。

### 10.6 相關指令

- `0xF060 MATRIX`：生產者 stats／effect／dither／color／gain／fps／zone…
- `0xF061 RENDER`：輸出層 stats（wave＋push；tests 映像）
- `0xF06B SHOWFRAME`：live frame hex（檔案驅動 show）
- `0xF079 PIXDIAG`：pixel 記憶體／配置
- `0xF077 LAYOUTBENCH`：配對＋I80 合成量測（EffectPerf）

### 10.7 2026-12-22 分層／NCE 現況（最新）

- **分層定案**（全文 [`file-placement.md`](docs/03_notes/file-placement.md)）：
  - `components/driver/drv_*`＝ESP32 內建周邊／匯流排（drv_i80／drv_spi／drv_rmt／drv_uart／drv_usb／drv_sd／drv_i2c／drv_pwm）；
  - `components/exdriver/drv_*`＝外部硬件 device driver（drv_ws2812／drv_apa102／drv_pca9685／drv_enc）；
  - `components/sw/pixel/`＝共用 codec base（format table／dither／lane order）＋環／engine／layout；`components/sw/effects/`＝效果；`components/sw/plugin/`＝.nce 解碼＋WAMR；`components/sw/tft/`＝panel layer。
  - `render_task` 掌握所有渲染（PCA9685 lane 都經佢）；`drv_i2c` async submit 只係 transport（唔另開渲染 task）。
- **NCE（`.nce` 效果）**：`modules/effects/<name>_effects/`（WAT → `ncm_build.py`）→ `/pixel/effects/*.nce`；
  `dvd_effects`（W×H／speed／jitter／brightness）＝ example。runtime（`sw/plugin`＋`sys/ncm`＋`ncm_boot`＋WAMR）
  **已入 release**（2026-12-22；`--tests` 只多測試指令／lab）。
  上載／改檔 → **reboot**（鐵律 13）；`example/matrix-dvd8/upload.py` 示範安全流程。
- 已刪：`EffectPerf`／`ModeTest` projects（`effect_bench` component 仍在 `modules/lab/components/`；
  CMake 要 project 名含 EffectPerf 才加入）。

---

## 11. 緩衝與記憶體

### 11.1 `nc_buf`：全專案唯一緩衝工具

- 一個工具：N 個等長格＋每格狀態；「在哪個記憶體」（S／P／DMA）同「是否串流」係參數。
- 三條鐵律：
  1. **開機一次要齊**：所有 buffer 開機建立，格數／格大小定死。
  2. **永不釋放**：冇 destroy；runtime buffer 例外，可用 `release()`。
  3. **執行期只切不租**：只可在預留 arena 內 carve，唔准向 heap 要。
- 代價：執行期唔可以加大 buffer；要加大就改宣告＋重開機。
- 詳細：`docs/03_notes/buffers.md`（C1–C11 契約）。

### 11.2 internal vs PSRAM（預設政策）

| 東西 | 位置 | 原因 |
|---|---|---|
| 環（i80.prd） | PSRAM（大 px） | 容量；DMA 讀取前會 msync |
| 效果值流／canvas | PSRAM | 9,600 px × 4 B／8 B |
| 6 B 配對表 | **internal only** | PSRAM 版慢過 runs（實測） |
| I80 DMA 槽 | internal（≤48 KB 時） | DMA 需要 |
| 回覆幀／parser | internal | 細、熱 |
| 任務 stack | internal | FreeRTOS |

- 不要靜默 fallback；policy 寫在 Kconfig／project defaults。
- `status sys` 的 `h_int`／`h_dma`／`h_ps` 看剩餘；`status mem` 看 buffer 帳。
- 9,600 px 的環 3 槽 ≈ 115 KB；16×600 I80 一槽 86.8 KB。
- **flat 表（6 B/px）一律 PSRAM**（`nc_px_layout_flatify()` 預設）；current＋next 兩張
  ≈115 KB。internal 只做功能緩衝（chunk 預取，Kconfig 預設關）。
- 開機 scan 入 RAM 的是 **map 定義**（共用、~30 KB），唔係每個 mode 的 flat 表。

### 11.3 常見 OOM／爆棧

- Decode handler stack 3,072 B：大 JSON／暫存用 static／heap。
- `0xF077` 一次過量 9,600 px × 4 通道會 OOM（entry 記憶體）——用 2,400 px。
- 全尺寸值流＋9,600 entry 一次過量會 OOM（≈2.4 MB > 2 MB PSRAM）——分兩段量。
- PSRAM 2 MB 的板：唔好同時開太大 canvas／packed／entry。

---

## 12. 測試與量測

### 12.1 Host 測試（唔需要板）

```bash
bash tools/hosttest/run_all.sh
```

- **49 支**（權威清單＝`tools/hosttest/run_all.sh` 的 `TESTS` 變數；改測試請改那裡，
  唔好在此重抄一份；2026-12-23 數）。全部 `-Wall -Wextra -Werror`；失敗先修，唔好選擇性跑。
- ⚠ 數字要講清楚：`tools/hosttest/*/run.sh` 有 **53 支**，`run_all.sh` 跑 **49 支**；
  其餘 4 支係**量測 bench**（`gamma_bench`、`program_bench`、`pxMap_bench`、`sin_bench`），
  唔係正確性測試，所以唔入 run_all。講「49/49」係指 run_all；總數係 53 支，兩者唔好混。
- `run_all.sh` 另外會先跑 Python gates：state keys／state budget／**status 分頁**／panel／ui_spec／baseline。

### 12.2 上板 smoke test

```bash
python3 tools/nc4.py --port <PORT> status sys
python3 tools/nc4.py --port <PORT> status tasks
python3 tools/nc4.py --port <PORT> status mem
```

- `render`／`pixel_encode_task`／`pixel_paint_task`／`pixel_effect_task`：
  `level=4`、`started=1`、`running=1`。
- `status sys`：`rst` 不應該係 4（panic）；`up_s` 穩定。
- 有 tests 映像才可用 `0xF061`；`0xF077`／`0xF065` 要一個 build 咗 `effect_bench` 嘅 project（舊 EffectPerf 已刪）。

### 12.3 量測原則

- 同一塊板、同一時段、同一 workload；checksum／`bus_ok` 要一致。
- 取 min／median；reps 要寫出來。
- 用物理上限做參考線（例如 16×600 線路 18 ms），唔好只看 relative。
- Host x86 數字只代表相對成本，唔可以外推 S3。
- 量測腳本：`tools/layout_bench.py`（通用）、`tools/effect_bench.py`、
  `tools/bench/cpu_tasks.py`（每任務 CPU%）、`tools/bench/page_sizes.py`（頁大小成本）、`tools/bench/`；
  一次性 lab：`modules/lab/i80_pack_lab/run_ab.py`。
- 每任務 CPU：要量測映像（project sdkconfig 開 `CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS=y`；舊 ModeTest 已刪）；
  分母用所有任務 delta 的總和（含 IDLE0／IDLE1＝兩核容量），唔好用 `rt_us`。

### 12.4 已驗證基準（2026-11-24）

| 項目 | 數字 |
|---|---:|
| 9,600 px 配對（500 組，6 B 表） | 2,954 µs（舊 runs 3,745） |
| 9,600 px 完全隨機（9,598 段） | 3,007 µs（舊 11,950） |
| 每粒燈一個 group（9,600 job） | 3,009 µs（舊 19,025，6.32×） |
| 16×600 I80 合成（新） | 6,365 µs（舊 24,018，3.77×） |
| 64 px、1 lane encode | 139–165 µs（舊 357） |
| 2,400 px × 4 子幀 | apply4 0.95 ms／視覺幀；CPU 6.3 ms |

> 呢啲數字會變；以 `status.md` 最新一節為準。

---

## 13. 常見故障排查

| 症狀 | 最可能原因 | 處理 |
|---|---|---|
| `No serial data received`（esptool） | app 跑 TinyUSB，esptool 入唔到 download | 用 OTA；或 BOOT＋插電入 ROM |
| `status` 冇回覆 | port 錯／app 未起／USJ vs CDC | `ls /dev/cu.usbmodem*`；等 2 s；試另一個 port |
| port busy | 另一程式（monitor／screen／WebMaster）佔住 | 關掉；`make.py ports` 看空閒 |
| OTA `err_begin_partition_conflict` | 上次中斷，state=writing | `tools/ota.py --abort` |
| 板重啟、`rst=4` | panic（爆棧／assert／heap） | 看 log；`CONSOLE_NONE` 冇 backtrace，改用 USJ console build |
| `rst=6` | task WDT（卡住 >5 s） | 找哪個 loop 卡住；`status tasks`。2026-11-30 實測：decode0 持續忙（bridge 轉寄 4 KB 洪水）令 **IDLE0 冇機會餵 WDT** → 已修（每 256 輪 `vTaskDelay(1)`，commit `2886e5b`） |
| 板子**完全唔答**（port 仍在） | decode 被長期阻塞／WDT 後 USJ 卡住（2026-11-30 撞過 90 s） | `esptool --before default_reset --after hard_reset --no-stub chip_id`（USJ 的 RTS hard reset），唔使 BOOT／唔使重燒 |
| pixel 任務 `level=-1` | `/data/config/tasks.json` 舊／未加 pixel 四任務 entry | 編輯 `/data/config/tasks.json`（`level: 4`、affinity 非 `[0,0]`）；或 `fs_format` 重 seed（alias 已可讀舊名）。**build 前** `ports/.../tasks.json` 設 -2 → task 根本冇編入（`status tasks` 見唔到）；-1 = 已編入但 runtime 關閉 |
| 上載 `/pixel` 後 `rst=4`／`plan 冇有效 job` | tests 映像 pixel 指紋 auto-reload 同 NCE 搶佔 | 上載完 reboot；`example/matrix-dvd8/upload.py` 先清 `.nce`→reboot→上載→reboot（鐵律 13） |
| 板起但唔點燈 | render 未跑／腳位錯／I80 未 enable | `status tasks`、`0xF061`、hardware config |
| 換 project 後行為舊 | `/data` 仍是舊 preset | `fs_format`；確認 `status tasks` |
| 改了 sdkconfig 冇效 | build dir 的 sdkconfig 已存在 | `make.py build ... --fresh` |
| **OTA 後板子完全冇 USB、燈全黑** | build 重用舊 build dir 的 sdkconfig（例：`ESP_MAIN_TASK_STACK_SIZE` 仍 3,072 → main task 爆棧 reboot loop；正常開機高水位 4,980 B） | `--fresh` 重建再推；image size 差幾十 B 唔代表 config 一樣 |
| 建置 target 不符 | 殘留 `firmware/sdkconfig` | `make.py clean` 或刪舊檔 |
| 0xF077 任何 variant 都 panic | decode stack 爆（j[1200]） | 大 buffer 改 static（已修，見 §1 鐵律 8） |
| OTA 後 image 冇變 | 推錯 `.bin`（tests/release 同名） | 確認 `artifacts/<board>__<project>.bin` 時間／hash |
| **用 esptool 直接 flash 之後板子冇 log、唔起**（S3 USB-Serial/JTAG 板） | USJ 的 RTS reset **唔會重新取 boot 腳位** → 晶片停喺 download mode | 用 `tools/flash.sh`（尾段已 `--after watchdog-reset`），或 `python -m esptool … --after watchdog-reset`；拔插電亦得 |
| `/Volumes/NC-*` 看到但寫入失敗 | FAT 由 host 掛住，device 未接管 | `nc4_file.py claim` 或 release |
| 9,600 px 量測 OOM | entry／值流太大 | 用 2,400 px 或分兩段量 |
| **display 任務 level=4 但 `status display.en=0`**／log `安全模式：跳過 display` | boot guard 連續 3 次早崩（常見：main task 3,072 B 爆棧；display on_start 要跑 LVGL／字型／cJSON） | project `sdkconfig.defaults` 加 `CONFIG_ESP_MAIN_TASK_STACK_SIZE=8192`；正常開機 20 s 後 guard 自動清 |
| **log `panel <ID> 唔存在：冇有效 cache /data/cache/tft.ncst`** | **冇 fallback**：來源同 cache 都冇該 profile（`/data/tft/<ID>.json` 唔存在且 cache 冇）；或 active 來源解析失敗／太大（>16 KB）／讀唔到（壞來源會丟 entry、明示失敗）；或 `TFT.profile` 打錯檔名 | 睇 log；`python3 tools/panel_check.py`；`python3 tools/panel_use.py --port <PORT> --profile <ID>` 上傳來源（reboot boot 自動打包 cache）；project seed 放 `ports/project/<chip>/<board>/data/tft/<ID>.json` 再 build；檢查 FAT `/data/tft/` 同 `/data/cache/tft.ncst`（`python3 tools/cache_admin.py /cache/tft.ncst`）；NC4 FILE 用 `/tft/<ID>.json` |
| **`panel_use.py` claim 回 `FAIL file_mode=1 mode=app (switch failed)`** | 板已經喺 `storage.mode=app`（之前寫入／reboot 後）；再送 `file_mode=1` 會 switch failed；**寫入本身唔需要再 claim**（`file_mode` 已 1） | 已修（`00c7f3bf`）：`_claim_fat()` 見 `mode=app` 就當已接管、照寫；手動 script 見 `mode=app` 可直接寫，唔好當 claim 失敗＝寫唔到 |
| **改完 `TFT.profile` 開機仍舊型號／新 JSON 冇效** | 新來源未上傳／未 reboot；或 `driver.json` 未更新；或上傳錯檔名（`TFT.profile` 同檔名要一樣）；或切換去未 cache 且冇來源嘅 profile | 用 `panel_use.py`；`status display` 核 `panel`／`src=cache`；改咗 `/data/tft/<ID>.json` 要 reboot 等 boot 比 CRC rebuild cache entry；FAT `/data/tft/` 對檔名 |
| **刪咗 `/data/tft/<ID>.json` 但仲開到機／仲切換到** | **正常**：cache 記住全部見過嘅 profile；有 cache 之後刪來源照 boot（`src=cache`） | 唔要個 profile 就清 cache（刪 `/data/cache/tft.ncst` 再 reboot；或 cache_admin／WebMaster）或唔再切換去佢；要換內容就重新上傳來源再 reboot |
| **`/data/cache/tft.ncst` 壞／唔見** | boot 由 `/data/tft/*.json` 重打包；來源都冇 → `panel <ID> 唔存在`（明示） | 睇 boot log `cache rebuilt`；`python3 tools/cache_admin.py /cache/tft.ncst`；放返來源（project seed／`panel_use.py`）再 reboot；唔會 fallback 內嵌 |
| **NC4 FILE 上傳 panel／driver 但唔生效** | `nc4_file.py` remote 路徑以 FAT 根 `/data` 為基準：寫 `/data/tft/X.json` 會落 FAT 的 `/data/data/tft/` | NC4 FILE 用 `/tft/X.json`、`/config/driver.json`；USB MSC／WebMaster 用 `/data/...`；cache 檔係 `/cache/tft.ncst`；`panel_use.py` 已處理 |
| **開機後 `/data/tft/` 冇 seed 檔** | project `data/tft/` 冇放該型號（或已移除）；或型號只喺 `ports/TFT/`；或刪咗檔未 reboot | 放 `ports/project/<chip>/<board>/data/tft/<ID>.json` rebuild（每次開機缺檔補回）；或 `panel_use.py` 上傳；刪咗檔 reboot 會自動 seed 返；**cache 有該 profile 就照 boot** |
| 開機 log **`init_variant=N 但 panel ... 只有 0..M 層 variants`**（`status display.last_err` 見「超出 panel 層數」） | `TFT.init_variant` 大過 descriptor 的 `variants` 層數（冇 `variants` 只准 0；ST7789 0–3） | 改 `init_variant`；`python3 tools/panel_check.py` |
| **`transport 同 backend 唔配`**／`lanes 同 backend 唔配` | descriptor 寫錯介面（例 QSPI descriptor 但 wiring 係 1-line + DC） | 修 FAT `/data/tft/<ID>.json`（來源 `ports/TFT/<ID>.json`）或 `wiring.json`；renderer 故意拒絕，避免靜默錯協議 |
| **`status`／`nc4.py` 冇回覆但板活住** | 2026-12 FF 廣播政策：STATUS_GET 廣播預設 **DROP**（只有 0x100D 等例外） | 用單播 `--addr 0x<CID>`（例 `--addr 0x9830`） |

---

## 14. AI 工作流程（照這個做）

### 14.1 開工前

> **先跑 `python3 tools/tenv.py brief`**（§0.6）：它講這台機的 IDF／板／image 同邊條
> lane 跑得。下面第 6 步的 `make.py ports` 只是其中一項事實；`blocked` lane 唔可以當跑得。

1. 讀 **`AGENTS.md`（本文件）**。
2. 讀相關計劃：`docs/00_pm/pixel-tiers-plan.md`／`roadmap.md`／`next-steps.md`。
3. 讀 `docs/00_pm/status.md` 索引＋最後一頁最新一節，確認「現在點」。
4. `git status`／`git log -5`；確認工作樹乾淨、冇未 commit 的他人的改動。
5. 找出「這件事的權威文件」：協議→`commands.md`；設計→`03_notes/`；操作→`02_guides/`。
6. 有板就 `python3 make.py ports`；冇板就明講「未上板」。

### 14.2 改動時

- 先寫／改測試（host）再改實作，或至少同步加測試。
- 保持語義：zero-copy、dst 升序、後寫覆蓋、唔靜默降級。
- 改 header 後跑全套 host test（harness 會強制重建）。
- 改 production 路徑前，先確認有冇 bench／host 覆蓋。
- 大 buffer 唔好放 decode stack。

### 14.3 驗證

> 先 `python3 tools/tenv.py brief`；plan 說 `blocked`／`unknown` 的 lane **唔可以當驗證過**。
> 回報時貼 `python3 tools/tenv.py stamp`。

1. `bash tools/hosttest/run_all.sh` → 49/49。
2. `make.py build ...` → rc=0。
3. `tools/ota.py` → 推上板（唔使 BOOT）。
4. `status sys`／`status tasks`／相關 0xF0xx → 數字＋正確性閘門。
5. 冇板／未量 → 文件寫「未量」，唔好寫「應該」。
6. 交收前可跑 `python3 tools/verify_checks.py ...`，再開 `docs/00_pm/verify.html`
   匯入 JSON 逐項剔；自動項之外只有「睇燈」「匯出」兩項要人做。

### 14.4 收尾

1. 更新計劃 checkbox 與 `docs/00_pm/status.md` 最後一頁（新 §7.x；`status_pages.py index` → `check`）。
2. 需要時更新 `03_notes/`（設計）／`commands.md`（協議）。
3. `git diff --check`；確認冇 artifact。
4. Commit（繁中 message，講為什麼＋數字）。
5. **唔好 push**，除非用家明講。

### 14.5 Definition of Done

- [ ] 功能／修正符合原 Task 的驗收條件。
- [ ] Host tests 全綠（49/49）。
- [ ] 目標 board／project 建置成功。
- [ ] 有上板驗證（或明确標示未上板）。
- [ ] 逐 byte／checksum 類正確性閘門有過。
- [ ] 計劃／status／相關 note 已更新。
- [ ] 冇未處理的 warning、冇靜默降級。
- [ ] Commit 完成（未 push）。

---

## 15. 快速命令卡

```bash
# 測試環境（每台機唔同；先睇這個）
python3 tools/tenv.py brief
python3 tools/tenv.py plan -v
python3 tools/tenv.py stamp

# 找板／建置
python3 make.py doctor
python3 make.py ports
python3 make.py projects
IDF_PATH=$HOME/esp/esp-idf python3 make.py build ESP32-S3-Matrix

# 日常更新（OTA；唔使 BOOT）
python3 tools/ota.py --port /dev/cu.usbmodemXXXX \
    artifacts/<board>__<project>.bin

# OTA 失敗
python3 tools/ota.py --port /dev/cu.usbmodemXXXX --abort

# 板上狀態
python3 tools/nc4.py --port /dev/cu.usbmodemXXXX status sys
python3 tools/nc4.py --port /dev/cu.usbmodemXXXX status tasks
python3 tools/nc4.py --port /dev/cu.usbmodemXXXX status mem
python3 tools/nc4.py --port /dev/cu.usbmodemXXXX reboot

# 重 seed config（會清 /data）
python3 tools/nc4_file.py --port /dev/cu.usbmodemXXXX \
    set '{"System":{"fs_format":1}}' 1
python3 tools/nc4.py --port /dev/cu.usbmodemXXXX reboot

# Host 測試
bash tools/hosttest/run_all.sh

# UI 設計（預設讀 firmware/components/ui/lvgl/＝firmware 正式 snapshot；data only，runtime 喺 tasks/lvgl_task；工具工作區用 --ui-dir web_tools/ui_design）
python3 tools/ui_spec.py check
python3 tools/ui_spec.py check-baseline
python3 tools/ui_spec.py check --ui-dir web_tools/ui_design

# 驗收清單（自動跑命令類項目；網頁 docs/00_pm/verify.html 匯入 JSON）
python3 tools/verify_checks.py --port /dev/cu.usbmodemXXXX \
    --board <board> --mode 1 --no-build      # 舊 16lane project 已刪；有需要自行指定 project

# 測試台（人手逐項：送出 → 觀察 → 交接；計劃在 web_tools/testplans/）
./web_tools/web.sh --no-open
# 開 http://127.0.0.1:8011/#test

# 量測（舊 EffectPerf project 已刪；要自建 project 先 build 到 effect_bench）
# python3 modules/lab/i80_pack_lab/run_ab.py --port /dev/cu.usbmodemXXXX --px 9600 --variant 17 --reps 8
# python3 tools/layout_bench.py --port /dev/cu.usbmodemXXXX --px 9600 --all

# 每任務 CPU（量測映像；10 s 窗口；加 --enc-delta 2 --enc-every-ms 30 模擬滾動）
python3 tools/bench/cpu_tasks.py --port /dev/cu.usbmodemXXXX --addr 0x9830 --seconds 10
# 頁大小分佈／每種大小的 stage/out（status pages）
python3 tools/bench/page_sizes.py --port /dev/cu.usbmodemXXXX --addr 0x9830 --seconds 20

# Recovery（OTA 都做唔到才用）
# 拔 USB → 按住 BOOT → 插 USB → 2–3 s 後放開 → 用 ROM port
IDF_PATH=$HOME/esp/esp-idf python3 make.py flash ESP32-S3-Matrix \
    --port /dev/cu.usbmodem111401 --full
```

---

## 16. 文件權威順序

1. **程式碼＋實測**（`firmware/`、`tools/`、上板 log／`status`）
2. **`docs/00_pm/status.md`**（分頁索引；最新快照）
3. **`docs/01_protocol/`**（協議契約）
4. **`docs/02_guides/`**（操作）
5. **`docs/03_notes/`**（設計理由：現況機制）
6. **`docs/04_evolution/`**（歷史：點行到呢度；數字只作導航，現況仍以 status 為準）
7. 舊 handoff／night report（歷史；結論已併入 status）

衝突時：**程式碼＋最新量測 > status > protocol／guides > notes > evolution > 舊文件**。發現文件過期，順手修正並在
commit message 說明。

> **Cache 系統特例**：cache 嘅**權威**係
> [`docs/03_notes/cache-files.md`](docs/03_notes/cache-files.md)（設計＋現況＋操作＋failure＋debt＋tests）
> ＋ [`docs/03_notes/cache-dictionary.md`](docs/03_notes/cache-dictionary.md)（NCDICT v1／owner contract）；
> `status.md` §7.770–§7.779 係**過程記錄**（2026-12-14～15 `.ncc` 年代／中間狀態），唔可以用嚟判斷
> 現況；本輪（統一 dictionary）最終驗證數字見 `status.md` §7.780–§7.784。舊 final v2 設計
> [`docs/00_pm/px-cache-plan.md`](docs/00_pm/px-cache-plan.md) 已標歷史；更舊 plan 在
> [`docs/04_evolution/cache-plan-history.md`](docs/04_evolution/cache-plan-history.md)（歷史，唔好照做）。

---


## 17. 這份文件的維護

- 新增／改變鐵律、建置／OTA 流程、板子清單、指令域 → 改這份；**只講現況**。
- **歷史唔好喺 AGENTS 重複**（2026-12-22 用家定案）：每步記錄／舊更新已經喺
  [`docs/00_pm/status.md`](docs/00_pm/status.md) 分頁（§7.1–§7.9xx）＋ git。
  AGENTS 唔另開 history 文件，亦唔再累積「最新更新」堆疊。
- 每次改完：更新頂部「最後更新」；如果係方向／取捨，更新 §0.7。
  如順手加咗 status §：加去 `docs/00_pm/status/page-10.md` 尾 → `python3 tools/status_pages.py index` → `check`。
- 舊 timeline（2026-11-24 → 2026-12-22，原 §17 表格＋尾段 blockquote）已由 AGENTS 移除；
  要查就睇 status 分頁／`git log -- AGENTS.md`。

> **最後一句**：呢個 repo 的默認狀態係「有計劃、有量測、有文件」。
> 你加的每一行 code，最後都要能夠回答三個問題：**為什麼這樣做？點證明它 work？邊份文件記錄了？**
