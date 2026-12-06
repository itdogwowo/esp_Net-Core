# LVGL 設計版本（WebMaster「LVGL」view 儲存）

WebMaster 的「LVGL」view（rail 第 4 個；`#lvgl`）按「儲存目前設計」會寫一份 JSON 到呢個資料夾：

- 一個檔案 = 一個設計快照（`name`／`saved_at`／`design`）
- `design` 包晒所有 page 的 JSON、theme mode、start page
- 只係設計資料，唔會自動入 build；要採用就手動 copy 對應 page 去 `ui_design/pages/`

呢啲檔案可以用 git 備份／比較，但預設唔會影響 firmware build。
