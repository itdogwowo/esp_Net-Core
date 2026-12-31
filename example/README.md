# example — 第一個版本嘅小範例

呢個目錄係「**上載就用得**」嘅完整例子：每子目錄有齊板上 `/pixel/` 嘅檔案、
一個上載腳本、同埋一段短說明。跟住 release 走。

## 例子一覽

| 例子 | 板 | 內容 |
|---|---|---|
| [matrix-dvd8](matrix-dvd8/) | **ESP32-S3-Matrix**（8×8＝64 顆 WS2812B、一條鏈 GPIO14） | `dvd_effects` NCE ＋ 成套 `/pixel` 四層檔；一粒色點以 DVD 式喺 8×8 彈跳、撞邊轉色、亮度 85/255 |
| [mode-media](mode-media/) | 任意支援靜態媒體 track 的 build；素材係自製 | 生成嘅 `.bin`／`.avi`／`.wav`＋一個三路 mode JSON；用嚟驗 track 格式／切割 rule（唔係 burn-in 素材） |

## 快速試（matrix-dvd8）

前提：

- 板係 **`v0.1.0` tag clean build 嘅 Matrix 映像**（default `ESP32-S3-Matrix` project）：
  **release**（1,054,032 B；`fw=v0.1.0`，SHA-256 見 GitHub Release）或者 **tests** build 都得。
  `--tests` 只多 0xF0xx 測試指令；NCE／NCM／WAMR 已入 release。
- WebMaster 已經行緊（預設 `http://127.0.0.1:8011`），板 connected（例如 COM5）。

```bash
python example/matrix-dvd8/upload.py
```

腳本會：對 `/api/manifest` 只上載未一致嘅檔 → （如果板上有 `.nce` 運行緊，會先刪
`/pixel/effects/*.nce` → reboot，等冇 NCE 先上載，避免 auto-reload 搶佔）→
`POST /api/reboot` → 等重連 → 讀 `0xF06B` snapshot 驗 `mode=dvd8`、1 粒非黑、
顏色係亮度 85 嘅 palette。見到 `✓ 重現成功` 即係完成（12 個檔一致嗰陣會 skip 上載、
直接 reboot＋驗證）。想手動上載／改參數／自己 build，睇
[matrix-dvd8/README.md](matrix-dvd8/README.md)。

## 檔案係點嚟

- `matrix-dvd8/pixel/` 係 **2026-12-22 由板上 `/pixel/` 原封抄落嚟**（12 檔，
  size／sha256 對過 `/api/manifest`），包括 `registry.json`（list=`["dvd8"]`）、
  `modes/dvd8.json`、`map/matrix.json`、`effects/effects.json`、`effects/dvd_effects.nce`
  同三個舊 mode（`rgb_breath`／`rainbow`／`white_breath`）。
- 效果源碼喺 [`modules/effects/dvd_effects/`](../modules/effects/dvd_effects/)；
  `dvd_effects.nce` 用 `python tools/ncm_build.py dvd_effects` 單獨 build（唔使 rebuild 映像）。
- 上載完 **reboot** 才生效（正常程序；唔靠熱 reload）。
