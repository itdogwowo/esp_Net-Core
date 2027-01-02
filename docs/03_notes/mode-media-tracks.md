# mode JSON：靜態媒體 tracks（pixel／video／audio）

> **用途**：定案 mode JSON 的靜態媒體格式——一個 mode 可以同時指定本地 pixel 效果、
> `.bin` pixel 流、video 同 audio。三路各自有獨立 `start_frame`／`delay_frames`／`frames`。
> **狀態**：2027-01-02。格式、parser／validator、scan、pixel `.bin` runtime、
> video track range、audio WAV engine 已實作；播放控制權 2027-01-02 搬去
> `player_task`（`player_mode_loop` 訂閱 `nc_mode_media_state`），render／pixel
> 只發佈狀態；同日加 **prepare barrier**（video 首幀 decoded／audio armed／pixel
> 首格 prebuf 全部做好才 release 時間軸）。host tests 及 firmware builds 通過。
> **未上真機三路同播**：repo 冇一塊 board／project 同時有 TFT＋LED＋
> audio，亦冇 PCM5102／I2S wiring；`audio_task` 係 opt-in（Kconfig default n）。詳見 §6。
> **類別**：設計筆記（03_notes）。
> **相關**：[`mode-catalog.md`](mode-catalog.md)（播放佇列／maxF／play_loop 等）、
> [`../00_pm/status.md`](../00_pm/status.md) §7.1002／§7.1003。

---

## 1. 範圍與名詞

- **一個 mode**＝`/data/pixel/modes/<name>.json` 的一份 JSON。
- **series／輸出**有四種來源：
  1. 本地 pixel effect：`mapping` + `map`（舊格式，照舊）。
  2. 靜態 pixel `.bin` 流：`pixel.tracks`。
  3. TFT video：`video.tracks`。
  4. 音效：`audio.tracks` + `audio.limit`。
- **`pixel.tracks` 同 `map` 都係 LED 輸出來源，二選一**；video／audio 可以同
  `map` 或 `pixel.tracks` 並存。
- `pixel`／`video`／`audio` 內部都係 `tracks` 陣列，三路共用同一個 track 形狀；
  **track 本身冇 `type`**，由父層 key 決定。
- mode JSON **唔寫** `fps`、per-track `loop`、`start_ms`、`delay_ms`；播放速度用
  `System.frame_interval_ms`，循環由 mode queue（`play_loop`／`play_count`／
  `play_interval`）控制。media track 只寫格數。

## 2. 完整例子

```json
{
  "version": 1,
  "id": 3,
  "name": "demo_show",
  "index": 3,

  "pixel": {
    "tracks": [
      {
        "file": "/sd/show.bin",
        "start_frame": 0,
        "delay_frames": 0,
        "frames": 100
      }
    ]
  },

  "video": {
    "tracks": [
      {
        "file": "/sd/media/demo.avi",
        "start_frame": 50,
        "delay_frames": 30,
        "frames": 300
      }
    ]
  },

  "audio": {
    "tracks": [
      {
        "file": "/sd/audio/demo_44100_16_2.wav",
        "start_frame": 0,
        "delay_frames": 30,
        "frames": 250,
        "volume": 80
      }
    ],
    "limit": 80
  },

  "play_loop": 1,
  "play_count": 1,
  "play_interval": 0,
  "maxF": 0
}
```

「本地效果 + video + audio」＝保留以下 `mapping` + `map`，刪走上面的 `pixel`，
video／audio 不變：

```json
{
  "mapping": "matrix",
  "map": [
    { "group": "matrix.full", "effect": "eyes", "write": "rgb", "range": "0:16" },
    { "group": "matrix.full", "effect": "wave", "write": "g", "range": "16:32" }
  ]
}
```

## 3. Mode 頂層欄位

| 欄位 | 取值／預設 | 意思 |
|---|---|---|
| `version` | int；`1` | 舊 metadata；**現時 parser 唔讀**，保留相容 |
| `id` | u16；必填 | mode ID；`0x3105` 只用低 8 bit，實際用 `1–255` |
| `name` | string；必填 | mode 名稱；不可重複 |
| `index` | int | 舊 metadata；**現時 parser 唔讀**，排序用 `id` |
| `mapping` | string | `map` 預設 mapping（id／name）；可省略，但 `map` entry 就要寫 `mapping.group` |
| `map` | array；預設 `[]` | 本地 LED 效果清單；同 `pixel.tracks` 二選一 |
| `params` | object | 每個 effect 的參數；最多 6 項；常用 key：`pixel_n`／`speed`／`reverse`／`step`／`spacing`／`offset` |
| `white`／`white_mix` | 0–100；`0` | 混白比例；`80`＝80% 白 + 20% 效果 |
| `maxF` | u16 0–65535；`0` | **原本欄位**：每次播放最多格數；`0`＝跟自然長度 |
| `play_loop` | int16；`-1` | 總出現次數：`-1` 每輪、`0` 不播、`N` 最多 N 次 |
| `play_count` | int16；`1` | 同一次出現連播幾次：`-1` 無限、`>=1` |
| `play_interval` | int16；`0` | 每隔幾個循環出現一次；`0`＝每輪、`1`＝隔一輪 |
| `pixel.tracks` | array；最多 1 條 | 靜態 `.bin` 像素流 |
| `video.tracks` | array；最多 1 條 | TFT 影像 |
| `audio.tracks` | array；最多 4 條 | 音效軌 |
| `audio.limit` | 0–100；`80` | 音效混音軟限幅 |

