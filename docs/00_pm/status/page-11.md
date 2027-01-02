# status · 第 11 頁 / 共 11 頁（§7.1001–§7.1003）

> **分頁**：[← 上一頁](page-10.md) · [索引](../status.md) · 最後一頁 →
> **日期**：2026-12-30 – 2026-12-31　｜　**節數**：3　｜　每頁 100 個 §；原封由 `status.md` 切出。

---
<a id="7-1001"></a>

### 7.1001 2026-12-30（sys／status 產品指令搬入 action；release 仍有 15 條 0xF0xx）

**為什麼**：用戶要求「掃描還有多少指令散落在各處，幫我搬回來，除了測試那些；
測試那些刻意不放進主固件」。核對後：`main.c` 的 `s_core_actions[]` 仍有 8 條產品
指令（6 sys＋2 status），`file_action` 仲有 `0x1103 STATUS_SET`；所有非測試產品
handler 應該住 `components/action/`。

**改動**
- 新增 `components/action/sys_action/`（`nc_sys_action.c`＋header＋CMake，table=`sys`，
  `WHOLE_ARCHIVE`）：`0x1002 SLAVE_ANNOUNCE`、`0x1005 SYS_TASK_QUERY`（→`0x1006`）、
  `0x100D IDENTIFY_REQ`（→`0x100E`）、`0x100E IDENTIFY_RSP`、`0x100F REBOOT`、
  `0x1016 SET_MASTER`。discovery 靜態狀態／FF 節流／廣播規則（EXEC_SILENT／REPLY）一齊搬；
  main 只保留 `nc_sys_action_set_cid()`、`nc_sys_action_announce()` 兩個呼叫點，
  同強定義 `nc_sys_action_apply_master()`（sys_action 以 weak symbol 叫，decoder 表住 main）。
- 新增 `components/action/status_action/`（`nc_status_action.c`＋header＋CMake，
  table=`status`）：`0x1101 STATUS_GET`（全部分頁／status_put_*）、`0x1103 STATUS_SET`
  （由 file_action 搬入）、`0x1105 ROUTE_GET`；`0x1102`／`0x1104`／`0x1106` 由 handler 發。
  main 的 probe globals 經 weak `nc_status_info_get(nc_status_info_t*)` 每次查詢取快照
  （SD 交 USB／收回、fmt 結果即時反映）；`nc_wifi_json`／display weak symbols 維持弱引用；
  `status_put_cmds` 改讀 `nc_action_all()`（唔再用 main 的 decoder 表）；`NC_HAS_ETH`
  （SOC 能力）喺 component 自己定義，免得 ws／udp 區塊靜靜編掉。
- `file_action`：移除 `0x1103` handler／`j_truthy`；只保留 `0x1104` `ack()` 俾
  `0x200C FILE_MKDIR`（esp 擴充）沿用。`file` 表現時 10 個 handler entry
  （9 條 schema＋MKDIR）。
- `main.c`：刪 `s_core_actions`／`s_core_bcast_rules`／`s_core_action_table`、
  `on_status_get`／`on_route_get`／`on_sys_task_query`／`on_reboot`／`on_set_master`、
  discovery 整段；舊 `0xF001–0xF00D`／`0x181x` 死 defines 清走（只保留 F062 用嘅
  `0xF004` 同 F062 自己）。回覆骨架 `reply_open/reply_send/reply_json` 只剩 PXBENCH 用，
  同 F062 同 gate（`CONFIG_NETCORE_PXBENCH` 或 `NC_TEST_ALLOW_0`），release 唔再編死碼。
- CMake：top-level `_nc_extra_dirs` 加 sys_action／status_action；main `PRIV_REQUIRES`
  加兩個 component；status_action 自己 `REQUIRES`（含 `bus_net`）。
- 文件：`AGENTS.md`（header／目錄樹／§6.3／鐵律 11 release-resident 0xF0xx）、
  `commands.md`（§1 規則／目錄樹、§1.1、§1.2、§2 位置、§3 補 release 0xF0xx 表＋
  漏列 5 條 bench、§4 表／合計註）、`command-matrix.md`（header／summary／P4）、
  `file-placement.md`、`behavior-taxonomy.md`；`nc_test_action.h` 過時註釋更正。

**產品 handler 盤點結果**：`components/action/` 以外已經冇非測試產品 handler
（main 只剩 PXBENCH 0xF062；file_action 只保留 0x1104 ACK helper）。
sys 6＋1 回覆、status 3＋3 回覆；`components/action/` 產品域 component 而家有
file／hw／ota／pixel／sys／status。

**⚠️ release 仍殘留測試域指令（本次冇改任何 gating）**
`NC_ENABLE_TESTS=OFF` 但 `CONFIG_NETCORE_CONTENT=y`＋render/paint task 有 build 時：
- `mode`（`sys/mode/nc_mode_action.c`）：`0xF085`／`0xF086`，無 gate、永遠編；
- `content`（`render_task/nc_px_content_action.c`）：`0xF06D`／`0xF06F`／`0xF087`；
- `pair`（`pixel_paint_task/nc_px_paint_task.c`）：`0xF06B`／`0xF071`／`0xF073`／`0xF075`／
  `0xF079`／`0xF07B`／`0xF07D`／`0xF07F`／`0xF081`／`0xF083`（10 條，同 paint 靜態狀態
  深度耦合）；
- 合計 **15 條**（Matrix release ELF 見到 `mode` 2＋`content` 3＋`pair` 10 張表）；
  冇 content 就 2 條；有 render 冇 paint 就 5 條。
- `0xF062` PXBENCH 係 release 可選：`CONFIG_NETCORE_PXBENCH`（default n）或
  `NC_TEST_ALLOW_0`；repo 未有 project 開 y。
- `0x18xx`：release 0 條；`0x1811`–`0x1813` handler 同 `0x1814` 回覆只喺 `--tests` 的
  `modules/lab/components/test_action`（`0x1814` 由 `bench_report` 發）。
- `EffectPerf`（`0xF065`／`0xF067`／`0xF069`／`0xF077`）只喺 `CONFIG_NETCORE_EFFECT_BENCH=y`＋
  project 名含 EffectPerf；repo 冇 checked-in project。
- **同「測試刻意唔入主固件」有落差**；WebMaster 生產 UI 實際靠 `0xF06B`／`0xF06D`／
  `0xF06F`／`0xF087`／`0xF071`，要清要先搬 lab 或加 gate／改 UI。本次未改測試
  gating，待用戶決定。詳細表見 `commands.md` §3「release 仍會註冊嘅 0xF0xx」。

**驗證**（idf=v6.1.1，Windows 原生 `make.py`，增量）
- `ESP32-S3-Matrix`（render 4＋content）：**ok**、image `0x109470`（31% free）；
  ELF 有 `nc_sys_action_table`／`nc_status_action_table`／`nc_pixel_action_table`，
  `on_reboot`／`on_status_get`／`on_route_get` 都喺新 lib；冇 `s_core_action*`、
  冇 `on_pxbench`／`s_pxbench_table`（release PXBENCH=n）；`file` 10、`sys` 6、
  `status` 3、`mode` 2、`content` 3、`pair` 10 個 entry。
- `ESP32-S3-Mini-Nano`（render=-2）：**ok**、image `0xe74f0`（77% free）。
- `ESP32-S3-Control-Panel-F`（content off）：**ok**、image `0x2756d0`（39% free）；
  ELF 一樣有 sys／status tables。
- `ESP32-P4-ETH`：**失敗**，但錯喺既有 `drv_spi/nc_spi_bus.c:92`（`esp_ptr_external_ram`
  implicit）同 `drv_i80/nc_i80_drv_direct.c`／IDF `lcd_ll.h`；`sys_action`／`status_action`／
  `file_action` 都成功 compile＋archive，同本次改動無關。
- `--tests`：Matrix configure 失敗（`jpeg_bench` REQUIRES `tft`／`player`／`player_task`，
  非 TFT project 冇）；CP-F 用臨時空 `jpeg_bench/include/` 後 compile 到 2493/2499
  （包括 `test_action`＋新 action libs；臨時目錄已刪、無 commit），最後 ELF link 因
  Windows command line 太長 `CreateProcess failed`（既有環境限制）。**因此未完成
  tests 映像連結**；靜態核對 `test_action` 冇 0x1xxx／0x11xx 產品 ID（只有 0xF0xx／
  0x18xx），同新表唔撞；`test_action` 自己 0xF050／0xF02B／0xF02F 重複只影響 `--tests` 組合。
