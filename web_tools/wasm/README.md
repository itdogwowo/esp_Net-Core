# 真 LVGL WebAssembly 模擬器（左 pane）

`web_tools/webmaster/static/wasm/lvgl/` 係 build 產物（`index_20261209e.{html,js,wasm,data}`），
由 **LVGL v9.6.0** ＋ 官方 `lvgl/lv_web_emscripten` 的 CMake 結構 ＋ 本目錄的
`sim_main.c`／`CMakeLists.txt`／`shell.html` 編成（emsdk **7.0.4**、LVGL 9.6）。

## 現況（2026-12-09 重寫）

- **通用 interpreter**：`sim_main.c` 讀 `/data/pages/<id>.json` 的 ui_design spec，
  建真 LVGL widget 樹：
  - `obj`（支援 `bg2`＋`grad`、`opa`、border、shadow、`radius`、`scroll:true`）、
    `label`（`zh`／`zh_s`／`icon`，可 `align:"center"`）、`slider`、`bar`。
  - `scroll` 容器：子座標係內容座標，內部另建 content obj；focus 走出 viewport
    會自動捲（`lv_obj_set_y`）。主頁 7 行選單就係咁。
  - **focus 由 `doc.nav` 次序決定**；焦點框係 `lv_layer_top()` 上嘅綠色（編輯中琥珀）
    圓角框。`sim_debug()` 回 `(bright<<8)|edit`。
  - 確認／返回唔再由 wasm 自己換頁：`on_press` 的 action 用
    `postMessage({type:'dsh-lvgl', kind:'action', action, arg})` 交給 WebMaster；
    `kind:'focus'` 就上報焦點 index/count/id（footer 用）。
    - `page.enter` → WebMaster `enterPage()`（左右一齊切、寫返 URL、push history）。
    - 其他 action（`pixel.mode.select`／`theme.toggle`／`osd.toggle`…）→ WebMaster
      的 `runAction`（toast／狀態）。
    - `back` 由 WebMaster `simOp` 處理：編輯中先 `sim_back`，否則 studio `goBack()`
      （history 上一頁）。
  - **control_panel 頁保留舊 harness**：輪式模式（上下行、綠點、1/4、roll 動畫）、
    亮度 slider＋31 格 segments、兩段式確認／返回（同 firmware 操作一致）。
  - 其他頁全部有真 LVGL 焦點／scroll／四操作，唔再係靜態畫面。
- **動畫**：焦點框呼吸光環（border opacity 140↔255、700 ms 來回）＋換焦點
  260 ms ease-out-back 滑動；control_panel 模式輪 190 ms roll（前／中／後 label＋
  三粒綠點 translate_y ±7→0）＋中間綠點 scale 256→300 脈衝（reverse 140 ms）。
- WebMaster 在**執行期**把目前設計項目的復現頁寫入 MEMFS
  （`FS_createDataFile('/data/pages', '<id>.json', …)`），再
  `ccall('sim_load_page','<id>')` 重畫——換項目／換頁／改 JSON 都唔需要重新 build。
- WebMaster 左 pane 用 `<iframe id="lvglWasmFrame">`，**永遠係真 LVGL**；冇
  「真 LVGL ⇄ JS canvas」切換（JS 版對照＝右邊 HTML 設計；JS canvas 只留喺 DOM
  做內部 layout／元件樹計算，`display:none`）。
- 畫面大小：iframe 內 SDL canvas 仍然係 320×240；WebMaster 用注入 CSS 將
  `#canvas` 放大到左 pane 可用大小（`image-rendering:pixelated`），
  所以唔會再「細細塊」。

## 檔案

| 檔案 | 作用 |
|---|---|
| `sim_main.c` | 模擬器 C 源碼（通用 interpreter＋control_panel harness＋EM_JS 上報） |
| `cJSON.c/.h` | 讀 page JSON |
| `CMakeLists.txt` | Emscripten build 設定（只 link `lvgl`＋`SDL2`；`-sUSE_SDL=2`；版本化輸出；`--preload-file`） |
| `shell.html` | 320×240 canvas 外殼（`{{{ SCRIPT }}}`） |

## 重建（macOS／Linux／Windows 都可以）

