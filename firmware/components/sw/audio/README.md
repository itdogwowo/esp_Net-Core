# sw/audio — mode JSON `audio.tracks` 播放 runtime（2026-12-31）

> **狀態**：host 測試／target compile 已過；**未上板、未聽過聲**（冇 board 開過 I2S／PCM5102）。
> 硬件路徑（I2S）只做過 build，唔可以當真機驗證。

## 1. 檔案／分層

| 路徑 | 作用 |
|---|---|
| `include/nc_wav.h`、`nc_wav.c` | 純 C WAV header reader：RIFF/WAVE、`fmt `／`data` chunk、PCM 16-bit、mono／stereo、natural frame count、未知 chunk 跳過、截短／串流 `data` size 處理 |
| `include/nc_audio.h`、`nc_audio_mode.c` | 公開 API＋mode session：`start`／`stop`／`pump`／`status`／`steps`＋可插 sink backend（host mock／firmware I2S／null） |
| `include/nc_audio_engine.h`、`nc_audio_engine.c` | 4 軌 s16 定點混音、per-track delay／start_frame／frames／volume、global soft limiter、timeline |
| `Kconfig` | `CONFIG_NETCORE_AUDIO`（task 原始碼開關）＋I2S／GPIO 設定（全部 default off／-1） |
| `../../tasks/audio_task/` | FreeRTOS loop：註冊 I2S（或明示 null）sink，`nc_audio_mode_pump()` 寫 PCM |

`sw/audio` 唔識 FreeRTOS／I2S；輸出經 `nc_audio_sink_t` callbacks。所以 host test
可以用 mock sink 行**同一條** `nc_audio_mode_start → pump → status → stop` 路徑。

## 2. 契約（同 `nc_audio.h` 頂部一致）

- **格式**：PCM 16-bit WAV，sample rate **必須 44100**，channels 1／2。
  - stereo 原樣；**mono → upmix 做 stereo（L=R=mono）**。
  - 非 PCM（float／extensible）、非 16-bit、非 44.1k、>2ch → **明示拒絕**，唔 resample。
  - `WAVE_FORMAT_EXTENSIBLE`（0xFFFE）當非 PCM 拒絕。
- **start_frame**：WAV sample frame（stereo 一對 L/R＝1 frame；mono 一個 sample＝1 frame）。
- **長度**：`frames > 0` → `samples = floor(frames * frame_ms * 44100 / 1000)`；
  `frames == 0` → 由 `start_frame` 到實際 EOF。
  格 `k` 的 sample 邊界 `B(k) = floor(k * frame_ms * 44100 / 1000)`；
  timeline 總長 = `B(max(delay_frames + frames))`（natural 就用
  `delay_frames + ceil(avail / (frame_ms*44100/1000))`）。
- **delay**：track 由 global sample `B(delay_frames)` 開始；之前輸出靜音。
- **volume**：`gain = volume*32768/100`；`term = (sample*gain) >> 15`（算術右移）。
- **audio.limit**：`lim = limit*32768/100`；4 軌 term 加埋（int32）之後：
  `s>lim → lim+((s-lim)>>2)`；`s<-lim → -lim+((s+lim)>>2)`；最後 clamp 去 s16
  `[-32768, 32767]`。soft-knee 同舊 `mp_Net-Core` `dj_task` 一樣；唯一分別係舊
  code 用 ptr8 寫入會 wrap，呢度明示飽和。
  ⚠ `limit=0` = 門檻 0（唔係靜音）：正 sample 變 `s>>2`、負 sample 算術右移
  （同舊 `dj_task` 一致）；要靜音用 `volume=0`。
- **錯誤策略**：任何一軌檔案缺失／格式錯／`start_frame >= natural`／`frames`
  超出剩餘 sample → `nc_audio_mode_start()` **fail closed**（唔會只播其餘 track），
  error code 回 caller、每軌錯誤留 `nc_audio_mode_status()`；已開 FILE* 全部即關。
- **播放中檔案被截短**：該軌補靜音＋`truncated=true`，其他軌照播（code path 有，
  但 host test 冇直接覆蓋；natural EOF 同 header 寫大過實際檔案有覆蓋）。
- **唔支援**：resample、8／24／32-bit、float、extensible、>2 channels、loop。

## 3. 公開 API（`include/nc_audio.h`）

```c
// player_task mode controller（nc_player_mode.c）用；signature 同 weak-link 一致。
esp_err_t nc_audio_mode_start(const nc_px_audio_track_t *tracks, uint8_t n,
                              uint8_t limit, uint16_t frame_ms);
void      nc_audio_mode_stop(void);
void      nc_audio_mode_status(nc_audio_status_t *out);

// 估算 audio 部分要幾多 mode 格（給 pixel／content 計 mode steps）：
//   frames>0 → max(delay_frames + frames)（唔開檔）
//   frames=0 → parse WAV header → delay_frames + ceil(avail / (frame_ms*44100/1000))
//   任何 track 唔合法／讀唔到就略過；全部唔得回 0。
uint32_t  nc_audio_mode_steps(const nc_px_audio_track_t *tracks, uint8_t n,
                              uint16_t frame_ms);
```

