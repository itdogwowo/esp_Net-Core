# mode-media — 自製靜態媒體素材示例

> 2026-12-31。全部素材由 [`generate.py`](generate.py) 現場生成，無外部／版權內容。
> 用途：驗證 mode JSON 的 `pixel.tracks`／`video.tracks`／`audio.tracks` 同
> firmware 的 range／timeline 規則；**唔係**某塊 board 的 burn-in 素材。

| 檔案 | 內容 |
|---|---|
| [`pixel/show.bin`](pixel/show.bin) | 8×8 RGBW raw，4 B/px，32 格（每格 256 B） |
| [`video/demo.avi`](video/demo.avi) | MJPEG AVI，160×120，10 fps，8 frames |
| [`audio/tone.wav`](audio/tone.wav) | WAV，44.1 kHz／16-bit／stereo，1.0 s（前 0.35 s 440 Hz、之後 660 Hz） |
| [`modes/media_demo.json`](modes/media_demo.json) | 一個 mode 同時有 pixel／video／audio tracks |

重新生成：

```bash
python example/mode-media/generate.py
```

AVI 的 JPEG 編碼用 Pillow；其餘只用 Python 標準庫。

## Mode 時間軸

`System.frame_interval_ms = 20`（預設）時，`frames` 係 **mode 格**：

| 路 | `start_frame`（檔內） | `delay_frames` | `frames`（mode 格） | 實際播放 |
|---|---|---|---|---|
| pixel | 2（.bin frame） | 0 | 30 | 30 格 `.bin`（檔內 2..31），即 600 ms |
| video | 1（video frame） | 2 | 30 | 600 ms → 10 fps × 0.6 s = 6 個 source frame（1..6） |
| audio | 4410（WAV sample frame＝0.1 s） | 2 | 30 | 600 ms → 26460 samples（start 4410..30869） |

`maxF = 32`，所以 mode 一輪 = `max(pixel 30, video 2+30, audio 2+30, maxF 32)` = 32 mode 格（640 ms）。
`pixel` delay 0 即時出；video／audio 等 mode 行到第 2 格才開始。

## 上傳位置示例

mode JSON 內用緊的係 device 路徑；如要喺板上試，按 board 的 storage 放：

| mode JSON `file` | 對應本目錄 |
|---|---|
| `/sd/media/show.bin` | `pixel/show.bin` |
| `/sd/media/demo.avi` | `video/demo.avi` |
| `/sd/audio/tone.wav` | `audio/tone.wav` |

mode JSON 本身放 `/data/pixel/modes/media_demo.json`。冇 SD 的 board 要改去
`/data/media/...`（player 的兩個 root 係 `/sd/media`、`/data/media`）。

## 已驗證／未驗證

- host：`tools/hosttest/modeMedia_test/run.sh` 用呢三份生成素材驗 parser、mode steps、
  pixel geometry／delay／EOF、video range 換算、WAV header／range。
- firmware：`nc_px_mode_steps*`、pixel track paint、player track API 各自入 host／build；
  目前 repo **冇一個 default project 同時 build 到 pixel＋TFT player＋audio**，亦冇
  板有 PCM5102／I2S speaker，所以真機三路同時播未驗證。詳情見
  [`docs/03_notes/mode-media-tracks.md`](../../docs/03_notes/mode-media-tracks.md) §6。