```bash
# 1) emsdk（2026-12 用 7.0.4）
git clone https://github.com/emscripten-core/emsdk.git ~/emsdk
cd ~/emsdk && ./emsdk install latest && ./emsdk activate latest && source ./emsdk_env.sh

# 2) lv_web_emscripten ＋ LVGL 9.6.0
git clone https://github.com/lvgl/lv_web_emscripten.git /tmp/lv_web
cd /tmp/lv_web
git clone --depth 1 --branch v9.6.0 https://github.com/lvgl/lvgl.git lvgl
# 用本目錄的 CMakeLists.txt／shell.html 覆蓋 repo 的；刪 main.c／examplelist.c／mouse_cursor_icon.c
cp <repo>/web_tools/wasm/CMakeLists.txt .
cp <repo>/web_tools/wasm/shell.html .
cp <repo>/web_tools/wasm/sim_main.c .
cp <repo>/web_tools/wasm/cJSON.c <repo>/web_tools/wasm/cJSON.h .

# 3) lv_conf.h：由 LVGL 9.6 的 lv_conf_template.h 複製，改 5 個 define
#    #if 0 → #if 1（啟用內容）
#    LV_MEM_SIZE 262144
#    LV_COLOR_FORMAT_DEFAULT LV_COLOR_FORMAT_XRGB8888
#    LV_USE_SDL 1
#    LV_USE_FS_MEMFS 1 ＋ LV_FS_MEMFS_LETTER 65（'A'）← 必須！
#    （LV_USE_LOG／LOTTIE／VECTOR_GRAPHIC／THORVG 保持 0；不用 thorvg target）
#    ⚠️ 少了 MEMFS，lv_binfont_create_ex(buffer) 會直接 return NULL，
#       中文會全部變方格（LVGL fallback font 冇 CJK）；見下面「已知陷阱」。

# 4) preload 資料（字型＋韌體內建 fallback 頁）
mkdir -p data/pages
cp <repo>/ui_design/fonts/{zh_hant_16,zh_hant_12,icons_16}.bin data/
cp <repo>/ui_design/pages/control_panel.json data/pages/

# 5) build（Windows 用 MinGW Makefiles；macOS／Linux 可以 Ninja）
emcmake cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release \
  -DCONFIG_LV_BUILD_DEMOS=OFF -DCONFIG_LV_BUILD_EXAMPLES=OFF \
  -DCONFIG_LV_USE_THORVG=OFF -DLV_USE_FIND_PACKAGE=OFF -DLV_USE_PKG_CONFIG=OFF \
  -DLV_FETCH_DEPENDENCIES=OFF
cmake --build build -j4

# 6) 版本化輸出（CMake OUTPUT_NAME 已經係 index_20261209e）→ 複製去 WebMaster
cp build/index_20261209e.{html,js,wasm,data} <repo>/web_tools/webmaster/static/wasm/lvgl/
```

- **檔名一定要版本化**（`index_<date><rev>.*`）＋同步改
  `static/js/79-lvgl.js` 的 `WASM_SRC`、`static/index.html` 的 script version；
  瀏覽器 cache 舊 js 配新 wasm 會 abort（症狀：左 pane 空白）。
- 改了 export 清單（`EXPORTED_FUNCTIONS`）或 `EXPORTED_RUNTIME_METHODS` 要同步
  `CMakeLists.txt`：WebMaster 需要 `ccall`、`cwrap`、`UTF8ToString`、
  `FS_createDataFile`、`FS_createPath`、`FS_unlink` 同
  `_sim_load_page/_sim_rotary/_sim_confirm/_sim_back/_sim_debug`（另有
  `_sim_frame_info` 同 `_sim_font_info` 做除錯：回報焦點框座標／nav 狀態／
  字型載入同字形覆蓋，WebMaster 正常操作唔用）。
- 真 LVGL **只建** `obj`／`label`／`slider`／`bar`；`list`／`switch`／`chart`／
  `icon` 唔會出現喺真 LVGL 模擬器（右邊 HTML 設計仍可見到；復現稿要用呢四類砌）。
- 顏色只認 `0xRRGGBB`，theme token（`"bg"`／`"text"`）wasm 唔會 resolve。

## 已知陷阱

- **`lv_obj_get_coords()` 要 layout**：剛 build 完／捲動後讀 coords 前要
  `lv_obj_update_layout(lv_screen_active())`，否則係 0（焦點框會縮到 0×0）。
- 每次 build 用新版本化檔名；舊 `index_*.js` 同 wasm 要一齊換。
- **字型變方格 = `LV_USE_FS_MEMFS` 冇開**：`sim_main.c` 用
  `lv_binfont_create_ex()` 直接餵 memory buffer（老架構），LVGL 9.6 只有開
  `LV_USE_FS_MEMFS`＋`LV_FS_MEMFS_LETTER` 才接受 `dsc.buffer`；否則 return NULL，
  鎖住 fallback montserrat → 中文全部空心方格（數字／英文正常）。診斷：
  `Module.ccall('sim_font_info','number',['number'],[0])` 應該係 1、
  `[1]` 係 line_height（16 px 字 = 19）；`slot.__lvglLog` 會見到
  `binfont /data/zh_hant_16.bin -> 0x... line=19`，失敗就係 `-> 0 line=-1`。
- `FS_unlink` 用**新版簽名**（完整路徑 `FS_unlink('/data/pages/x.json')`）；
  舊 legacy 寫法會拋 `Is a directory`，之後 `FS_createDataFile` 拋 `File exists`。
  preloaded 檔可以刪走；真係刪唔走就 fallback 用 `<id>__<hash>.json`。
- 事件 callback 用 `LV_EVENT_ALL` 會收到 `LV_EVENT_DELETE`；delete 時改 style 會
  memory out of bounds。（控制面板 harness 的 focus 外框只處理 FOCUSED／DEFOCUSED。）