### 3.1 `map[]` 條目（本地效果）

| 欄位 | 意思 | 例子 |
|---|---|---|
| `group` | 群組；可用 `mapping.group` 指定 mapping，或 group id／name | `"matrix.full"` |
| `effect` | 效果 id／name | `"eyes"` |
| `write` | `r`／`g`／`b`／`w`／`ww`／`rgb`／`rgbw`／`wwww` | `"rgb"` |
| `range` | 群組內 slice（Python 語義，end 不含） | `"0:16"` |

### 3.2 Track 共同欄位

`pixel.tracks[]`、`video.tracks[]`、`audio.tracks[]` 共用以下欄位：

| 欄位 | 適用 | 取值／預設 | 意思 |
|---|---|---|---|
| `file` | 全部 | string；必填 | 媒體檔路徑（建議絕對路徑）；上限 127 bytes |
| `start_frame` | 全部 | u32；`0` | **媒體檔內**起點（0-based seek）：pixel＝`.bin` frame、video＝video frame、audio＝WAV sample frame |
| `delay_frames` | 全部 | u32；`0` | 在 **mode 時間軸**上延遲幾格才開始播；`0`＝即時 |
| `frames` | 全部 | u32；`0` | 開始後最多播幾格（**mode 格**）；`0`＝跟媒體自然長度 |
| `volume` | `audio` 專用 | 0–100；`100` | 該音軌音量 |

### 3.3 硬性限制

| 項目 | 限制 |
|---|---|
| `pixel.tracks` | 最多 1 條 |
| `video.tracks` | 最多 1 條 |
| `audio.tracks` | 最多 4 條 |
| `file` 路徑 | 最多 127 bytes（`NC_PX_TRACK_PATH_MAX = 128`，含 NUL） |
| `volume`／`limit` | 0–100；超範圍拒絕 |
| 格數 | u32，非負整數 |

以上違規一律令**整份 mode parse 失敗**（`ESP_ERR_INVALID_ARG`），唔截斷、唔靜默跳過。

## 4. 時間與格數

- 所有時間計算用 **mode 格**，跟 `System.frame_interval_ms` 同一時基
  （[`nc_cfg_defaults.c`](../../firmware/components/sys/config/nc_cfg_defaults.c) 預設 **20 ms**）。
- `delay_frames` 同 `frames` 都係 mode 格數；`start_frame` 係媒體自己的 frame index，
  **唔係** mode 時間（例如 video 有自己 fps、WAV 有自己 sample rate，由外層播放程序換算）。
- 若要把時間換成格數：`格數 = round(time_ms / frame_interval_ms)`；20 ms 下 3 秒＝150 格。

### 4.1 `maxF` vs `frames`

- `maxF` 係**舊有 mode 欄位**（每次播放大約上限，0＝跟效果自然長度；原本俾 `map`／
  pixel effect 用）。`play_count` 係連播次數，唔係長度。
- 新 media track 用自己嘅 `frames` 控制該路長度；三路可以有唔同值。
- Runtime precedence（2026-12-31 定案）：`natural = max(效果自然長度, media 各 track
  的 delay_frames+frames)`，再套原本 `maxF` 規則：`maxF>0` 時
  `min(natural, maxF)`（natural=0 就用 maxF）；`maxF=0` 跟 natural。
- `nc_px_mode_steps()` 用以上公式；實際 mode 步數上限 65535（ring header 的 step
  係 u16），超出會 clamp 並 warning。

### 4.2 Runtime 觸發／各路換算

- **播放控制權＋prepare barrier（2027-01-02）**：content tick 只發佈
  `nc_mode_media_state`（token／mode／observed step／play_state／prep gate
  `prep_id`＋`valid`／tracks，seqlock）；`player_task` 的 `player_mode_loop`（10 ms，
  `nc_player_mode.c`）訂閱，自己決定 prepare／release／stop video 同 audio。
  apply／restart 成功後若 mode 有 video／audio track，content **用現有 PAUSED
  state＋prep gate**（`prep_id !=0`、`valid=0`）；**唔新增 PREPARING playback
  state**。player 做齊 video 首幀 decode 並 park、audio 開檔／驗證並 armed，經
  `nc_mode_media_prep` ack；pixel track 的第一格內容喺 paint apply 時已 prebuf。
  全部 ack OK 才 release（`valid=1`、play_state=PLAYING、step 0）；pause／stop／
  fallback／mode 尾（prep_id=0／valid=0）→ 收 session。render／pixel 唔直接 call
  player／audio API。