- `bash tools/hosttest/run_all.sh`（WSL）：**48/49 OK**；唯一 FAIL 係既有
  `media_test`（`nc_media.c:430` format-truncation warning）。
- `git diff --check`、`status_pages.py check` OK。**未上真機、未 push**。

---

<a id="7-1002"></a>

### 7.1002 2026-12-31（mode JSON 靜態媒體 tracks：parser／validator 落地；playback runtime 未接）

**為什麼**：用家定案 mode JSON 要可以喺同一個 mode 選定本地 pixel effect、靜態 pixel
`.bin` 流、video 同 audio；三路共用 track 形狀，全部用格數描述，唔喺 JSON 寫
`fps`／`loop`／`start_ms`。`start_frame`＝媒體檔內起點、`delay_frames`＝mode 時間軸
延遲、`frames`＝該路長度；`maxF` 保留原本「每次播放最多格數」意義
（`play_count` 係連播次數，唔係總格數）。

**改動**
- `nc_px_layer.h`：新增 `nc_px_media_track_t`（`file`／`start_frame`／
  `delay_frames`／`frames`）同 `nc_px_audio_track_t`（加 `volume`）；`nc_px_mode_t`
  加 `pixel_tracks[1]`／`video_tracks[1]`／`audio_tracks[4]`、對應 count、
  `audio_limit`（預設 80；track `volume` 預設 100；`file` 上限 127 bytes）。
- `nc_px_layer.c`：parse `pixel`／`video`／`audio` 三個 section 的 `tracks[]`；
  超過 track 上限、負數、`volume`／`limit` >100、空／超長 `file`、`map` 同
  `pixel.tracks` 並存 → 整份 mode `ESP_ERR_INVALID_ARG`；unknown key 照舊 skip。
- `nc_px_layer_scan.c`：含 media tracks 嘅 mode **暫時 fail-closed**（明示 log＋
  rejected）。三個 playback runtime 都未接，唔想 load 完只播 `map`、靜默漏 output。
- 新 spec [`mode-media-tracks.md`](../../03_notes/mode-media-tracks.md)（完整參數表＋
  三路例子＋`start_frame`／`delay_frames`／`frames`／`maxF` 解說＋parser 現況）；
  `mode-catalog.md`、`docs/README.md` 加入口。
- `pxLayer_test`：新增 fixture `mode_tracks.json`＋21 項 tracks checks
  （預設值、上限、`map` 衝突、壞數字、空／過長路徑）。

**未做**
- 三個 playback runtime 未接：pixel `.bin`（0x30xx／raw frame 來源）、video
  （mode→player trigger）、audio（I2S／WAV／混音）；現時亦冇 default project
  齊 TFT＋LED＋audio 硬件。
- 因此 mode loader 暫時 reject 含 tracks 嘅 mode JSON；接好 runtime 後解除，並補
  檔案存在／`start_frame` 越界／`frames` 超檔尾／`maxF` precedence 同 auto queue
  收尾規則。
- 未上真機、未 push。

**驗證**（idf=v6.1.1，Windows 原生 `make.py`）
- `ESP32-S3-Control-Panel-F`：ok，image `0x2756d0`（39% free）；parser 已編入
  `libpixel`（content off）。
- `ESP32-S3-Matrix`：ok，image `0x109af0`（31% free，+1,664 B vs 上次）。
- `bash tools/hosttest/run_all.sh`（WSL）：`pxLayer_test` **ALL PASS**（含新 21 項）；
  全體 48/49，唯一 FAIL 係既有 `media_test`（`nc_media.c:430` format-truncation
  warning，同 §7.1001 一樣，與本次改動無關）。
- `git diff --check`、`status_pages.py check` OK。

> 2026-12-31 後續：§7.1003 已接好三路 playback runtime、移除 media fail-closed gate；
> 本節保留當時「parser 落地、runtime 未接」的狀態。

---

<a id="7-1003"></a>

### 7.1003 2026-12-31（mode JSON 靜態媒體三路 playback runtime：pixel .bin／video range／audio WAV＋生成素材）

**為什麼**：§7.1002 只落 format／parser，loader 仍然 fail-closed，三個播放端未接。
用家要求「直接完成，然後自己做驗證；冇素材就生成簡單素材」。今次補齊現有架構可執行
的 runtime，並生成自制素材做 host 驗證。硬件現實：repo 冇 project 同時開 TFT
player＋LED＋audio；全部 S3 都冇 I2S speaker，所以真機三路同播仍未驗。

**改動**
- **scan**：移除 media fail-closed gate；media-only（冇 `map`、只有 tracks）mode 接受；
  完全冇 `map` 又冇 media 仍然拒絕。
- **pixel**：`nc_px_mode_steps*()` 計 media 長度（`delay+frames`，pixel `frames=0` 由檔長度，
  65535 clamp）；paint 可讀 raw `.bin`（`start_frame`／delay／frames／EOF／黑格／mode
  tag）或 video／audio-only 黑格，按 `frame_interval_ms` pacing；map＋video／audio 照行
  layout；pixel track 原樣輸出（唔做 white mix）。
- **video**：新 `nc_player_play_track(file,start_frame,frames_mode,frame_ms)`；AVI chunks
  skip、JPEG seq offset、RAW seek；`start_frame` 越界 async error、超長 clamp；stop 改
  seq 式，換場 stop→即 enqueue 下一條 track；status 加 `start`。修好既有
  `nc_media.c` format-truncation warning，`media_test` 可過。
- **audio**：新 `sw/audio`（WAV 44.1 kHz／16-bit PCM stereo＋mono upmix、最多 4 軌混音、
  soft limiter、delay／frames／volume／limit、timeline）＋ `tasks/audio_task`（I2S 或
  明示 null sink）；Kconfig `NETCORE_AUDIO` default n（opt-in）。已入 top-level
  CMake `_nc_extra_dirs`／task 清單；project 要自行開 Kconfig＋tasks.json entry。
- **orchestration**：新 `nc_mode_media`＋content tick 單一 context：token 變才 start
  新 video／audio；video 等 observed step 到 `delay_frames`；mode end／pause／stop／
  fallback 收 session；start 時 copy track（reload free 安全）；media pacing 防 video
  delay／audio 牆鐘失步。
- **生成素材**：`example/mode-media/`（8×8 RGBW 32 格 `.bin`、160×120 10 fps 8 格
  `.avi`、44.1 kHz／16-bit stereo 1 s `.wav`、一個三路 mode JSON；`generate.py` 可重建）。
- **tests**：`pxLayer_test` 148 PASS；`media_test` AVI skip／range；新
  `modeMedia_test`（orchestration 契約＋example parser／geometry／video range／WAV
  header／scan）+ `audio_test`（5940 checks；ASan／UBSan 亦過）；兩支已加入
  `run_all.sh`。
- **文件**：[`mode-media-tracks.md`](../../03_notes/mode-media-tracks.md) §4.1／§4.2／§5／§6／§8
  更新；`mode-catalog.md` §10、`docs/README.md`、`example/README.md`、`sw/audio/README.md`。

**語義（runtime 定案）**
- mode 長度＝`max(效果自然長度, media 各 track 的 delay_frames+frames)`，再套原本
  `maxF` 規則（`maxF>0`：natural 較短跟 natural，否則 maxF）；steps 上限 65535。
- `frames` 以 mode 格計；video source frames＝`ceil(frames×frame_ms×fps/1000)` 再 clamp；
  audio samples＝`floor(frames×frame_ms×44100/1000)`；pixel 1:1；`start_frame` 用媒體
  自己的 frame（audio 係 WAV sample frame）。
- media-only（冇 map）mode：paint 每格出黑／raw frame，帶正確 mode／step／epoch tag，
  content 照樣有 steps、可觸發 video delay、可自動收 mode。
- 自然長度限制：pixel `frames=0` 由檔長度計；video／audio `frames=0` backend 播到 EOF，
  但 mode timeline 未計自然長度（除非 `maxF`／其他 track），pure media mode 兩者皆缺
  時唔會自動結束（見 §6）。

**驗證**（idf=v6.1.1；Windows 原生 `make.py`；WSL host tests）
- `bash tools/hosttest/run_all.sh`：**51/51 全部通過**（加入 `modeMedia_test`／`audio_test`；
  之前唯一失敗 `media_test` 已修好）。
- `ESP32-S3-Control-Panel-F`：ok，image `0x2761b0`（38% free）。
- `ESP32-S3-Matrix`：ok，image `0x10ae10`（31% free），content＋paint media path 已入；
  sw/audio／audio_task 已 target build（`CONFIG_NETCORE_AUDIO=n` 時空 object）。
