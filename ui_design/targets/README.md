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

## 模擬器約定（左邊「設計模擬器」用）

在 HTML 上加呢啲屬性，模擬器就會模擬真機操作（唔使寫 JS）：

| 屬性 | 行為 |
|---|---|
| `data-page="<pageId>"` | 確認／點擊＝跳去該分頁 |
| `data-action="home"` | 確認／點擊＝返主控畫面（**唔好用嚟畫返回掣**：返回係機身操作，UI 上唔應出現） |
| `data-nav` | 可聚焦，但確認唔跳頁 |

> **UI 上冇「返回」**：返回係實體操作（旋鈕/按鍵），唔係畫面元素；分頁標題置中，唔好畫返回掣。
| `button`／`a`／`[role=button]` | 自動加入聚焦清單 |

- 旋鈕 ◀／▶（←→）＝移動 focus；確認（Enter）＝跳頁／click；返回（Esc）＝返主控。
- focus 環係模擬器注入，唔會寫入 HTML 檔。
