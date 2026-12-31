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

[← 上一頁](page-10.md) · [索引](../status.md) · 最後一頁 →