- audio target compile（audio-eng，`/tmp` build dir＋`NC_EXTRA_DEFAULTS`，冇改 repo
  project config）：Matrix `CONFIG_NETCORE_AUDIO=y`＋`CONFIG_NETCORE_AUDIO_I2S=y`
  （BCK=9／WS=10／DOUT=11／XSMT=12 示例）build RC=0，image `0x111fd0`（29% free）；
  `nc_audio_mode_start/stop/pump/backend_register`、`audio_loop` 在 ELF。該 build
  tasks.json 未加 `audio_task`，所以 runtime loop 唔會開。
- 生成素材：parser／scan 接受；pixel geometry 32 格 start 2 後 30 格；AVI probe 160×120
  10 fps 8 格；video range→6 frames；WAV 44100 frames；全部在 `modeMedia_test` PASS。
- `git diff --check`、`status_pages.py check` OK。**未上真機、未 push**。

**未做／限制**
- 冇 board／project 同時齊 TFT player＋LED＋audio；**三路同播未上真機**，audio 未聽過聲。
- audio 要 project 自行 `CONFIG_NETCORE_AUDIO=y`（＋I2S GPIO）同 tasks.json 加
  `audio_task` level>=0；現時 default project 全部冇開，亦冇 hardware I2S／PCM5102 wiring。
- video／audio `frames=0` 自然長度未計入 mode 長度；pixel raw 唔做 white mix；
  catalog 對 pixel `frames=0` 仍顯示 0；65535 上限。

---

<a id="7-1004"></a>

### 7.1004 2027-01-02（LV 文字／字型系統：補回 main 字型修正、cmap 遮蔽與 runtime 覆蓋閘門、zh_s 熱載入）

**為什麼**：用家回報「LV 文字好似無法真正完全透過尚存嘅字體檔案運作，好似要登錄／燒錄
註冊表」。認真核查後係兩層問題：

1. **現行 branch（`feat/lv-json-base`，由 `c022cf9f` 開）冇包含 `origin/main` 2026-12-28／29
   的三個字型修正**：`00655bbf`（`pixel_controller` 的 `mode_prev`／`mode_cur`／`mode_next`
   仍用 `numS`／`numM`＝Montserrat，冇 CJK → 中文 mode 名全部方框）、`2d6669a3`
   （`zh_hant_12` 舊 267 glyph 欠 179 個 UI／mode 可見字：維修／甦醒／覺醒／儲能／戰爭／
   閒置／脈動／停止…）、`3ac5800e`（`zh_hant_16` cmap table1 `SPARSE_TINY` range
   0xA7–0xFF5E 已覆蓋 U+6230 戰／U+7526 甦／U+89BA 覺，但 3 字只放第二張表；LVGL 9.6
   `get_glyph_dsc_id()` 第一張表 bsearch 唔到即 `return 0` → 真機方格）。
2. **系統本身可觀察性／工具盲點**：`zh_s` 冇 watch／冇熱載入（`reload_fonts()` 只換 zh／
   icon，`font_watch_snapshot()` 只記兩顆）；`tools/ui_fontbin.py` 同 WebMaster
   `78-lvfont.js` 用 cmap union（會將被遮蔽字當可用，模擬器見到但真機方框）；`ui_spec.py
   check` 只掃 pages 靜態 label，唔掃 C runtime 動態字（例如「停止／待機／計時中」）；
   `ui_font_extend.py` 永遠寫 u32 loca 但 `zh_hant_12` `head[34]=0`（u16）→ extend 會令
   全部 glyph 向前錯位，亦會丟咗 2,704 B kern table。

**「註冊表」係咩**：`ui_registry.ncst` 只係 page metadata（title／desc／category／start）嘅
派生 cache，可由 `/data/ui/pages/*.json` 重建，唔係字型註冊表；mode 名等動態文字內容來自
mode catalog（`/data/cache/modes.ncst` ← 本地 `/pixel/modes/*.json`＋`registry.json`，或
`0x3101`／`0x3107`／remote feed）。**字型 glyph 渲染唔需要 registry／燒錄**；字型檔齊就唔會
方框。動態文字本身要資料來源（mode JSON／registry／feed），係資料層問題，唔係字型層。

**改動**
- 字型：由 main 帶入 `zh_hant_16`（141,360 B）／`zh_hant_12`（33,060 B）修正版，再用修好的
  `tools/ui_font_extend.py` 補 `›`（zh）＋`…類＋`（zh_s）→ `zh_hant_16` **141,392 B／
  cmap 1217**、`zh_hant_12` **33,952 B／cmap 449**；原有 glyph 的 metrics／bitmap 逐個相同；
  `zh_hant_12` 原 2,704 B kern table 保留；firmware／`web_tools/ui_design` 兩份同步，兩邊
  `baseline.json` 重生。
- `pixel_controller.json`（firmware＋renderdock target）：`mode_prev`／`mode_next`
  `numS→zh_s`、`mode_cur` `numM→zh`；`nc_ui_spec.c cp_setup_cells` 註解同步。
- `nc_ui_spec.c`：`zh_s` 加入 `s_watch_font_zh_s`／`reload_fonts()`／retire list；
  `font_watch_snapshot()` 記三顆；`load_fonts()` 三顆都要成功；FAT 字型壞 → 明示
  `ESP_LOGW` 再用內嵌（唔再靜靜跌落 demo／用錯字型）；`status display.ui` 加 `font_s`
  （`zh_s` 來源）；list title／desc、CP mode 名、CP 空目錄字加 runtime missing-glyph
  `ESP_LOGW`（同字串 dedup，唔會洗版）。
- `tools/ui_fontbin.py`：照 LVGL 9.6 `get_glyph_dsc_id()` 實作第一個覆蓋 range 嘅 cmap 表
  語義；`has_char()`／`glyph_id()` 用 LVGL lookup，新增 `shadowed`；`ui_spec.py check` 見
  shadowed 即 error。
- `tools/ui_spec.py`：新增 runtime C 字串掃描（去註解、排除 `ESP_LOG*` 呼叫），要求
  zh／zh_s 兩顆都覆蓋；`fonts` summary 加 usable／shadowed；`--ui-dir` 相對路徑修正。
- `tools/ui_font_extend.py`：loca 跟 `head[34]` 寫 u16／u32 並同步 head；保留 kern table；
  cmap 重建為 SPARSE_FULL；現有 glyph 保持 bit-identical。
- `web_tools/webmaster/static/js/78-lvfont.js`／`41-fontbin.js`：模擬器同 `.bin`
  inspector 改 LVGL lookup＋shadowed 顯示／覆蓋檢查；`index.html` cache-bust `20270102a`。
- 測試：`test_lvgl_studio.py` 加 3 個（firmware 字型無 shadowing＋runtime 字串覆蓋＋
  mode labels role；`ui_font_extend` 保 glyph／loca／kern）。

**驗證**（idf=v6.1.1，macOS）
- `python3 tools/ui_spec.py check`：**PASS**（9 pages；fonts zh cmap=1217 usable=1217
  shadowed=0、zh_s cmap=449 usable=449 shadowed=0；runtime UI 字串 38 條）。
- 負面回歸：用 HEAD 舊字型跑 check → **3 errors**（`fonts:zh` cmap 遮蔽 戰／甦／覺；
  `runtime:zh` 缺 `›`；`runtime:zh_s` 缺 `…任何有止變類＋`），證明新閘門捉到原本 bug。
- `ui_spec.py check-baseline`（firmware／`web_tools/ui_design`）**PASS**。
- `pytest web_tools/webmaster/tests/test_lvgl_studio.py -q`：**28 passed／2 failed**；
  兩個 fail 係現行 branch 既有（`test_renderdock_simulator_flow_wiring` 仍期望 main.c 有
  `on_identify_rsp`，但 sys handler 已搬入 action；`test_task_json_watchdog_field_overrides_loop_default`
  期望 CP-F tasks.json watchdog=true，現時 false），同本改動無關；新加 3 tests PASS。
- `pytest test_frontend.py -q`：8 passed；`node --check` 78-lvfont／41-fontbin PASS。
- `bash tools/hosttest/run_all.sh`：**51/51 全部通過**。
- `make.py build ESP32-S3-Control-Panel-F --no-doctor`：**ok 40 s**、image **2,595,504 B**
  （0x279ab0，分區剩 38%）、sha256 `5e0d4e979c797b47…7259bad9`；
  ELF symbols 驗證嵌入字型：zh 141,392 B／zh_s 33,952 B／icon 8,436 B；generated page
  的 mode labels 係 `zh_s`／`zh`／`zh_s`。
