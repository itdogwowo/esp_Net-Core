# mode JSON：靜態媒體 tracks（pixel／video／audio）

> **用途**：定案 mode JSON 的靜態媒體格式——一個 mode 可以同時指定本地 pixel 效果、
> `.bin` pixel 流、video 同 audio。三路各自有獨立 `start_frame`／`delay_frames`／`frames`。
> **狀態**：2026-12-31。格式、parser／validator、host test 已實作；**playback runtime 未接**，
> 所以 mode loader 暫時對含 media tracks 嘅 mode fail-closed（見 §6）。
> **類別**：設計筆記（03_notes）。
> **相關**：[`mode-catalog.md`](mode-catalog.md)（播放佇列／maxF／play_loop 等）、
> [`../00_pm/status.md`](../00_pm/status.md) §7.1002。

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
- mode JSON **唔寫** `fps`、per-track `loop`、`start_ms`、`delay_ms`；播放速度、循環、
  整體起播時機由外層播放程序設定。mode 內部只寫格數。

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
- 現時 parser 只負責保存兩組數；兩者實際 precedence（例如 `maxF` 係唔係 overall cap）
  要等 playback runtime 落地時先定，見 §6。

## 5. 檔案格式／路徑

| 類型 | 路徑／內容 |
|---|---|
| `pixel` | `.bin`：raw RGBW，每 pixel 4 bytes，**無 header**；每幀＝裝置像素數 × 4；
  格式與舊 0x30xx stream 一致；多台不同像素數裝置要各自對應自己嘅檔案 |
| `video` | 現有 player 媒體根：`/sd/media`、`/data/media`；現時支援 MJPEG AVI／JPEG
  sequence／raw RGB565（見 [`nc_media.h`](../../firmware/components/sw/player/include/nc_media.h)） |
| `audio` | 舊契約建議 `/sd/audio/*.wav`（16-bit PCM／44.1 kHz／stereo）；其他格式由
  runtime 再接 |

路徑欄位只做「非空、長度」檢查；**檔案存在、格式、`start_frame` 越界、`frames`
超出檔案長度**屬 runtime 驗證，parser 唔碰 FS。

## 6. 實作現況（2026-12-31）

已做：

- [`nc_px_layer.h`](../../firmware/components/sw/pixel/include/nc_px_layer.h)：
  `nc_px_media_track_t`／`nc_px_audio_track_t`，`nc_px_mode_t` 加
  `pixel_tracks`／`video_tracks`／`audio_tracks`／`audio_limit`。
- [`nc_px_layer.c`](../../firmware/components/sw/pixel/asset/nc_px_layer.c)：
  parse `pixel`／`video`／`audio` 三個 section、`tracks[]`、`audio.limit`；
  上限、數字範圍、空路徑、`map`＋`pixel.tracks` 衝突都嚴格拒絕。
- [`nc_px_layer_scan.c`](../../firmware/components/sw/pixel/asset/nc_px_layer_scan.c)：
  掃描 mode 時，**含 media tracks 嘅 mode 暫時 fail-closed**（明示 log、`rejected`），
  因為三個 playback runtime 都未接；避免 load 完只播到 `map`、靜默漏 output。
- [`tools/hosttest/pxLayer_test/pxLayer_test.c`](../../tools/hosttest/pxLayer_test/pxLayer_test.c)：
  驗三個 tracks、預設值、上限、衝突、壞數字、空／過長路徑。

未做（下一階段）：

1. **pixel `.bin`**：現時 firmware 冇 0x30xx stream／raw frame 來源；要另接 ring 輸出 pipeline。
2. **video**：mode reporter 未 call player；mode 同 fullscreen player 的生命週期／時間軸未接。
3. **audio**：firmware 未有 I2S／WAV／混音；亦未有預設 project enable audio hardware。
4. **mode loader**：接好上述 runtime 之後，移除 §6 的 fail-closed gate；補 file／frame-range
   驗證、`maxF` 對各 output 的 precedence 同 auto queue 結尾規則。

所以呢份文件係「格式 + parser 已落地」，唔係「三路已經識播」。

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
```

2026-12-31：`pxLayer_test` ALL PASS（加入新 tracks 測試後）。
