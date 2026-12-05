# `_panels/` — 面板 profile（硬體事實，build-time）

`driver.json` 的 TFT 段會寫 `"profile": "ST7789"`；這裡是該 profile 的**硬體事實**
（raw 解像度、COLMOD、MADCTL 旋轉對照、支援的初始化深度）。

- 呢度只放**事實**；初始化序列同行為在 firmware `driver/drv_tft/nc_tft_panel.c`
  （C 表；序列是控制流，唔適合由 JSON 生成）。
- 兩個地方要一致：JSON 的面板事實 ↔ C profile 表。`tools/board.py check` 會驗
  profile 存在；C 表有 unit test（`tools/hosttest/panel_test/`）。
- 新增面板：加一個 `<PROFILE>.json` ＋ C profile 表＋（可選）driver.json `profile`。
