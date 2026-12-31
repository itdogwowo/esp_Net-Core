# status · 第 11 頁 / 共 11 頁（§7.1001–§7.1002）

> **分頁**：[← 上一頁](page-10.md) · [索引](../status.md) · 最後一頁 →
> **日期**：2026-12-30 – 2026-12-31　｜　**節數**：2　｜　每頁 100 個 §；原封由 `status.md` 切出。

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

---

[← 上一頁](page-10.md) · [索引](../status.md) · 最後一頁 →