- **真機驗證**：2027-01-02 已上 CP-F（CID 0x9830）OTA＋測 FAT 熱更新，見 §7.1005。

**未做／界線**：mode 名仍係用戶／remote 動態資料，冇法保證任意新字都喺子集；runtime 只會
warn，要加字用 `ui_font_extend.py extend`（或重建字型）＋baseline。兩個 WebMaster 舊測試
失敗未修（同文字系統無關，見上）。

---

<a id="7-1005"></a>

### 7.1005 2027-01-02（CP-F 真機：OTA 文字修正 firmware＋FAT 熱更新驗證；CP-F seed msc=0）

**為什麼**：用家要求「銷錄然後驗證」，並指出之前每次更新文字都要重新 OTA，懷疑 FAT 熱更新
冇做好。今次上 CP-F（CID `0x9830`、MAC `68:EE:8F:41:98:30`）做 OTA＋真機熱更新 A/B。

**先修 OTA 前置**：現行 branch 的 `ports/project/S3/ESP32-S3-Control-Panel-F/data/config/system.json`
仍是 `usb0 msc:1`（同 main／WebMaster catalog `msc:0` 唔一致）；OTA 換 fw_hash 會 factory reset
`/data` 再 seed，若 seed `msc:1` 開機會交 FAT 俾 host（之前 §7.998 黑屏路）。已改 msc 1→0
（commit `3393047f`）再 build 過。

**備份（唔覆蓋舊 UI／舊字型）**：OTA 前用檔案層備份 35 檔／296,179 B →
`artifacts/backup/ESP32-S3-Control-Panel-F_68-ee-8f-41-98-30_20270102-014405/`。
舊板：`fw=v0.1.0-85-gdd9f02fb-dirty`、`app=349f92cb`；**FAT 係舊 seed**：zh_hant_16
139,136 B `e2986a14…`、zh_hant_12 18,516 B `1774086a…`、pixel_controller 17,238 B
`210ae49b…`（即 HEAD~1 舊頁，mode labels 仍 `numS/numM`）——呢個就係「每次更新文字
好似要重新 OTA」嘅現場：FAT override 舊檔 + 舊 branch 冇 main 字型修正 + 舊版 zh_s 冇 watch。

**OTA**：image `artifacts/ESP32-S3-Control-Panel-F.bin` **2,595,504 B**、sha256
`5de34a821417afc77465f4519d35f1f6129a275c751837a44a5c152e9e6529ac`、`fw=v0.1.0-92-g3393047f`
（idf=v6.1.1，macOS；commit `9829e871`＋`3393047f`）。
`tools/ota.py --addr 0x9830`：BEGIN **3.3 s**、WRITE **11.9 s／213.0 KB/s**、END ok、APPLY
重啟；port 重現後 `0x100D` → `cid=0x9830`、`fw=v0.1.0-92-g3393047f`、`app=16adabf4`、`rst=3`。

**OTA 後（factory reset＋新 seed）**：
- 裝置 FAT 自動變新：zh_hant_16 **141,392 B／`0e7bbaf0…`**、zh_hant_12 **33,952 B／
  `3be131d8…`**、pixel_controller **17,236 B／`70b3825a…`**（全部同 repo 新檔一致）。
- `status display`：`ui.spec=1 src=fat page=home font=fat/fat font_s=fat pages=9 widgets=11
  errors=0 reloads=1`；panel ST7789、draws 21、fail 0。
- 使用者資料：新 seed `system.json` 同備份**語意完全相同**（cID 9830、msc 0）；只還原
  backup `/config/tasks.json`、`/cache/state.ncst`；**特意唔還原 `/ui/**` 舊字型／舊頁**
  （否則又會蓋返舊 font／舊 mode labels）。備份保留。

**FAT 熱更新（唔使 OTA）**：
- **頁面文字**：改裝置 `/ui/pages/home.json` 的 `"控制台"`→`"控制台X"`（17,057→17,058 B，
  sha `f42cb977…`）用 NC4 FILE 上傳＋confirm；`status display.ui.reloads` **3→4**、
  `errors=0`；serial log 見 `ui_reg: registry 更新：9 page(s)、3 category、gen=14`＋
  `ui_spec: registry gen=14 → 重建 home`。還原原檔 → reloads **4→5**、errors=0。
- **zh_s 字型**：上傳 33,060 B（main 版）→ serial log
  `ui_spec: UI 熱載入：fonts → page home 已重建`；再上傳回 33,952 B → 再見同一 log；
  `font=fat/fat`、`font_s=fat`、errors=0。**驗證新加 zh_s 1 s watch 生效**。
- **zh 字型**：上傳 141,360 B → 141,392 B，兩次都見
  `UI 熱載入：fonts → page home 已重建`、errors=0。
- 結論：**頁面文字、zh_hant_16、zh_hant_12 改 FAT 檔約 1 s 內即場生效，毋須 OTA**；只有
  firmware code／內嵌 fallback／seed 才要 OTA。最終裝置字型／page hash 已對回 repo 新檔
  （zh16 `0e7bbaf0…`、zh12 `3be131d8…`、pixel_controller `70b3825a…`、home `31b782be…`）。

**備註／界線**：冇直接讀 framebuffer，熱更新以 `status display.ui.reloads／errors`＋
serial log 的 `UI 熱載入`／`registry gen → 重建` 作閘門；畫面中文字請用家目視確認。
serial 仍見舊有 `display: display：不正常 due=6 ms → 重設 next` warning（UI draws／fail
正常），同今次文字改動無關，未處理。未 push。

---

<a id="7-1006"></a>

### 7.1006 2027-01-02（冇模式提示「未有任何模式」拿掉全形括號：128→96 px 一行）

**為什麼**：用家回報 CP-F 冇任何模式時，「（未有任何模式）」在 120 px `mode_cur` cell
折成兩行，第二行只有「）」。根因：zh 16px 8 字＝**128 px > 120 px**；拿掉全形括號後
6 字＝**96 px ≤ 120 px**，一行過。

**改動**：
- `nc_ui_spec.c` `cp_draw_wheel`：`lv_label_set_text(s_cp_label[1], "（未有任何模式）")`
  → `"未有任何模式"`（`ui_warn_missing_glyphs` 同步；註解記低 128 vs 96 px 原因）。
- `tools/ui_spec.py` 註釋、`test_lvgl_studio.py` 字型覆蓋向量同步；新增
  `test_pixel_controller_empty_mode_text_fits_one_line`（source 用無括號字串、量度
  `zh_hant_16` 寬度 ≤ 120）。
- commit `a0c3d3cb`。

**驗證**（idf=v6.1.1，macOS；CP-F CID 0x9830）
- `ui_spec.py check` PASS；新 pytest test PASS（`BinFont.measure("未有任何模式")=96`，
  舊字串 128）。
- build：ok 36 s、image **2,595,504 B**、sha256
  `2c1f538a83e118321e933d28cfa1928780e17d48b1a4153c1fd5e89c51a48a82`、
  `fw=v0.1.0-94-ga0c3d3cb`。
- OTA：BEGIN 3.4 s、WRITE 11.9 s／212.6 KB/s、END ok、APPLY；重開
  `fw=v0.1.0-94-ga0c3d3cb`／`app=151a6e80`／`rst=3`；`display.ui spec=1 src=fat
  page=home font=fat/fat font_s=fat errors=0`、draws 21 fail 0。
- 真機入冇模式頁：上傳 `/ui/action`＝`page.enter pixel_controller` → log
  `模式目錄已更新（gen=0、0 筆）→ 重畫模式卡`、`page=pixel_controller widgets=46
  errors=0`，冇 missing-glyph warning；再 `page.home` 返回、刪 `/ui/action` →
  `page=home errors=0 reloads=3`。備份的 `config/tasks.json`＋`cache/state.ncst`
  再次還原。

**界線**：冇直接讀 framebuffer，未用人眼確認；以 96≤120 px 量度、字型覆蓋、
`errors=0`／log 判定。serial 舊有 `display：不正常 due=6 ms → 重設 next` warning
仍見（同今次無關，未處理）。未 push。

---

<a id="7-1007"></a>

### 7.1007 2027-01-02（player 分層：mode media 控制權搬回 player_task；Pixel 只發佈狀態）

**為什麼**：用家擔心「Pixel 都可以播放東西」其實係把 player 工具放咗入 Pixel／render。
盤點確認舊設計正是如此：`render_task/nc_mode_media.c` 喺 content tick 直接 call
`nc_player_play_track`／`nc_player_stop` 同 `nc_audio_mode_start`／`stop`；
player_task 只係 fullscreen controller，audio_task 只係 sink pump。按「播放器控制權
由 player_task 管理；Pixel 只管理狀態、間接控制」改成 state-driven。

