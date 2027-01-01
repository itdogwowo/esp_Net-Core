# mode JSON：靜態媒體 tracks（pixel／video／audio）

> **用途**：定案 mode JSON 的靜態媒體格式——一個 mode 可以同時指定本地 pixel 效果、
> `.bin` pixel 流、video 同 audio。三路各自有獨立 `start_frame`／`delay_frames`／`frames`。
> **狀態**：2027-01-02。格式、parser／validator、scan、pixel `.bin` runtime、
> video track range、audio WAV engine 已實作；播放控制權 2027-01-02 搬去
> `player_task`（`player_mode_loop` 訂閱 `nc_mode_media_state`），render／pixel
> 只發佈狀態。host tests 及 firmware builds 通過。**未上真機**：repo 冇一塊 board／project 同時有 TFT＋LED＋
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

- **播放控制權（2027-01-02）**：content tick 只發佈 `nc_mode_media_state`（token／mode／
  observed step／play_state／tracks，seqlock）；`player_task` 的 `player_mode_loop`
  （10 ms，`nc_player_mode.c`）訂閱，自己決定開始／停止 video 同 audio。
  apply／restart 成功、token +1 → 新 session；pause／stop／fallback／mode 行到
  `steps_total`（state valid=0）→ 收 session。render／pixel 唔直接 call player／audio API。
- **pixel.tracks**：paint 直接讀 raw `.bin` 寫 `prd` ring；每 mode 格一格，按
  `frame_interval_ms` 排 deadline（第一格即出）。`delay_frames` 前、`frames` 完咗、
  檔尾、或 `start_frame` 越界 → 該格出黑（steps 照行）。raw 畫面**原樣輸出，唔做
  white mix**。檔案缺失／大細唔係 `px×4` 整數倍 → apply 失敗（fallback）。
- **video.tracks**：player controller 見 observed mode step 到 `delay_frames` 才 call
  `nc_player_play_track(file, start_frame, frames, frame_ms)`；player backend 用
  `ceil(frames_mode × frame_ms × fps / 1000)` 計 source frames，clamp 到檔尾。
  `start_frame` 越界 → player async error（log＋status.err）；範圍過長會 clamp。
- **audio.tracks**：player controller 喺 mode start 一次過交 audio engine；每 track 自己按
  `delay_frames`（mode 格）／`frames`（mode 格）／`volume` 排時間軸。
  `frames>0` 的 samples = `floor(frames×frame_ms×44100/1000)`；`frames=0` 播到 WAV EOF。
  接受 44.1 kHz／16-bit PCM 的 mono／stereo，mono upmix；其他格式明示拒絕。
- **media-only mode**（冇 `map`／`nentry=0`，只有 video／audio 或 pixel.tracks）：
  scan 接受；paint 照樣每 mode 格出黑／raw frame 帶正確 mode/step/epoch tag，
  content 用嚟計 steps、觸發 video delay、收 mode tail。
- `frames=0` 的自然長度：pixel track 由 apply 時檔案大小計（`start_frame..EOF`）；
  video／audio 的 backend 會播到 EOF，但 **mode timeline 唔知自然長度**（貢獻 0），
  除非有 `maxF` 或其他 track 提供長度；media-only 而兩者皆無時 mode 唔會自動結束。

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
  token／mode／step／play_state／tracks，發佈前 copy track，唔留 mode table pointer
  （reload free 安全）。舊 `render_task/nc_mode_media.c` 已刪除。
- [`nc_player_mode.c`](../../firmware/components/tasks/player_task/nc_player_mode.c)＋
  [`nc_player.c`](../../firmware/components/tasks/player_task/nc_player.c)：
  player_task 新增 `player_mode_loop`（10 ms、stack 4096）→ `nc_player_mode_tick()`：
  apply／restart token 觸發新 session、audio 喺 mode start 一次過交、video 等
  `delay_frames` 到才 `nc_player_play_track()`、mode end／pause／stop／fallback
  收 video＋audio。`player_task` 獨佔 `nc_player_play_track／stop` 同
  `nc_audio_mode_start／stop` 控制權；`audio_task` 只做 sink／pump。
  `pixel.tracks` raw `.bin` 仍由 `pixel_paint_task` 直接讀寫 LED ring
  （pixel-only build 冇 player_task，而且只有 paint 可以寫 LED ring）。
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