- **pixel.tracks**：paint 直接讀 raw `.bin` 寫 `prd` ring；每 mode 格一格，按
  `frame_interval_ms` 排 deadline（第一格即出）。`delay_frames` 前、`frames` 完咗、
  檔尾、或 `start_frame` 越界 → 該格出黑（steps 照行）。raw 畫面**原樣輸出，唔做
  white mix**。檔案缺失／大細唔係 `px×4` 整數倍 → apply 失敗（fallback）。
- **video.tracks**：prepare 完成後 video 首幀已 decoded／park；RUN 後 player
  controller 見 `delay_frames==0` 或 observed mode step 到 `delay_frames` 才 release
  （首幀 submit）；player backend 用
  `ceil(frames_mode × frame_ms × fps / 1000)` 計 source frames，clamp 到檔尾。
  `start_frame` 越界 → player async error（log＋status.err）；範圍過長會 clamp。
- **audio.tracks**：player controller 喺 PREPARE 階段一次過交 audio engine
  （`nc_audio_mode_prepare`：開檔／驗證／armed，唔出聲）；RUN 後 `nc_audio_mode_go()`
  才由 sample 0 開始。每 track 自己按
  `delay_frames`（mode 格）／`frames`（mode 格）／`volume` 排時間軸。
  `frames>0` 的 samples = `floor(frames×frame_ms×44100/1000)`；`frames=0` 播到 WAV EOF。
  接受 44.1 kHz／16-bit PCM 的 mono／stereo，mono upmix；其他格式明示拒絕。
- **media-only mode**（冇 `map`／`nentry=0`，只有 video／audio 或 pixel.tracks）：
  scan 接受；paint 照樣每 mode 格出黑／raw frame 帶正確 mode/step/epoch tag，
  content 用嚟計 steps、觸發 video delay、收 mode tail。
- `frames=0` 的自然長度：pixel track 由 apply 時檔案大小計（`start_frame..EOF`）；
  video／audio 的 backend 會播到 EOF，但 **mode timeline 唔知自然長度**（貢獻 0），
  除非有 `maxF` 或其他 track 提供長度；media-only 而兩者皆無時 mode 唔會自動結束。

### 4.3 檔案預備時間量測（2027-01-02，CP-F CID 0x9830）

> **註**：下面表格係 **UI suspend 機制之前** 的量測——當時 `player_mix` 用固定
> `vTaskDelay(200 ms)` 等 LVGL pause，所以 `mix_begin` 一欄約 200 ms。同日後續
> §4.4 改咗通用 UI suspend（等 display_loop ack，唔再固定 200 ms；display 模式
> 通常冇 LVGL／UI 已關就唔等），所以 **final 版本唔再有固定 200 ms**。

用臨時 instrumentation build 喺 CP-F（ESP32-S3 240 MHz、Octo PSRAM、`/data` SPI FAT、
SD 卡 4-bit）量；`first_frame`＝`player_loop` 收到 job → 第一格 page done
（`nc_display_external_drain` 完成），`from_call` 再加 action→`player_loop` pickup；
**未計** content→`player_mode_loop` 的 10 ms poll 同 render push tick。數值係中位數
（每項 3–4 次，暖 cache，除非註明）。單位 ms。

| 素材 | probe | read_open | mix_begin | read0 | decode0 | first_frame | from_call |
|---|---:|---:|---:|---:|---:|---:|---:|
| AVI 160×120 8f（25.8 KB） | 7.4 | 4.7 | 200.6 | 0.44 | 4.53 | 217.4 | 225.0 |
| AVI 160×120 1f（3.4 KB） | 5.8 | 3.6 | 200.2 | 0.50 | 4.51 | 214.3 | 220.2 |
| AVI 160×120 200f（643 KB） | 7.4 | 4.8 | 200.6 | 0.47 | 4.49 | 217.6 | 225.3 |
| AVI 320×240 8f（48.7 KB） | 7.5 | 4.8 | 200.4 | 1.44 | 14.27 | 242.4 | 250.2 |
| AVI 160×120 8f q95（36.1 KB） | 7.4 | 4.8 | 200.0 | 1.40 | 4.85 | 218.5 | 225.9 |
| AVI 200f，start_frame=100 | 7.5 | **55.2** | 200.0 | 1.86 | 4.5 | 269.1 | 276.9 |
| JPEG seq 8 張（160×120） | 11.5 | 3.4 | 200.1 | 3.60 | 4.5 | 221.3 | 232.9 |
| JPEG seq 40 張（160×120） | 12.8 | 4.0 | 200.1 | 3.56 | 4.55 | 222.3 | 235.2 |
| RAW 160×120（4f，153.6 KB） | 5.5 | 1.8 | 200.5 | 7.71 | 0 | 217.7 | 223.6 |
| RAW 320×240（4f，614.4 KB） | 5.2 | 1.8 | 200.3 | 26.1 | 0 | 255.4 | 260.7 |
| SD AVI 320×240（198.9 KB snow） | 10.3 | 8.0 | ~200 | 7.1 | 35.1 | 299.7 | — |
| SD RAW 320×240（614.4 KB） | 5.9 | 1.8 | ~200 | 20.3 | 0 | 243.9 | — |
| SD JPEG seq 320×240（3 張 snow） | 12.2 | 3.1 | ~200 | 10.4 | 38.5 | 303.9 | — |