`nc_audio_mode_start()` 喺返回前已**複製所有 track 欄位、驗證、打開 FILE***；
caller 個 array 之後可以即刻改／覆蓋（`nc_player_mode` 的 static array 重寫安全）。
`stop()` 非阻塞：pending 即釋放；playing 由 audio task 喺下個 pump chunk 收尾。
`status` 有 `active／state／end_reason／err／sink_kind／sink_name／total_mode_frames／
total_samples／rendered_samples／每軌 state+err+play_samples+...`。

Backend（audio_task／host mock 用；player controller 唔使理）：

```c
esp_err_t nc_audio_backend_register(const nc_audio_sink_t *sink);
int       nc_audio_mode_pump(int16_t *buf, size_t frames, uint32_t timeout_ms);
```

`nc_audio_mode_pump()`：audio task loop 每輪叫（buffer 256 stereo frames ≈5.8 ms）；
回 `1` 有寫、`0` 冇 session／今次收咗尾、`<0` sink／IO error。

## 4. 整合（Lead 做）

### 4.1 CMake（已經做咗）

- `firmware/CMakeLists.txt`：`components/sw/audio` 已在 `_nc_extra_dirs`；
  `audio_task` 已在 `NC_TASK_COMPONENT_NAMES`。
- **重要**：`CONFIG_NETCORE_AUDIO` **唔可以**用嚟做 component CMake 的
  `if(CONFIG_...)` 條件（第一次 configure 時 `CONFIG_*` 未生成，會靜靜行錯 branch；
  實測 `audio_task` 曾因此漏 `PRIV_REQUIRES`，build 報 `esp_timer.h` 未 declared）。
  所以 `audio_task/CMakeLists.txt` 無條件列 deps（`task audio`＋
  `freertos esp_timer log esp_driver_gpio esp_driver_i2s`），原始碼本身用
  `#if CONFIG_NETCORE_AUDIO` 開關。`CONFIG_NETCORE_AUDIO=n` 時 object 係空，
  linker 唔會拉未用 I2S symbol。

### 4.2 Kconfig（`sw/audio/Kconfig`；全部 default off）

出聲（PCM5102 之類）最少要：

```
CONFIG_NETCORE_AUDIO=y
CONFIG_NETCORE_AUDIO_I2S=y
CONFIG_NETCORE_AUDIO_I2S_BCK_GPIO=9      # 例；要揀該板未用 output GPIO
CONFIG_NETCORE_AUDIO_I2S_WS_GPIO=10
CONFIG_NETCORE_AUDIO_I2S_DOUT_GPIO=11
CONFIG_NETCORE_AUDIO_I2S_XSMT_GPIO=12    # 可選：PCM5102 soft-mute，拉高出聲
# CONFIG_NETCORE_AUDIO_I2S_MCLK_GPIO=-1  # 可選 MCLK；PCM5102 SCK 接 GND 時唔接
```

- 只開 `CONFIG_NETCORE_AUDIO=y`（I2S 唔開）→ audio task 用**明示 null sink**
  （照行時間軸、唔出聲；log warning；`status.sink_kind=null`）。用嚟做無硬件 smoke。
- `CONFIG_NETCORE_AUDIO_I2S=y` 但 BCK／WS／DOUT 無效 → **唔註冊 backend**（大聲
  error log），`nc_audio_mode_start()` 回 `ESP_ERR_NOT_SUPPORTED`；唔會靜默 null。
- I2S 格式固定：Philips standard mode、master、16-bit、stereo、44.1 kHz；
  DMA `auto_clear=true`（冇 data 時送 0）。舊 `mp_Net-Core` 的 BCK=9／WS=10／
  DOUT=11／XSMT=12 只係舊板例子，**唔係本 repo board 事實**。
- I2S 未入 `hardware.json` parsing／task claims；**撞腳唔會自動擋**，要人手核對。

### 4.3 tasks.json

`audio_task` 要真正跑，project 的 `data/config/tasks.json` 要有：

```json
{ "name": "audio_task", "level": 4, "affinity": [0, 1], "prio": 5, "watchdog": false }
```

- `level >= 0` 且 affinity 非 `[0,0]`：task 先會跑（`slot_will_run`）；`audio_loop`
  第一輪先註冊 backend。只係 Kconfig 開但 tasks.json 冇 entry／level<0／affinity
  `[0,0]` → task 唔跑（on_start／loop 都唔開）→ backend 未註冊 →
  `nc_audio_mode_start()` 回 `ESP_ERR_NOT_SUPPORTED`（唔會扮有聲）。
