# `firmware/components/ui/lvgl/` — 正式運行版本（firmware 專用 UI 設計 snapshot；data only／非 IDF component）

> **呢度係 firmware 唯一嘅 UI 設計來源**（build 內嵌＋真機 FAT seed）。
> 同 `web_tools/ui_design/`（WebMaster 設計工作區）**完全獨立**：兩邊唔會互相讀／寫。
>
> **流程**：喺 WebMaster 設計好 → 用家講「要邊一份設計」→ 由 agent／人手將嗰份
> `web_tools/ui_design/targets/<design>/fw/*.json` 抄入呢度 `pages/`（＋更新
> `project.json` 的 pages 清單，按需要更新 `ui.json`／theme／fonts）→
> `python3 tools/ui_spec.py check` → `python3 tools/ui_spec.py baseline`（如刻意改設計）→
> rebuild／上板。**唔好**直接將 `web_tools/ui_design/` 當 firmware 用。
>
> 唔好喺呢度加 `targets/`（HTML 設計稿）或工具工作副本；嗰啲只喺 `web_tools/ui_design/`。
>
> 檔案：`project.json`／`ui.json`／`theme*.json`／`icons.json`／`osd.json`／
> `actions.json`／`bindings.json`／`fonts/*.bin`／`pages/*.json`／`baseline.json`。
> Build：`firmware/components/tasks/lvgl_task/CMakeLists.txt`（`ui_page_pack.py` 打包 pages＋
> 內嵌 theme/icons/osd/fonts）、`firmware/main/CMakeLists.txt`（內嵌 `ui.json` seed）。
> **FAT UI seed**：內嵌只係 fallback；`nc_ui_init()` 開機時將目前 8 個 page 原文
> （保留縮排／換行）＋theme/icons/OSD/fonts 寫去 `/data/ui`，只補缺失／0-byte 檔，
> 唔覆蓋用戶改過嘅 external file。正常開機 UI 直接由 FAT 讀（`display.ui.src=fat`）。
> 改頁面：改呢度 → `ui_spec.py check`（必要時 baseline）→ rebuild/OTA；或者直接改
> 裝置 `/data/ui/pages/*.json`（1 秒熱更新，唔使 rebuild）。
> 驗證：`tools/ui_spec.py check`（預設讀呢度）、`check-baseline`；`run_all.sh` 有閘門。
>
> **冇 `components/sw/lvgl` 組件**：LVGL 9.6 仍由 `tasks/lvgl_task/idf_component.yml` 的
> managed component fetch；UI runtime＋task／display wrapper 全部由
> `firmware/components/tasks/lvgl_task/` 一手處理（唔另開 tool／library component）。
> 呢個 `ui/lvgl/` 只放 **UI 設計 snapshot**（pages／theme／fonts／baseline），**唔係 IDF component**
> （冇 CMakeLists／唔編譯；由 `tasks/lvgl_task` 嘅 CMake 直接引用路徑打包）。