- **固定 200 ms（已移除）**：舊 `player_mix_task` 的 `mix_begin_impl()` 用
  `vTaskDelay(200 ms)` 等 LVGL display loop 收手；佔上面 first_frame 大部分。
  真正 probe／open／read／decode 只係十幾至幾十 ms。後續 §4.4 改為通用 UI
  suspend：有 LVGL 就等 ack（通常 <10 ms），冇 LVGL／UI 未起就唔等。
- **檔案總大小唔係直接因素**：AVI 8→200 格（25.8→643 KB）first_frame 幾乎一樣；
  audio WAV 1 s→5 s 開檔時間一樣（見下）；pixel `.bin` 8 KB→131 KB 開檔＋首讀一樣。
  真正影響係 **resolution／首幀 JPEG bytes／內容複雜度**（decode 4.5→14→35 ms）、
  **`start_frame` 的 AVI skip**（+50 ms／100 chunks）、**storage 讀取速度**、
  **AVI header／JPEG seq 目錄數**、**track 數**。
- **冷 cache**（reboot 後第一次）：AVI 160×120 from_call 225→232.5 ms（probe 7.4→10.6、
  read_open 4.7→8.7）；JPEG seq 第 8 張 from_call 233→261 ms（probe 11.5→37.5，
  第一次 directory／JPEG header）；RAW 224→228 ms。
- **Audio open／parse**（`nc_audio_mode_prepare`，真 WAV＋engine；bench sink）：
  1 軌 **3.9 ms**、4 軌 **14.0–14.3 ms**（≈3.5 ms／track）；1 s vs 5 s WAV 冇分別。
  首個 pump（256 frames render）1 軌 0.29 ms／4 軌 0.64 ms；真 `null` sink
  `write()` 另加 ≈5.8 ms，audio_task wake／I2S open 未計（CP-F 未開 audio）。
- **基本 FAT primitives**（file bench）：`stat` 1.5 ms、`fopen` 1.4 ms、
  seek END＋SET 0.8–1.6 ms、read 4 KB 0.7 ms、38.4 KB 6.7 ms、153.6 KB 25.3 ms；
  pixel 256 B／4 KB 首讀 0.68／0.72 ms；SD 16 KB read 2.15 ms。即 open 本身已係
  ms 級，read 係 bytes 線性（/data ≈6 MB/s、SD ≈7.5 MB/s，該等測試）。
- **舊 MPY 對照**：舊 `mp_Net-Core` 有 SET→READY_ACK→PLAY，但 READY 只包
  stream 第一格 raw commit／audio 開檔＋header 驗證，唔包真出畫出聲；舊 repo
  **冇** request→READY 實測數字。舊文件有 FS／開檔模式差異（S3 flash+folder
  ~30.9 ms vs sd+pack ~1.05 ms；P4 內部 flash `statvfs` 831 ms 只係上傳路徑），
  所以「唔同 MCU 預備時間唔同」更可能係 SD／flash／開檔模式／firmware snapshot
  混合，唔可以直接歸因 MPY。C 版仍有 MCU／storage 相關的 decode／I/O 成本，
  但冇 Python interpreter／GC；改 UI suspend 前量到的主導項係固定 200 ms drain，
  而唔係檔案大小。

### 4.4 Prepare barrier（2027-01-02）

**「prepared」定義（唔係改完 state）**：

| 路 | prepared 做到 | release 之後 |
|---|---|---|
| video AVI／JPEG seq／RAW | probe／range／PSRAM alloc／read_open／`mix_begin`（通用 UI suspend＋drain）／read0／**decode0 完成**；park 喺 `mix_submit(frame0)` 之前 | release 後即刻 read1／submit frame0；`t_start`＝release 時刻，pacing 由此計 |
| audio WAV（最多 4 軌） | `nc_audio_mode_prepare()`：所有 WAV open＋header 驗證＋range＋seek＋engine pending；**armed（pump 見 hold 回 0，唔開 sink、唔出 sample）** | `nc_audio_mode_go()`：wake audio_task → 由 sample 0 開始；per-track `delay_frames` 由 engine 計 |
| pixel.tracks `.bin` | apply 時 `fopen`＋geometry；**prebuf 讀定 delay 後第一格內容**（PSRAM `px×4`） | RUN 起由 prebuf 出第一格內容；delay 前照出黑格；之後每格照舊 fseek/fread |
| map／effect（無 media track） | layout／effect 已在 apply 完成（無檔案要 prepare） | 照舊 |