**改動**
- 新 `sys/mode/nc_mode_media_state.{h,c}`：seqlock 共享 playback intent（token／mode／
  frame_ms／step／steps_total／play_state／valid／n_video／n_audio／audio_limit／
  video_tracks[1]／audio_tracks[4]）；只有 content tick writer。
- `render_task/nc_px_content.c`：刪 `s_media_token` 同所有 `nc_mode_media_*`／player／
  audio call；`publish_schedule()` 每次 tick 只發佈 `nc_mode_media_state`。
  `media_ok = paint_ready && ready && !fallback && PLAYING && s_applying==NULL &&
  !(steps_total>0 && steps_played>=steps_total)`；只有 video／audio track 才 valid=1。
  pause／stop／fallback／applying／reload／mode 尾自然變 valid=0。
- 刪 `render_task/nc_mode_media.c`／`include/nc_mode_media.h`；render_task CMake 移除。
- 新 `player_task/nc_player_mode.{h,c}`＋`player_mode_loop`（10 ms、stack 4096）：
  player_task 訂閱 state，獨佔 `nc_player_play_track／nc_player_stop` 同
  `nc_audio_mode_start／nc_audio_mode_stop`。token／mode 變 → 收舊 session、copy
  tracks（唔留 mode pointer）；audio 即交（backend 自己處理 delay）；video 等
  observed `step >= delay_frames`；pause／stop／valid=0／mode 尾 → 收 session。
  `player_start／stop` call `nc_player_mode_reset()`；player_task CMake 加
  `audio mode pixel` PRIV_REQUIRES。
- `audio_task` 維持只做 I2S／null sink pump；`pixel.tracks` raw `.bin` 仍由
  `pixel_paint_task` 直接讀寫 LED ring（pixel-only build 例如 Matrix 冇 player_task，
  而且只有 paint 可寫 ring；屬 LED 輸出層，唔係 TFT player 控制）。如要連 pixel.tracks
  都交 player，要另設計 pixel-only 的 player／producer，今次未做。
- `modeMedia_test` 改 state-driven：直接 compile `nc_player_mode.c`＋
  `nc_mode_media_state.c`，strong stubs 代替 player／audio；覆蓋冇 state、audio 參數、
  video delay、唔重播、換場、PAUSED、mode 尾、valid=0、video-only／audio-only、reset、
  seqlock。音訊／player 註解、`mode-media-tracks.md` 同步。

**驗證**（idf=v6.1.1，macOS）
- Host：`modeMedia_test` ALL PASS（controller＋example assets 兩支）；
  `tools/hosttest/run_all.sh` 全套全過。
- Build：
  - CP-F：ok 36 s，image **2,600,160 B**（0x27ace0，分區剩 38%，+4,656 B vs 上一顆），
    sha256 `ae041366227d16b3cee04bb7dde3e8bb19a49594f4e998e578d65bc0fe02fcd5`，
    `fw=v0.1.0-96-g338dde56`。ELF 有 `player_mode_loop`／`nc_player_mode_tick／reset`／
    `nc_mode_media_state_get`；冇舊 `nc_mode_media_start/tick/stop`。
  - Matrix（pixel content、冇 player）：ok 15 s，image **1,092,112 B**
    （0x10aa10，剩 31%），sha256
    `d33aa0abf7ef5727ffdde58b6aef2e98a6f577bc0f1644520eb7b676981ea615`；ELF 有
    `nc_mode_media_state_publish`、冇 player_task objects；`nc_px_content.c.obj` 冇
    `nc_player_*`／`nc_audio_mode_*` undefined ref。
  - 注意：default project 冇一塊同時開 TFT player＋pixel content，所以兩邊分開 build
    驗；未有真機三路同播。
- CP-F 真機 OTA（CID 0x9830）：BEGIN 3.3 s、WRITE 12.0 s／212.3 KB/s、END ok、APPLY；
  重開 `fw=v0.1.0-96-g338dde56`／`app=904f3172`／`rst=3`；`display.ui spec=1 src=fat
  page=home font=fat/fat font_s=fat errors=0`、draws 21 fail 0；`status rt` 見
  `player_mode_loo`（core 1、prio 5、hwm 1844／stack 4096）同 `player_loop`
  （hwm 4584）。`heap` 54,903 B（上一版約 61.9 KB；主要係多 4 KB task stack 同
  player_mode static buffer，仍有約 55 KB）。備份的 `config/tasks.json`（sha
  `a58bed17…`）＋`cache/state.ncst`（sha `9c9de582…`）已還原。

**限制**：CP-F content off，player mode loop 真機只行 idle（冇 media state）；
video／audio 三路同播仍未上真機（冇 TFT＋LED＋audio 同板）。未讀 framebuffer。
commit `338dde56`；未 push。

---

<a id="7-1008"></a>

### 7.1008 2027-01-02（播放檔案預備時間調查＋prepare barrier：全部 prepared 才 release 時間軸）

> **後續修正（同日 §7.1009）**：依用家指示，prepare barrier 改用既有 PAUSED＋prep
> gate（**唔新增** `NC_CONTENT_PREPARING`／`NC_MODE_PLAY_PREPARING`／`phase`）；
> display／fullscreen 模式改用通用 UI suspend 機制（display 模式通常冇 LVGL；
> 冇 LVGL／UI 未起唔等；固定 200 ms 移除）。下面 200 ms 數字係 UI suspend 前量測。

**為什麼**：用家要求先調查「播放檔案由要求到真正響應要幾久、會唔會隨檔案大小／
其他因素變化」，並對照舊 MicroPython 項目「不同 MCU 預備時間不同」的觀察；同時
定案所有檔案要真正預備好才一起進入預設播放時間軸（delay_frames／frame_ms），
唔可以「改完 state 就當播」。舊行為正是 content apply 完即起 mode 時間軸，
player 再各自 async probe／alloc／open／decode，video／audio／pixel 三路零點唔同。

**調查（C 版，CP-F CID 0x9830；臨時 instrumentation build，暖 cache 中位數）**

- `first_frame`＝player_loop 收到 job → 第一格 page done；`from_call` 再包
  probe＋queue pickup；未計 content→player_mode 10 ms poll／render push tick。
- Video 160×120：probe **7.4 ms**、read_open **4.7 ms**、**mix_begin 200.6 ms**
  （固定 `vTaskDelay(200)` 等 LVGL pause／drain）、read0 0.44 ms、decode0 4.5 ms、
  first_frame **217 ms**、from_call **225 ms**。即大部分時間係固定 200 ms，
  真正檔案工作只十幾至幾十 ms。
- **檔案總大小唔係直接因素**：AVI 8 格（25.8 KB）→ 200 格（643 KB，25×）
  first_frame 217.4→217.6 ms；AVI 1 格（3.4 KB）214 ms；WAV 1 s→5 s 開檔
  3.9→3.9 ms；pixel `.bin` 8 KB→131 KB 開檔＋首讀一樣。
- 真正影響因子：**首幀 bytes／resolution／JPEG 內容**（320×240 decode 4.5→14.3 ms，
  first_frame 242 ms；SD snow 320×240 decode 35 ms）、**`start_frame` AVI skip**
  （start=100：read_open 4.7→55 ms、first_frame 269 ms）、**storage**（SD AVI
  320×240 first_frame ~300 ms；SD RAW 320×240 first_frame 244 ms vs /data RAW
  255 ms，SD 首讀 20.3 vs /data 26 ms）、**JPEG seq 目錄數**（8→40 張 probe
  11.5→12.8 ms）、**冷 cache**（reboot 後第一次 AVI from_call 225→232.5 ms、
  JPEG seq 233→261 ms）、**track 數**（audio 1 軌 3.9 ms／4 軌 14.0–14.3 ms）、
  **AVI header／chunk skip**；PSRAM alloc 只 ~50–100 µs。
- 基本 FAT primitives：stat 1.5 ms、open 1.4 ms、seek END+SET 0.8–1.6 ms、
  read 4 KB 0.7 ms／38.4 KB 6.7 ms／153.6 KB 25.3 ms；SD 16 KB ~2.15 ms。
