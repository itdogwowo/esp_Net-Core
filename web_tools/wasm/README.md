# 真 LVGL WebAssembly 模擬器（左 pane）

`web_tools/webmaster/static/wasm/lvgl/` 係 build 產物（index.html/js/wasm/data），
由 **LVGL v9.6.0**＋官方 `lvgl/lv_web_emscripten`＋`sim_main.c` 編成。

## 現況
- `sim_main.c`：SDL 320×240；cJSON 讀 `/data/page.json`；建 obj/label/slider/bar；
  載入 `zh_hant_16.bin`／`icons_16.bin`（LVGL binfont）；SDL mouse/keyboard 入 group。
- 目前 page 固定為 `ui_design/targets/renderdock-glass/fw/control_panel.json`
  （build 時 `--preload-file` 打包入 `index.data`）。
- WebMaster 左 pane 用 `<iframe id="lvglWasmFrame">` 載入；「真 LVGL」按鈕可切回 JS canvas。

## 重建
```bash
# 1) emsdk
git clone https://github.com/emscripten-core/emsdk.git ~/emsdk
cd ~/emsdk && ./emsdk install latest && ./emsdk activate latest

# 2) 官方 port＋LVGL 9.6
git clone --recursive https://github.com/lvgl/lv_web_emscripten.git /tmp/lv_web_emscripten
cd /tmp/lv_web_emscripten/lvgl && git fetch --depth 1 origin tag v9.6.0 && git checkout v9.6.0

# 3) lv_conf.h：LV_USE_LOTTIE=0、LV_USE_VECTOR_GRAPHIC=0、LV_USE_THORVG_INTERNAL=0
#    CMakeLists：sources=sim_main.c cJSON.c；只 link lvgl+SDL2；
#    LINK_FLAGS 加 --preload-file page.json@/data/page.json（字型同）
#    （關 SINGLE_FILE；thorvg 用 -DCONFIG_LV_USE_THORVG=OFF）

# 4) build
cd /tmp/lv_web_emscripten && rm -rf build && mkdir build && cd build
source ~/emsdk/emsdk_env.sh
emcmake cmake .. -DCONFIG_LV_BUILD_DEMOS=OFF -DCONFIG_LV_BUILD_EXAMPLES=OFF -DCONFIG_LV_USE_THORVG=OFF
emmake make -j4
# 建議用版本化檔名（避免瀏覽器 cache 舊 js 配新 wasm 而 abort）：
# cp index.html index.js index.wasm index.data … 並在 index.html／iframe src 加版本
```

## 下一步
- page 選擇／項目切換要通知 wasm（query 或 JS API 重新載入 page）
- rotary／confirm／back 要接到 LVGL group（同 firmware nav 一樣）
- binfont 換頁／主題、slider 值綁定


## 已知陷阱（2026-12-06）
- 直接把同名 `index.js/wasm/data` 覆蓋，瀏覽器會 cache 舊 js 配新 wasm → wasm abort、
  左 pane 空白。解法：每次 build 用版本化檔名（例如 `index_20261206e.*`）＋iframe src 指新檔。
- 事件 callback 用 `LV_EVENT_ALL` 會收到 `LV_EVENT_DELETE`；在 delete 時改 style 會
  memory out of bounds。focus 外框只處理 `LV_EVENT_FOCUSED`／`DEFOCUSED`。