**流程**：

1. apply／restart 成功後，若 mode 有 video／audio track 且 `player_task` 有 build
   （weak `nc_player_mode_available()`；pixel-only build NULL），content **用既有
   PAUSED state**＋prep gate：`prep_id++`、`play_state=PAUSED`、tracks 照發、
   `valid=0`；**唔新增 playback state／唔加新 enum**。effect／subscriber 見
   `PAUSED` 唔 advance；paint 因 `nc_content_should_paint()==false` 只 freeze，
   唔計步。pixel-only／冇 tracks 模式唔入 gate。
2. player_task `player_mode_loop` 見 prep gate（`prep_id !=0`、`valid=0`、
   有 tracks）：video 用
   `nc_player_prepare_track()` 開 prepare job，player_loop 做齊上述 prepared
   工作後 park；audio 用 `nc_audio_mode_prepare()` 開檔／驗證／armed（audio backend
   未 ready 則 ack OK 但略過，唔卡 video／pixel）。每 owner 做好才
   `nc_mode_media_prep_ack(owner, prep_id, ok)`（32-bit atomic／單 writer）。
3. content 每 tick poll `nc_mode_media_prep_poll()`；required ack 全部 OK →
   `preparing=false`、`play_state=PLAYING`、`steps_played=0`，下一個 publish
   `valid=1`（prep_id 不變）。timeout **3000 ms** 或任何 fail ack → fail closed：
   唔 release 時間軸，fallback／stop，player cancel prepared＋close audio。
4. release 後：paint 由 step 1 開始（pixel prebuf 第一格即出）；player_mode_loop
   `nc_audio_mode_go()`；video `delay_frames==0` 即 `nc_player_release_prepared()`
   （delay>0 等 observed step >= delay_frames）。pause／stop／reload／新 apply／
   mode 尾 → prep_id=0／valid=0 → cancel prepared／stop。`prep_id` 遞增令舊 ack
   自然失效。
5. **兼容**：`player_task` 未 build（Matrix）→ 略過 video／audio prepare（pixel
   track 照播，舊行為）；legacy RUN（valid=1、prep_id=0，冇 prepare gate）仍可即時起播。
   audio backend 未 ready → 同舊行為一樣跳過 audio。未做 run-at-us lead／sub-frame
  對齊：owner 由各自 loop 見到 RUN 後開始（player_mode 10 ms、paint 1 ms、audio
   wake；pixel 真正出燈仍要等 render timer 0–20 ms），因此三路仍有 task poll／
   display 級的幾 ms–20 ms 差。

### 4.5 Display／fullscreen session 的 UI（LVGL）機制（2027-01-02）

- 用家定位：display／fullscreen 播放模式通常**冇 LVGL**（裝置而家係顯示螢幕）；
  但設計要通用（有 LVGL／冇 LVGL build、UI 未起、UI 模式）——**唔為此新增一個
  state**，用通用 suspend hook：
  - `lvgl_task` 提供 strong `nc_ui_display_suspend(timeout_ms)`／
    `nc_ui_display_resume()`：suspend 設 `nc_display_pause(true)` 並等
    `display_loop` ack（通常 < 10 ms；UI 未 start 就即刻返 false）；
    `display_loop` paused branch 停 `lv_timer_handler`／頁生產／輸入。
  - player_mix 用 weak ref：**冇 LVGL build → weak NULL，直接跳過**；有 LVGL 就
    suspend＋drain（唔再固定 `vTaskDelay(200)`）；`session end` resume＋reload UI。
  - 結果：display 模式有 LVGL 時 UI 被停用（off/suspended，唔係新 playback
    state）；冇 LVGL 時 0 等待；以前固定 200 ms 消失。
- 實測（CP-F 新 build，`player.play 0` 播 `/data/media/a.avi`）：action →
  `player_mix: session begin（UI=suspended）` **106 ms**（包 media library scan）；
  舊 direct-track build action→mix begin 約 212 ms（200 ms 固定 wait）。`UI=suspended`
  表示真正經 hook 停低 LVGL；session end 後 `UI resumed`、UI reload。
- **2027-01-02 後續（player compositor）**：`player_mix_task` 已成為最終合成器；
  LVGL 正常 UI 頁（非 OSD fallback）經 async `nc_player_mix_ui_page()` 交合成器，
  單一 UI resource → DIRECT 原 ring job；fullscreen begin 會釋放 UI channel，所以
  video session 合成器只見 VIDEO → DIRECT；返 UI 後第一頁再 lazy 申請 UI channel。
  詳 [`player-compositor.md`](player-compositor.md)。

## 5. 檔案格式／路徑