- 舊 MPY：舊 repo **冇** request→READY 的實測；其 `0x3008`／`0x3207` READY 只包
  stream 第一格 raw commit／audio 開檔＋header 驗證，唔包真出畫出聲；MODE_SET
  更冇 barrier。舊文件有 FS／開檔模式差異（S3 flash+folder ~30.9 ms vs sd+pack
  ~1.05 ms；P4 internal flash `statvfs` 831 ms 只係上傳路徑）。所以「唔同 MCU
  預備時間唔同」較可能係 SD／flash／開檔模式／firmware snapshot 混合，唔可以直接
  歸因 MPY；C 版仍有 MCU／storage 相關 decode／I/O 成本，但冇 Python／GC，
  而今次量到主導項係固定 200 ms drain，不是檔案大細。

**Prepare barrier 實作（commit `ac987bd3`）**

- 新 `sys/mode/nc_mode_media_prep.{h,c}`：per-owner ack（video／audio／pixel
  32-bit atomic）＋prep_id generation；舊 ack 自動失效。
- `nc_mode_media_state` 加 `phase`（IDLE／PREPARE／RUN）＋`prep_id`；
  `nc_mode_state` 加 `NC_MODE_PLAY_PREPARING=3`；`nc_px_content` 加
  `NC_CONTENT_PREPARING=3`。
- content：apply／restart 成功後有 video／audio track 且 player_task 有 build
  （weak `nc_player_mode_available()`）→ `PREPARING`；發 phase=PREPARE（tracks
  照發、valid=0）；收齊 ack 才 release（phase=RUN、PLAYING、step 0）；
  timeout 3000 ms／fail ack → fallback stop（唔 release）；pause／stop／reload／
  新 apply 取消；timeout／fallback 後 player 收到 phase IDLE 會取消 prepared。
- player_task：`nc_player_prepare_track()` 做 probe／range／PSRAM alloc／
  read_open／mix_begin（pause LVGL+drain）／read0／**decode0** 後 park 喺
  `mix_submit(frame0)` 之前；`player_mode_loop` 見 PREPARE 令 video READY＋
  audio `nc_audio_mode_prepare()`（開檔／驗證／seek／armed）並 ack；RUN 才
  `nc_player_release_prepared()`（delay=0 即 release；delay>0 等 observed
  step >= delay_frames）／`nc_audio_mode_go()`。cancel／新 prep_id 取消 parked；
  legacy RUN（冇 PREPARE）保留即時起播 fallback。
- audio：`nc_audio_mode_prepare()` = 開檔／驗證／pending＋`s_hold`（pump 回 0、
  唔開 sink、唔出 sample）；`nc_audio_mode_go()` 才 wake／由 sample 0 開始；
  `nc_audio_mode_start()` 舊語義不變。
- pixel_paint_task：apply 時除了 `fopen`／geometry，亦 prebuf「delay 後第一格」
  內容（PSRAM `px×4`）；RUN 後第一格直接用 prebuf，唔等 FAT read；delay 前照黑格。
- 能力兼容：Matrix（冇 player_task）→ 略過 video／audio prepare，pixel track
  照播；audio backend 未 ready → player 照舊 skip audio 並 ack OK（唔卡 video／
  pixel）；map／effect 模式冇檔案要 prepare，照舊。

**驗證**

- Host：`modeMedia_test`（barrier state-driven：PREPARE 唔 release、ack 齊才
  RUN、delay gate、fail／abort／新 prep／backend 未 ready／audio-only／video-only／
  legacy／舊 ack 污染）ALL PASS；`audio_test` 加 prepare/go（未 go 唔開 sink／
  唔出 sample；go 後才 pump；prepare 後 stop 即釋放）ALL PASS（**5780 checks**）；
  `tools/hosttest/run_all.sh` 全套全過。
- Build：CP-F clean `fw=v0.1.0-98-gac987bd3`、image **2,604,080 B**、sha256
  `e076fdb71b9fd318c19398cfa956f579b28d8db7250ea201d0fbd5090796c3f4`；
  Matrix image **1,093,744 B**、sha256
  `120f3d7b71a92f862d1295341841a7659b9780d98e1e73646f4569136251e1fd`；
  臨時 combined project（TFT+LVGL+player+pixel+content，build 完即刪）image
  **2,719,312 B**、sha256 `69b212a1…`；combined ELF 有
  `nc_player_mode_available`／`nc_mode_media_prep_*`／`nc_player_prepare_track`／
  `nc_audio_mode_prepare/go`，content obj 的 prep symbols resolve、player 可用
  weak。temp project 已刪（否則 `portgen_test` 會嫌 ports JSON 未格式化）。
- CP-F 真機（**臨時 instrumentation build**，真 `player_mode_loop`＋`player_loop`）：
  用 PREPARE→RUN 播 `/data/media/a.avi`（160×120，8 格 mode／2 source frames）：
  prepare 開始→video ack **225.8 ms**（含 200 ms mix_begin＋probe/open/decode0）、
  release 後播放完成；`prepare ready` 後 15 ms `video release`。缺檔 `nope.avi`：
  **11.7 ms** prepare fail、冇 release、action 回 -1。
- 最終 clean image OTA（CP-F）：BEGIN 3.4 s、WRITE 12.0 s／212.2 KB/s、END ok、
  APPLY；重開 `fw=v0.1.0-98-gac987bd3`／`app=ec8008cc`／`rst=3`；
  `display.ui spec=1 src=fat page=home font=fat/fat font_s=fat errors=0`、
  draws 21 fail 0；`status rt` 見 `player_mode_loo`（core 1、hwm 1844）／
  `player_loop`（hwm 4584）／`read_loop`／`decode_loop`；heap 54,855 B；
  `/config/tasks.json`＋`/cache/state.ncst` 備份已還原。

**限制**：CP-F content off，真機 barrier 只經臨時 hook 行 player 側（video），
audio 未有 backend、pixel／content PREPARING 未上真機；Matrix 冇 player；
combined 只證明 compile／link。未有同時 TFT＋LED＋audio 的板做三路同播。
owner 由各自 loop 見 RUN 才起（player_mode 10 ms、paint 1 ms、audio wake；
pixel LED 實際出要等 render tick 0–20 ms），未做 run-at-us lead／sub-frame 對齊。
未讀 framebuffer；未 push。

---

<a id="7-1009"></a>

### 7.1009 2027-01-02（修正：prepare barrier 用既有 PAUSED＋prep gate，唔新增 state；display mode 通用 UI suspend）

**為什麼**：用家指正——display／fullscreen 模式通常**冇 LVGL**（裝置定位係顯示
螢幕）；設計要考慮通用性（有／冇 LVGL build、UI 未起），**唔希望獨立建立一個
狀態**，而係應該有一個機制，例如喺呢種狀態下 LVGL 係關閉／停用。

**改動（commit `261cde18`）**
- **移除上一刀新增的 playback state**：`NC_CONTENT_PREPARING`、
  `NC_MODE_PLAY_PREPARING`、`nc_mode_media_state.phase` 全部刪除。prepare barrier
  改用**既有 PAUSED state ＋ prep gate**：content preparing 時 `prep_id++`、
  `play_state=PAUSED`、tracks 照發、`valid=0`；收齊 `nc_mode_media_prep` ack 才
  `PLAYING`＋`valid=1`；pause／stop／reload／新 apply／mode 尾 `prep_id=0`。
  player_mode 以 `prep_id!=0 && valid==0 && tracks` 判定 prep gate；legacy RUN
  （`prep_id=0`、`valid=1`）保留。冇新 enum／新 state。
- **通用 UI suspend 機制（唔新增 state）**：
  · `lvgl_task` 提供 strong `nc_ui_display_suspend(timeout_ms)`／
    `nc_ui_display_resume()`：設 `nc_display_pause(true)`、等 `display_loop` ack
    （通常 <10 ms；UI 未 start 即刻返 false）；paused branch 停 `lv_timer_handler`／
    頁生產／輸入。`display_loop` 入 paused branch 時 set `s_ui_pause_ack`。
  · `player_mix_task` 用 weak ref：**冇 LVGL build → weak NULL 直接跳過**；UI 未起
    都唔等。有 LVGL 就 suspend＋`nc_display_external_drain`（唔再固定
    `vTaskDelay(200)`）；`session end` resume＋`nc_ui_request_reload()`。
  · 即 display mode 有 LVGL 時 UI 被停用（off/suspended）；冇 LVGL 時 0 等待；
    舊固定 200 ms 消失。UI 模式／有 LVGL build 照常運作（suspend/resume）。
- docs `mode-media-tracks.md` §4.2–§4.5／§6／§8 更新；host test 改 prep gate
  （snapshot 確認 PAUSED／valid=0／prep_id，冇 PREPARING enum）。

