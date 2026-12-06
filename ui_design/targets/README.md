# 設計目標（HTML 設計稿）

WebMaster「LVGL」view 右邊的 **HTML 設計目標** 存在呢度。

- 一個資料夾＝一整個**設計項目**；項目入面自己一組**分頁**：

  ```
  targets/<項目>/
    project.json          name／home（主控畫面）／pages[{id,title,role,file}]
    pages/<id>.html       每個分頁一份 HTML（320×240）
  ```

- **一個項目＝一整個設計**；唔同風格／唔同完整設計用**唔同項目**，唔好塞同一項目嘅分頁。
- 每頁有 `role`：`home`＝主控畫面（項目一打開／真機開機直接入呢頁，可以係播放器而唔係
  control panel）；`page`＝由主控分支入去嘅分頁。一個項目只有一個 `home`。

- 用家喺 WebMaster 直接寫 HTML／CSS，浮動預覽即時 render；改完 1.2 s 自動儲存
  （`Ctrl/Cmd+S` 即刻存）。項目／分頁可以新增、切換、刪除。
- 呢啲係**設計目標**，**唔會**入 firmware build（`ui_page_pack.py` 只讀
  `project.json` 的 `pages/*.json`）。傾好之後由 agent 照稿轉去 `ui_design/pages/*.json`。
- 可以入 git 做版本／比較；刪除項目＝刪呢個資料夾。