| 類型 | 路徑／內容 |
|---|---|
| `pixel` | `.bin`：raw RGBW，每 pixel 4 bytes，**無 header**；每幀＝裝置像素數 × 4；
  格式與舊 0x30xx stream 一致；多台不同像素數裝置要各自對應自己嘅檔案 |
| `video` | 真實 FS path；現有 player 支援 MJPEG AVI／JPEG sequence／raw RGB565（見
  [`nc_media.h`](../../firmware/components/sw/player/include/nc_media.h)）。mode track
  直接用 `nc_player_play_track()` probe，唔使先入媒體庫 scan |
| `audio` | 舊契約建議 `/sd/audio/*.wav`（16-bit PCM／44.1 kHz／stereo）；其他格式由
  runtime 再接 |

路徑欄位只做「非空、長度」檢查；**檔案存在、格式、`start_frame` 越界、`frames`
超出檔案長度**屬 runtime 驗證，parser 唔碰 FS。

## 6. 實作現況（2027-01-02 更新）

已做：

- [`nc_px_layer.h`](../../firmware/components/sw/pixel/include/nc_px_layer.h)：
  `nc_px_media_track_t`／`nc_px_audio_track_t`，`nc_px_mode_t` 加
  `pixel_tracks`／`video_tracks`／`audio_tracks`／`audio_limit`；另有
  `nc_px_mode_steps_avail()`、pixel `.bin` geometry／timeline helper。
- [`nc_px_layer.c`](../../firmware/components/sw/pixel/asset/nc_px_layer.c)：
  parse `pixel`／`video`／`audio` 三個 section、`tracks[]`、`audio.limit`；
  上限、數字範圍、空路徑、`map`＋`pixel.tracks` 衝突都嚴格拒絕；
  `nc_px_mode_steps*()` 已計 media tracks（`delay+frames`）、65535 clamp。
- [`nc_px_layer_scan.c`](../../firmware/components/sw/pixel/asset/nc_px_layer_scan.c)：
  media-only（冇 `map`、只有 tracks）mode 已接受；之前「playback runtime 未接」的
  fail-closed gate 已移除。完全冇 map 又冇 media 的 mode 仍然拒絕。
- [`nc_px_paint_task.c`](../../firmware/components/tasks/pixel_paint_task/nc_px_paint_task.c)：
  mode 有 `pixel.tracks` 時讀 raw `.bin`（delay／frames／EOF／黑格／mode step tag）；
  video／audio-only mode 每格出黑格；media mode 按 `frame_interval_ms` 排 pacing；
  冇 map 的 media mode 唔行 layout／effect 路徑。
- [`nc_player.h`](../../firmware/components/tasks/player_task/include/nc_player.h)／
  [`nc_media.h`](../../firmware/components/sw/player/include/nc_media.h)：
  `nc_player_play_track(file,start_frame,frames_mode,frame_ms)`、AVI skip、range
  換算、seq offset、`nc_player_stop()` seq 式停止（stop 後可即刻排下一條 track）。
- `sw/audio`（[`nc_audio.h`](../../firmware/components/sw/audio/include/nc_audio.h)）：
  WAV 44.1 kHz／16-bit reader、最多 4 軌 s16 混音、soft limiter、per-track
  delay／frames／volume、mode timeline、mock sink host test；`tasks/audio_task`
  提供 I2S 或明示 null sink 的 backend（Kconfig default n）。
- [`nc_mode_media_state.h`](../../firmware/components/sys/mode/include/nc_mode_media_state.h)＋
  [`nc_px_content.c`](../../firmware/components/tasks/render_task/nc_px_content.c)：
  content tick 喺 `publish_schedule()` 只發佈 media 播放意圖（seqlock）；
  token／mode／step／play_state／prep gate（prep_id／valid）／tracks，發佈前 copy
  track，唔留 mode table pointer（reload free 安全）。apply／restart 後有 video／
  audio track 時用既有 PAUSED＋prep gate（prep_id!=0、valid=0）；收齊
  `nc_mode_media_prep` ack 才 release（valid=1、PLAYING）；timeout／fail closed。
  **唔新增 playback state／`phase` enum**。
  舊 `render_task/nc_mode_media.c` 已刪除。
- [`nc_mode_media_prep.h`](../../firmware/components/sys/mode/include/nc_mode_media_prep.h)：
  prepare barrier owner ack（video／audio／pixel per-slot 32-bit atomic；prep_id
  不匹配即忽略）。
- [`nc_player_mode.c`](../../firmware/components/tasks/player_task/nc_player_mode.c)＋
  [`nc_player.c`](../../firmware/components/tasks/player_task/nc_player.c)：
  player_task 新增 `player_mode_loop`（10 ms、stack 4096）→ `nc_player_mode_tick()`：
  PREPARE 時 `nc_player_prepare_track()` 令 video 做齊 probe／alloc／read_open／
  mix_begin／read0／decode0 後 park，audio `nc_audio_mode_prepare()` 開檔／armed；
  ack 齊後（content release）才 release video（delay=0 即 release、否則等 observed step）＋
  `nc_audio_mode_go()`；mode end／pause／stop／fallback 取消 prepared／收
  session。`player_task` 獨佔 `nc_player_play_track／stop` 同
  `nc_audio_mode_start／prepare／go／stop` 控制權；`audio_task` 只做 sink／pump。
  `pixel.tracks` raw `.bin` 仍由 `pixel_paint_task` 直接讀寫 LED ring
  （pixel-only build 冇 player_task，而且只有 paint 可以寫 LED ring）；paint apply
  時另外 prebuf 第一格內容（見 §4.4）。