**驗證**
- Host：`modeMedia_test` ALL PASS（prep gate：PAUSED＋valid=0；ack 齊才
  PLAYING＋valid=1；delay／fail／abort／backend 未 ready／legacy／ack 污染）；
  `audio_test` **ALL PASS（5780 checks）**；`tools/hosttest/run_all.sh` 全套全過。
- Build：
  · CP-F clean：`fw=v0.1.0-100-g261cde18`、image **2,604,464 B**、sha256
    `bc014af77aca3fc1ff8c7452d7279fa94208519d5979289d6b2d4cc4a85a1f3b`。
  · Matrix：build ok（image 1.0 MB／0x10b060、剩 30%）。
  · 臨時 combined（TFT+LVGL+player+pixel+content；build 完即刪）：image
    **2,719,728 B**、sha `ad6faadf…`；link 到 `nc_player_mode_available`／
    `nc_mode_media_prep_*`／`nc_player_prepare_track`／`nc_audio_mode_prepare/go`。
  · 臨時 **TFT+player 冇 LVGL**（`lvgl=false`；build 完即刪）：image
    **1,672,624 B**（剩 60%）、sha `6402ec32…`；weak `nc_ui_display_suspend` NULL
    都 link 到，證明 display 模式冇 LVGL 的通用路徑 compile 得。
- CP-F 真機（clean image OTA）：BEGIN 3.4 s、WRITE 12.2 s／207.8 KB/s、END ok；
  重開 `fw=v0.1.0-100-g261cde18`／`app=cdaa75d8`／`rst=3`；`display.ui errors=0`、
  draws 21 fail 0；`player_mode_loo` hwm 1844、`player_loop` hwm 4584；heap 54,855；
  `/config/tasks.json`＋`/cache/state.ncst` 備份已還原。
  `player.play 0`（`/data/media/a.avi`，8 格）真機 log：action 34312 →
  `player_mix: session begin（UI=suspended）` 34395（**83 ms**，包 media scan）；
  session end 見 `UI resumed`＋UI reload；舊 direct-track build action→mix
  begin 約 212 ms（200 ms 固定 wait）。即 **display 模式 LVGL 經通用 hook 停用、
  固定 200 ms 已移除**。測完已刪 `/media/a.avi`。

**限制**：UI suspend 係停用 LVGL loop（保留 state，resume 後 reload），唔係 free／
destroy LVGL；如果 project 定位真係完全唔要 UI，應直接用 `lvgl=false`（上面
NoLvgl build 已驗 compile）。真機只驗到 CP-F（player+LVGL，UI suspend）；audio／
pixel／content prep gate 仍未三路同播驗（冇同板 TFT+LED+audio）；combined／
NoLvgl 只證明 build。未讀 framebuffer；未 push。

---

<a id="7-1010"></a>

### 7.1010 2027-01-02（player compositor：player_mix_task 成為最終合成器；資源 channel／DIRECT／BLEND；LVGL page 交接）

**為什麼**：用家定案——LV 同播放器分開；LVGL 有自己合成器，但最終輸出交 player
合成器；player video 由 player 交入；pixel 系列只管理 state／告知 player 要執行乜
播放任務，**係 player 用家，唔直接交 compositor resource**。合成器要檢查有幾多
資源、係乜、輸入位置，再統一合成；例如 fullscreen video 時 LV 冇申請輸入通道、
冇 UI resource，合成器只有一個 video resource → 直接推送。**已本地 commit**
（`75c12301`，未 push）；下面 build／真機數字係 commit 前 dirty 工作樹。

**改動**

- 新增純 C 合成核心 `player_mix_task/nc_player_comp.{h,c}`（host 同一份）：
  · 6-channel 表（request／release／set／clear）；layer＝px／w／h／stride／x,y／fmt
    （RGB565 LE／BE）／alpha／z／seq；`snapshot` inspect counts／flags／位置；
  · `plan`：有效 layer、canvas intersect、alpha=0、z 排序、最高 full-canvas opaque
    layer 遮住下面（hidden）；0 visible→NONE、單一 opaque 緊湊 stride 全在畫布內
    →DIRECT（原 buffer、零 copy、保留 fmt）、其他→BLEND；
  · `render_plan`：BLEND 清背景（黑）、逐層 clip＋alpha blend（同一 `blend565`
    公式）、output RGB565_LE。
- `player_mix_task` 成為 compositor service：
  · 預留 VIDEO channel（player 內部）；VIDEO layer 由 submit／frame 設定、wait／frame
    後清；session begin／end 清 resources；external channel 可申請 UI／EXTRA
    （VIDEO／PIXEL 保留）；`channel_commit`／`present` sync 出圖；DIRECT 成功後清
    non-VIDEO layer（producer stage chain 會原地改 buffer）。
  · BLEND output buffer PSRAM lazy alloc（CP-F 320×240＝153,600 B）；async submit／
    wait 維持舊相容 API；queue 深度 4＋API mutex＋req_id（timeout 殘留 completion
    唔會污染下一個 sync caller）。
- **LVGL 最終輸出交合成器**（`nc_lvgl_task.c`）：新 weak `nc_player_mix_ui_page(job)`
  （async）；LVGL PARTIAL／FULL claim ring slot、填 job 後交合成器，回 true＝slot
  所有權已交；UI-only build weak NULL／queue 滿／transition 就 fallback 舊 ring。
  · 第一頁 UI lazy 申請 UI channel（owner `lvgl`）；single UI resource→合成器
    DIRECT，直接用原本 ring job（同 slot、OSD 欄位）→ `nc_display_ring_submit_slot`，
    零 copy／零額外 slot；有其他 layer 才 `comp_emit_plan` sync blend＋drain。
  · fullscreen `begin` suspend LVGL 後**釋放 UI channel**（＋清 layers）→ 合成器
    只有 VIDEO channel／resource；resume 後第一頁再 lazy 申請，所以「LV 冇申請輸入
    通道」喺 fullscreen 係真嘅。session transition：`s_begin_req` 期間 UI 行舊 ring；
    `drop_queued_ui_pages()` 清走排喺 BEGIN 後嘅 UI page 再 drain，避免 drain 等
    未處理 page timeout。
  · 含 OSD overlay 的 UI page 暫行舊 ring stage（OSD double-buffer 生命週期）；
    真機 OSD on 驗過正常。
- `status comp`（`nc_status_action.c` weak `nc_player_mix_comp_json`）：回
  `en/session/builds/direct/blend/none/fails/last{...}/channels[...]`；timeout 300 ms；
  冇 player build 回 `en=0`。`nc_player.h`／`nc_lvgl_task.c` comment 同步。
- 新筆記 [`player-compositor.md`](../03_notes/player-compositor.md)（分層、channel、
  ownership、UI 交接、OSD、pixel 角色、限制）；新 host test `playerComp_test`。

**驗證**

- Host：`playerComp_test` **290 checks ALL PASS**（DIRECT 零 copy／BE 保留、partial
  rect、alpha blend、z-order、opaque 遮擋 hidden、BE/LE、stride、clip、buffer guard、
  snapshot 等）；ASan／UBSan 另跑過；`tools/hosttest/run_all.sh` **52 支全過**
  （`modeMedia_test`／`audio_test` 5780 checks 保持通過）。
- Build（commit 前 dirty 工作樹；IDF v6.1.1 macOS）：
  · CP-F final：image **2,613,360 B**、sha `4dc5f9ba…`；`fw=v0.1.0-101-gef04edee-dirty`
    ／`app=c48e6afe`。
  · Matrix：1,093,824 B／sha `3901a1e4…`；臨時 combined（TFT+LVGL+player+pixel+
    content）：2,728,624 B／sha `195f14ae…`；臨時 NoLvgl：1,681,200 B／sha
    `7ad9c19f…`；臨時 UiOnly（TFT+LVGL、player=false，weak hook NULL）：2,510,912 B
    ／sha `10341dce…`；temp project build 完即刪。