- 所有 default project 都應加 `audio_task` 一條（唔開聲就 `level: -2` 或 `-1`），
  否則 component 仍會編入（`CONFIG_NETCORE_AUDIO=n` 時係空 object；開咗就有
  `esp_driver_i2s` deps，建議 default 列齊）。
- stack 6144 internal（要讀 FAT／SPI flash，唔放 PSRAM）；prio 5；affinity 建議
  `[0,1]`（跟 player_* 一致）或按板調。

### 4.4 mode 時間軸

player_task 的 `nc_player_mode.c` 喺 mode start 一次過交全部 tracks
（`nc_audio_mode_start()`），backend 自己處理 delay；`stop()` 收。
2027-01-02 prepare barrier：player controller 先用
`nc_audio_mode_prepare()` 做齊開檔／header 驗證／seek／armed（pump 見 armed 回 0、
唔開 sink、唔出聲），content 收齊 video／audio ack release 之後才
`nc_audio_mode_go()` 由 sample 0 開始；`nc_audio_mode_start()` 舊語義不變。
`frames=0`（natural）audio 的 mode 長度：`nc_px_mode_steps()` 現時只計 `frames>0`；
要支援 natural audio 到尾，content／pixel step 計算可以 weak-link
`nc_audio_mode_steps(mode->audio_tracks, mode->naudio_tracks, frame_ms)` 取 max
（記得套 maxF precedence）。`frames>0` 已由 pixel layer 計。

## 5. Host test（`tools/hosttest/audio_test/`）

```bash
bash tools/hosttest/audio_test/run.sh
```

- fixtures：`data/*.wav` 由 `gen_fixtures.py` 自家生成（44.1k／16-bit；sine／
  pattern／mono／LIST chunk／stream 0xFFFFFFFF／truncated header／各式壞檔）。
- 覆蓋：WAV header／chunk／natural count、missing／bad format／48k／range／args
  fail-closed、start_frame／frames／delay 逐 sample 對、natural EOF、odd frame_ms
  邊界、mono upmix、2 軌 mix、volume、soft-knee、4 軌 clamp、pending replace、
  stop pending／playing、sink open／write error、mode steps、fd 冇漏。
- 實測（WSL，gcc）：`ALL PASS (5940 checks)`；同一份 test 用
  `-fsanitize=address,undefined` 亦 `ALL PASS`（冇 leak／UB report）。
- `run_all.sh` 已加 `audio_test`（Lead 做）。
- 實測 `bash tools/hosttest/run_all.sh` 全套通過（`audio_test OK`；2026-12-31）。

## 6. Target compile 證據（WSL，IDF v6.1.1）

1. `/tmp/audio_probe`（獨立 IDF 測試 project，只放 `sw/audio`＋`audio_task`＋
   pixel/task 最小 stub）：ESP32-S3 target build 過三種 config：
   `AUDIO=y/I2S=n`、`AUDIO=y/I2S=y`（pins 9/10/11/12）、`AUDIO=n`。
2. **真 firmware**：`firmware/` 用 ESP32-S3-Matrix、`CONFIG_NETCORE_AUDIO=y`＋
   `CONFIG_NETCORE_AUDIO_I2S=y`（BCK=9/WS=10/DOUT=11/XSMT=12）build **RC=0**，
   image `0x111fd0`（partition 29% free）；`nc_audio_mode_start/stop/pump/
   backend_register` 同 `audio_loop` 都在 ELF `nm` 見到。
   ⚠ 呢個 build 用 `/tmp` build dir＋`NC_EXTRA_DEFAULTS`，冇改 repo 任何 project
   config；`tasks.json` 未加 `audio_task` entry，所以 runtime 唔會開 loop（見 §4.3）。

## 7. 限制／未做

- **未上板**：I2S 路徑只 compile；未聽過聲、未量過 underrun／pop／DMA 行為。
  PCM5102 的 XSMT 時序、`i2s_channel_disable` 喺有 queued data 時會否 click 都未驗。
- 冇 hardware.json／claims 的 I2S 腳位管理；冇 runtime 調音量／pause-resume。
- 冇 resample／24-bit／8-bit；`WAVE_FORMAT_EXTENSIBLE` 拒絕。
- 一條 track 失敗 = 成個 audio session fail closed（Lead 可選擇 log 後照播視覺）。
- 播放中檔案被截短的 short-read 路徑有 code 但冇 host test 覆蓋。
- `audio_test` 只用 mock sink；`audio_task` 的 FreeRTOS／I2S code 未被 host test
  執行（只 target compile）。