- [`nc_player_mix_task.c`](../../firmware/components/tasks/player_mix_task/nc_player_mix_task.c)＋
  [`nc_lvgl_task.c`](../../firmware/components/tasks/lvgl_task/nc_lvgl_task.c)：
  display／fullscreen session 通用 UI suspend（weak hook；冇 LVGL build 直接跳過；
  有 LVGL 就等 display_loop ack 再 drain）；移除固定 200 ms wait（見 §4.5）。
- [`nc_audio_mode.c`](../../firmware/components/sw/audio/nc_audio_mode.c)：
  加 `nc_audio_mode_prepare()`（hold armed，pump 回 0）＋`nc_audio_mode_go()`；
  `nc_audio_mode_start()` 舊語義不變（start = prepare＋go）。
- 生成素材：[`example/mode-media/`](../../example/mode-media/)（`.bin`／`.avi`／`.wav`
  ＋ mode JSON；`generate.py` 可重現）。這是自制測試素材，不是 burn-in 資料。
- [`tools/hosttest/pxLayer_test/pxLayer_test.c`](../../tools/hosttest/pxLayer_test/pxLayer_test.c)：
  驗三個 tracks、預設值、上限、衝突、壞數字、空／過長路徑、media steps／geometry。

**未做／已知限制**：

1. **真機三路同播未驗**：repo 的 default project 冇一塊同時啟用 TFT player＋LED＋
   audio（CP-F：player／冇 pixel；Matrix：pixel／冇 TFT player；全部 S3 都冇 I2S
   speaker）。所有 runtime 只經 host tests、firmware build，未上板。
2. **Audio 係 opt-in**：`CONFIG_NETCORE_AUDIO` default n；要出聲需 project 開
   `CONFIG_NETCORE_AUDIO=y`（可再開 `CONFIG_NETCORE_AUDIO_I2S=y` 並設 BCK／WS／DOUT
   等 GPIO），並喺 tasks.json 加 `audio_task`（level>=0、affinity 非 [0,0]）。
   現時冇任何 board／wiring 填 I2S／PCM5102；未開 I2S 時 audio_task 會用明示 null sink
   （只行時間軸、唔出聲）。預設 project 唔會自動開。
3. **video／audio `frames=0` 自然長度**：backend 會播到 EOF，但 mode timeline 未計入
   自然長度（除非有 `maxF` 或其他 track）。pure media mode 兩者皆缺時唔會自動結束；
   pixel track 的 `frames=0` 有檔長度計法。下一階段可由 backend 提供 natural steps。
4. **raw pixel `.bin`** 原樣輸出、唔做 `white` mix；`mode.white` 只作用 map／effect。
5. **catalog／預覽** 用 `nc_px_mode_steps()`，pixel `frames=0` 會顯示 0（layer 冇 FS）；
   apply 時 paint 用檔案計出實際 `steps_total`。
6. pixel track 每幀 `fseek`＋`fread`（FAT）；大格的 I/O 抖動會由 deadline resync 限制。
7. 65535 mode steps 上限：超過會 clamp（ring step u16）。
8. `video` start_frame 越界→async error；超出剩餘 frames→clamp。Audio 任何一軌
   開檔／format／range 失敗→該次 audio start fail closed。pixel 越界／EOF→黑格。

所以呢份文件現在係「格式＋parser＋三路 software runtime＋生成素材」；真機三路
同播（尤其 audio）仍然係 hardware 待辦。

## 7. 為何唔用舊欄位名

| 舊名 | 問題 | 新法 |
|---|---|---|
| `start_ms` | 毫秒，同格數時基唔一致；而且 playback 速度由外面定 | `delay_frames`（mode 格） |
| 舊 0x300A `start_frame` | 係 `pixel` 檔內 seek | 保留為三路共用 `start_frame`，但只解作「該媒體檔內起點」 |
| `play_count` | 常被誤當總格數；其實係連播次數 | 總格數上限保留原名 `maxF`；每路長度用 `frames` |
| `audio.loop`／per-track `loop` | 同外面 playback 的循環設定重疊 | 由外層播放程序控制，唔入 mode JSON |

## 8. 測試

```text
tools/hosttest/pxLayer_test/run.sh
tools/hosttest/media_test/run.sh
tools/hosttest/modeMedia_test/run.sh
tools/hosttest/audio_test/run.sh
```

