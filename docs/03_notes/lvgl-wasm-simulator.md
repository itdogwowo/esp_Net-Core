# LVGL 9.6 WebAssembly 模擬器（真 LVGL）

## 目標
左邊 pane 用**真 LVGL**（Emscripten/WebAssembly），右邊維持 HTML 設計。
不是 JS 重新實作；字型、widget、layout 都是 LVGL 本身。

## 已驗證（2026-12-06）

- emsdk **7.0.3**（`~/emsdk`，`emcc --version` OK）
- [lvgl/lv_web_emscripten](https://github.com/lvgl/lv_web_emscripten)
- LVGL **v9.6.0**（與 firmware managed component 同版）
- build 設定：
  - `lv_conf.h`：`LV_USE_LOTTIE=0`、`LV_USE_VECTOR_GRAPHIC=0`、`LV_USE_THORVG_INTERNAL=0`
  - CMake：`-DCONFIG_LV_USE_THORVG=OFF`，移除 `lvgl_thorvg` link
  - 移除 `-s SINGLE_FILE=1`（single-file base64 會 decode 失敗；
    分開 `index.js`＋`index.wasm` 正常）
- 結果：`index.html` 2.6K、`index.js` 360K、`index.wasm` 1.5M，
  瀏覽器顯示 LVGL v9.6.0 Widgets demo（見 `docs/assets/lvgl-wasm-demo-2026-12-06.png`）。

## 重現

```bash
git clone --recursive https://github.com/lvgl/lv_web_emscripten.git /tmp/lv_web_emscripten
cd /tmp/lv_web_emscripten/lvgl && git fetch --depth 1 origin tag v9.6.0 && git checkout v9.6.0
# 依上面改 lv_conf.h / CMakeLists.txt
cd /tmp/lv_web_emscripten && mkdir build && cd build
source ~/emsdk/emsdk_env.sh
emcmake cmake .. -DLVGL_CHOSEN_DEMO=lv_demo_widgets -DCONFIG_LV_USE_THORVG=OFF
emmake make -j4
python3 -m http.server 8099
# http://127.0.0.1:8099/index.html
```

## 下一步（未做）
1. 寫 `sim_main.c`：SDL window 320×240、載入 `ui_design` page JSON、建 LVGL widget、
   載入 `zh_hant_16.bin`（LVGL binfont）
2. 輸入：rotary/confirm/back → LVGL group／focus（同 firmware nav 對齊）
3. 把 `index.html/js/wasm` 接入 WebMaster 左 pane（iframe 或 module）
4. 先做 `control_panel` 一頁 proof，再逐頁接