- CP-F 真機（CID 0x9830、ST7789 320×240）：
  · boot（app c48e6afe）：`display.ui spec=1 src=fat page=home font=fat/fat
    font_s=fat errors=0`、draws 21 fail 0、osd 0；`status comp builds=1 direct=1
    blend=0 none=0 fails=0`，`DIRECT ch=2 res=1 ... | ui 320x240@0,0 a=255 z=10`
    （正常 UI 經合成器 DIRECT）；heap 52,791；`player_mix_loop` hwm 1,580 B。
  · `ui.reload`／`page.enter settings`：正常換頁，comp 計數增加，errors=0 fail=0。
  · fullscreen video `/media/a.avi`（160×120、8 格）：action 37657 → session begin
    37738（**81 ms**）；`session begin（UI=suspended、comp channels=1）` →
    `comp：DIRECT ch=1 res=1 vis=1 hid=0 fmt=BE out=0,0,160x120 | video …`；
    session end → UI resumed → reload → `comp：DIRECT ch=2 res=1 ... | ui …`；
    `status comp` builds 10／direct 10／blend 0／none 0／fails 0；`page.enter settings`
    後 page=settings errors=0 reloads=3、draws 31 fail 0。即 **fullscreen 時只一個
    VIDEO resource→DIRECT；返 UI 後 UI resource→DIRECT**。
  · OSD fallback（最終 image）：`osd.toggle` on → `osd=1 osd_n=5 draws=25 fail=0
    errors=0`，comp builds 維持 1（OSD page 行舊 ring stage）；toggle off →
    `osd=0 osd_n=6 draws=27 fail=0`，comp builds→2 direct→2（UI 返 compositor DIRECT）。
  · **BLEND 真機**（臨時 instrumentation：begin 加 64×64 alpha=160、pos 40,30、z=20
    EXTRA layer；已由工作樹刪除，最終 image 冇）：臨時 build image 2,613,456 B／sha
    `2082ed3e…`／`app=ba34e02d`；log `BLEND ch=2 res=2 vis=2 hid=0 fmt=LE
    out=0,0,320x240 | video 160x120@0,0 a=255 z=0 ; extra 64x64@40,30 a=160 z=20`；
    lazy output 153,600 B；8 frames：builds 8／blend 8／direct 0／none 0／fails 0；
    **blend_us last 7,393 µs、max 9,051 µs**；OSD off 後 UI 返回 DIRECT（累計
    builds 10／direct 2／blend 8）。未讀 framebuffer → 只證明決策／流程／時間，
    像素公式由 host tests 驗。
  · 收尾：`/media/a.avi` 已刪；`/config/tasks.json`（2961 B sha `a58bed17…`）＋
    `/cache/state.ncst`（93 B sha `9c9de582…`）由備份還原；reboot 後 final image
    `errors=0 draws=21 fail=0 osd=0`（app c48e6afe）。

**限制**：未 push；未讀 framebuffer；UI overlay＋video 同時顯示未做
（fullscreen 仍 suspend LVGL；external channel 機制已備但未有 production client）；
OSD page 暫繞過 compositor；pixel／LED 經 player 直接播放未做（PIXEL kind 只預留；
player 要 LED target／sink）；合成器核心現住 player_mix_task，日後可搬共用 component；
未有 UI FPS 正式 A/B（真機 boot／換頁正常，DIRECT 多一個 async queue hop 但零 copy）。

<a id="7-1011"></a>

### 7.1011 2027-01-02（轉到 feat/lv-json-base：UI 以最新分支為準；補回 WGS glyph、display-only 0x3105、board_update；修 zh_s advance）

**背景**：`origin/main` 已包含我哋 2026-12-29～31 嘅 commits（最後 `b5288db3`）；remote 另有
`origin/feat/lv-json-base`（由 `c022cf9f` 開，103 commits ahead／14 behind main；2027-01-02）。
依用家指示：**所有 UI 代碼以最新分支為準**；main 上嘅 UI 臨時方案（style warehouse、舊 UI
workaround）唔搬過來，有衝突以最新分支做基準。已切換本地分支到 `feat/lv-json-base`（`460df52a`）。

**最新分支已有（核對結果）**

- 字型修正已補回：`9829e871` 帶入 main 嘅 `00655bbf`／`2d6669a3`／`3ac5800e`——zh_hant_16
  `甦／覺／戰` cmap 遮蔽修正（verify：U+7526→1215、U+89BA→1216、U+6230→1214）、zh_s 446 glyph、
  另加 cmap shadowing／runtime 文字覆蓋閘門；`ui_spec check` zh 1217／zh_s 449、shadowed=0。
- 新分支本身：player／mode-media／prepare barrier／compositor、WebMaster 重整、CP-F seed `msc=0` 等；
  `ui_spec check` PASS（9 pages）、hosttest 全過、CP-F build 成功。

**最新分支缺少（同 main 比對）**

- **display-only `0x3105`**：handler 只喺 `action/pixel_action` 嘅 `#if NC_PIXEL_HAS_CONTENT`
  （`CONFIG_NETCORE_CONTENT`）先登記；CP-F `pixel=false` → 收 0x3105 仍然唔會跳 UI mode。
- **WGS glyph**：zh16 缺 `蘇／氣`；zh_s 缺 `蘇／氣／訊／號`（branch zh_s 新加嘅 `…類＋` 亦有 bug，見下）。
- **WGS 模式目錄 docs／`tools/board_update.py`**：branch 完全冇；board_update 係 main 嘅
  標準備份→build→OTA→還原工具（branch 只有 WebMaster 嘅 OTA／完整更新掣）。
- **zh_s advance bug（最新分支本身）**：`9829e871` 用 branch `ui_font_extend.py` 補 `…／類／＋` 時，
  `zh_hant_12` 係 `advance_width_format=1`（FP12.4，raw=px×16），但工具寫 `adv=base.size`（raw 12）；
  真機 advance 變 **0.75px**（應 12px），且 12px 垂直偏移用咗 16px 嘅 ofs_y=2。已修。

**本次以最新分支為底補回（唔改最新 UI 設計）**

- **字型合併**：zh16 以 branch `141,392 B／cmap 1217`（含 `›`）為底 + `蘇／氣` →
  **141,656 B／cmap 1219**（sha `e487bd02…`）；zh_s 以 main 修正前 `33,060 B／cmap 446` 為底 +
  `…／類／＋／蘇／氣／訊／號` → **34,280 B／cmap 453**（sha `6330aa0d…`，kern 保留、舊 glyph 不變）。
  `…／類／＋` 現為 adv 12.0／正確 ofs_y；firmware＋web_tools＋baseline 同步。
- **`tools/ui_font_extend.py`**：保留 branch 嘅 u16/u32 loca＋kern 修正，另補 zh_hant_12 FP4
  raw=px×16 同 12px 垂直對齊。
- **display-only `0x3105`（additive hook）**：新 `nc_ui_mode_cmd.c`；`nc_ui_spec.c` 加
  `nc_ui_mode_request()`／`ui_ext_mode_poll()`／`cp_apply_external_mode()`，沿用 branch 最新 UI
  嘅 mode wheel／preview／NCSTORE 流程（delay、唔入 edit、唔郁游標、保持綠框）；`nc_ui_tick()`
  只加一行 poll。最新分支原有 UI layout／player 流程冇改。
- **`tools/board_update.py`**：由 main 帶入（含 `DERIVED_CACHE_PATHS` 容忍 ui_registry／cfg／tft）；
  `selftest OK`。branch 嘅 `/data/ui/ui.json` 預設 start=`home`；舊 main backup start=`pixel_controller`
  仍然係 branch 有效頁面。
- **WGS 模式目錄**：runtime `/data/cache/modes.ncst` 不變（10 筆、238 B、sha `d2ef3b67…`；
  NCMODES v3 兼容）；docs 記入 [`mode-catalog.md`](../../03_notes/mode-catalog.md) §11。

**驗證**

- `ui_spec check` PASS：zh cmap=1219 usable=1219 shadowed=0；zh_s cmap=453 usable=453 shadowed=0；
  runtime UI 字串 38 條；9 pages PASS。
- `tools/hosttest/run_all.sh` 全過（含 playerComp／modeMedia／audio）。
- CP-F build：`make.py build ESP32-S3-Control-Panel-F --project ESP32-S3-Control-Panel-F` 成功（21 s），
  image 2,618,864 B、app `a99d52de`、version `v0.1.0-104-g460df52a-dirty`，新字型已嵌入。

**未做／界線**

- 未 OTA 上板：板仍然跑 main firmware（`fw=462b84bd`／`app=405de9b9`／CID `0x26C4`；
  `/data` 有 UART bridge、pixel_controller、WGS modes）。如要上 feat/lv-json-base firmware，
  要另外處理 runtime `tasks.json`（player tasks）、`/ui/ui.json` start（home vs pixel_controller）
  同 WGS catalog 保留；今次只做分支切換／code 移植，未寫板。
- 未搬：main-only style warehouse（UI；依指示用最新分支）、UART 一線 bridge／第二塊 CP-F 紀錄
  （docs only；runtime config 仍在板）、main 舊 UI workaround。
- 未 push。

---

[← 上一頁](page-10.md) · [索引](../status.md) · 最後一頁 →