2026-12-31：`pxLayer_test` **ALL PASS**（148 PASS）；`media_test` ALL PASS；
`modeMedia_test`（orchestration＋example 生成素材）ALL PASS；`audio_test`
**ALL PASS（5940 checks）**；全套 `tools/hosttest/run_all.sh` 全過。Firmware：
`ESP32-S3-Control-Panel-F` 同 `ESP32-S3-Matrix` build 成功（詳情見 status §7.1003）。
**未有 hardware 播放驗證**。

2027-01-02（控制權搬去 player_task 後）：

- `modeMedia_test/sched_test.c` 改為 state-driven：直接 compile
  `player_task/nc_player_mode.c`＋`sys/mode/nc_mode_media_state.c`，用 strong stubs
  代替 `nc_player_play_track／stop` 同 `nc_audio_mode_start／stop`；覆蓋冇 state、
  audio 參數傳遞、video `delay_frames`、同一 playback 唔重播、換場先 stop、
  PAUSED／mode 尾／valid=0 收 session、video-only／audio-only、reset、seqlock。
  `modeMedia_test` **ALL PASS**；`tools/hosttest/run_all.sh` 全套全過。
- Firmware build：`ESP32-S3-Control-Panel-F`（player 側）同 `ESP32-S3-Matrix`
  （content 側）都成功；CP-F ELF 有 `player_mode_loop`／`nc_player_mode_tick／
  reset`，Matrix ELF 有 `nc_mode_media_state_publish`，而 Matrix `nc_px_content.c.obj`
  冇 `nc_player_*`／`nc_audio_mode_*` undefined ref。**注意**：default project 冇一塊
  同時開 TFT player＋pixel content，所以兩邊分開 build 驗；未有 hardware 三路同播。

2027-01-02（prepare barrier 後；prep gate＋UI suspend 版本）：

- `modeMedia_test/sched_test.c` 改為 barrier state-driven（compile
  `nc_player_mode.c`＋`nc_mode_media_state.c`＋`nc_mode_media_prep.c`）：
  prep gate（prep_id!=0／valid=0／PAUSED）只 prepare 唔 release／唔播、video
  READY＋audio armed 才 ack、release 後
  delay_frames 控制 release、prepare fail／audio fail／backend 未 ready／audio-only／
  video-only／abort／新 prep_id／reset／legacy RUN（prep_id=0）／舊 prep ack 忽略；
  **ALL PASS**。冇新增 PREPARING enum；test 亦確認 snapshot prep gate 係 PAUSED。
- `audio_test` 加 `prepare/go barrier`：prepare 後 pump 回 0、唔開 sink／唔出
  sample；go 後才 pump；未 go 就 stop 即釋放；**ALL PASS（5780 checks）**。
  全套 `tools/hosttest/run_all.sh` 全過。
- Firmware build：CP-F（player）／Matrix（content+pixel）／臨時 combined
  `ESP32-S3-Control-Panel-F-All`（TFT+LVGL+player+pixel+content；build 完即刪）都
  成功；combined ELF 有 `nc_player_mode_available`、`nc_mode_media_prep_*`、
  `nc_player_prepare_track`、`nc_audio_mode_prepare/go`，`nc_px_content.c.obj` 的
  `nc_mode_media_prep_*` 有 resolve、`nc_player_mode_available` 係 weak ref。
  另 build 臨時 **TFT+player 冇 LVGL**（`ESP32-S3-Control-Panel-F-NoLvgl`，
  `lvgl=false`；build 完即刪）成功（image 1.6 MB／剩 60%），weak
  `nc_ui_display_suspend` NULL 都 link 到；證 display 模式冇 LVGL 的通用路徑。
- 真機（CP-F，臨時 instrumentation build，**UI suspend 前**）：用真正
  `player_mode_loop`＋`player_loop` 經 prep gate→release 播 `/data/media/a.avi`
  （160×120、8f mode / 2 source frames）：prepare 開始→video ack **225.8 ms**
  （包 200 ms mix_begin＋probe/open/decode0）、release 後 playback 完成；
  `prepare ready` 之後 15 ms `video release`。缺檔（`nope.avi`）：prepare **11.7 ms**
  fail、冇 release、action 回 -1。
- 真機（CP-F，**UI suspend 後**）：`/ui/action`＝`player.play 0` 播
  `/data/media/a.avi`：action→`player_mix: session begin（UI=suspended）` **106 ms**
  （包 media library scan）、session end 見 `UI resumed`＋UI reload；舊 direct-track
  build action→mix begin 約 212 ms（200 ms 固定 wait）。即 display 模式 LVGL 經
  通用 hook 停用、固定 200 ms 已移除。
- **仍未做真機三路同播**：audio barrier／pixel prebuf／content prep gate 只經
  host test 或 build 驗；冇一塊板同時 TFT＋LED＋audio。combined／NoLvgl build 只
  證明 compile／link，未上板；audio backend 未開（controller ack skip 未在真機行）。
