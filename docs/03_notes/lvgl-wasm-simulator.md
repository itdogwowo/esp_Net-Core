# LVGL 9.6 WebAssembly 模擬器（真 LVGL）

## 目標
左邊 pane 用**真 LVGL**（Emscripten/WebAssembly），右邊維持 HTML 設計。
不是 JS 重新實作；字型、widget、layout 都是 LVGL 本身。

## 已驗證（2026-12-09 重寫 build）

- emsdk **7.0.4**（Windows／macOS 都可以；`emcc --version` OK）
- [lvgl/lv_web_emscripten](https://github.com/lvgl/lv_web_emscripten) 的 CMake 結構
  ＋ LVGL **v9.6.0**（與 firmware managed component 同版）
- build 設定（詳見 `web_tools/wasm/README.md`）：
  - `lv_conf.h` 由 **LVGL 9.6 的 `lv_conf_template.h`** 生成（唔好用舊版 lv_conf）：
    `#if 1`、`LV_MEM_SIZE 262144`、`LV_COLOR_FORMAT_DEFAULT LV_COLOR_FORMAT_XRGB8888`、
    `LV_USE_SDL 1`；LOTTIE／VECTOR／THORVG 保持 0。
  - CMake：只 link `lvgl`＋`SDL2`、project-wide `-sUSE_SDL=2`；
    `CONFIG_LV_BUILD_DEMOS/EXAMPLES/THORVG=OFF`；**唔用** `-sSINGLE_FILE`。
  - 輸出用版本化基名（`index_20261209e.html/js/wasm/data`）。
- `sim_main.c`（通用 interpreter）：
  - 讀 `/data/pages/<id>.json`，建 `obj`／`label`／`slider`／`bar`＋`scroll` 容器。
  - `doc.nav` 做 focus；旋鈕移焦點／捲動；確認＝`postMessage` 上報 `on_press`
    action（`page.enter` 由 WebMaster 換頁）；`focus` 上報 footer。
  - `control_panel` 頁保留輪式模式＋亮度 harness（兩段式操作）。
  - 焦點框喺 `lv_layer_top()`，品牌綠／編輯中琥珀；`sim_debug()` 有 edit bit。
- 結果：`index_20261209e.html` ~0.9K、`.js` ~185K、`.wasm` ~1.2M、`.data` ~180K；
  9 個 renderdock 復現頁全部可以用真 LVGL 操作（focus／scroll／確認／返回）。

## 重現
見 `web_tools/wasm/README.md`（emsdk → lv_web_emscripten＋LVGL 9.6 → 本目錄的
CMakeLists／shell／sim_main／cJSON → preload 字型 → build → 複製版本化產物）。

## 下一步（未做）
- `list`／`switch`／`chart`／`icon` 未支援（唔會出現喺真 LVGL 模擬器；右邊 HTML 設計仍可見到）。
- 真 firmware runtime action（0x310x）未在 wasm 執行；action 交 WebMaster JS 處理／toast。
- 逐頁把設計稿翻譯去 `ui_design/pages/*.json`＋build 上板（wasm 模擬器只係驗稿工具）。
