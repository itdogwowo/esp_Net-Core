# 顯示渲染：LED 式「緩衝區層層傳遞＋效果器」架構（2026-12-06 起草）

> 2026-12-09：component `display_renderer` 改名 `sw/tft`；`nc_renderer_*` → `nc_tft_*`（下文歷史名稱保留）。


> **用家定案**：「參考 LED 的做法，完全透過緩衝區來傳遞，也是分開幾層來完成渲染，
> 只需要知道傳遞過來的緩衝就可以了，其他處理應該像效果器一樣處理完後傳遞過去。」
> **狀態（2026-12-06）**：**P1 ✔ 已上板**（tile 環＋stage 鏈＋renderer submit＋兩 loop；
> 見 status §7.592、[`display-pipeline.md`](../03_notes/display-pipeline.md)）。
> **前置**：Display R1/R2（panel descriptor＋display_renderer＋SPI/QSPI/I80）已完成，見 status §7.589–§7.591。

## 0. 參考 LED 的哪幾點（實際 code，不是比喻）

| LED（`nc_pixel_q`／`pixel_*_task`） | 顯示（本計劃） |
|---|---|
| 幀環：slot＋header（seq／時間／flags），生產者寫、`commit(seq)` 發布 | `nc_disp_q`：tile 環（header 32 B＋payload 在 offset 64） |
| 嚴格 FIFO；環滿生產者等（**唔可以靜默跳格**——2026-12-01 用家定案） | 一樣；環滿背壓 LVGL flush（有 timeout 先報錯） |
| 任務之間只傳 **slot／指標**，唔複製像素 | UI loop（LVGL flush copy 入 slot）→ output loop（take slot） |
| 效果器契約：只收 caller 交嚟嘅 `dst`，pure、冇 IO／malloc／排程 | stage 契約：只收 `(frame, payload)`，pure、in-place、冇 IO |
| 效果 → pair → encode → render；每層只做自己嗰件事 | UI 生產 → stage 鏈（fmt／brightness／γ／overlay…）→ renderer submit |
| renderer 只識環＋後端，唔識效果 | renderer 只識「buffer＋rect＋format」，唔識 LVGL／stage |
| 後端 `acquire/encode/submit/reclaim`，DMA 完成才還格 | 第一版 SPI submit 係同步（回嚟＝送完），所以可以即刻還格；async DMA 係下一步 |

## 1. 資料流（第一版：P1）

```
LVGL（partial draw buffer 320×20）
   │ flush_cb：copy 到 tile slot（header：x/y/w/h/fmt/bytes）
   ▼
nc_disp_q（3 slots，SPSC，FIFO，seq）      ← 生產者：display（LVGL）loop
   │ consume（獨立 loop）
   ▼
stage 鏈（in-place）：
   · stage.fmt       RGB565 LE → panel descriptor 要求格式（ST7789=BE）
   · stage.brightness  γ／亮度（100% = no-op fast path；效果器示範）
   ▼
nc_renderer_submit({pixels,x,y,w,h,format})
   │ set_window + RAMWR + SPI DMA（同步）
   ▼
ST7789
```

- **LVGL 唔再直接 call renderer**；flush 只係「copy 入緩衝＋發布」。
- **renderer 唔再 swap／轉格式**：格式係 stage 嘅責任；renderer 收到唔係 panel 格式會**拒絕**（唔靜默）。
- UI loop 同 output loop 係同一個 display task 嘅兩個 FreeRTOS loop（共享 on_start／on_stop 資源）。
- 延遲：環 3 格 ×（320×20×2B ≈ 12.8 KB）；輸出 12.8 KB @80 MHz ≈ 1.4 ms，滿屏 12 格 ≈ 16 ms。

## 2. 檔案

```
firmware/components/display/display_pipeline/
  include/nc_disp_q.h          tile 環（純 C、host test 同一份）
  include/nc_disp_stage.h      stage 契約＋builtins（純 C）
  include/nc_disp_pipeline.h   create／begin／commit／next／run_stages／stats（IDF：heap/freertos）
  src/nc_disp_q.c
  src/nc_disp_stage.c
  src/nc_disp_pipeline.c
lvgl_task/nc_lvgl_task.c   flush copy＋output loop＋status
display_renderer/nc_renderer.c   `nc_renderer_submit()`（取代 draw_bitmap）
```

## 3. Stage 契約（同 LED 效果器同一精神）

```c
typedef struct nc_disp_stage {
    const char *name;
    bool (*process)(nc_disp_stage_t *st, nc_disp_frame_t *f, uint8_t *payload);
    ... 參數（target_fmt／brightness LUT）
} nc_disp_stage_t;
```

- 只收 frame ＋ payload（`f->w×f->h×2 B`）；**in-place 處理**，唔准 malloc／IO／開 task。
- 處理完可改 `f->fmt`（例 fmt stage）；唔准改幾何（x/y/w/h）——幾何係 producer 事實。
- 新增效果＝新增一個 stage（+ 之後 config 揀）；唔使改 pipeline／renderer／LVGL。

## 4. 里程碑

| 階段 | 內容 | 驗收 |
|---|---|---|
| **P1 ✔** | `nc_disp_q`（純 C 環）＋stage 契約／fmt／brightness＋pipeline＋renderer submit＋display_task 兩 loop＋status | 已達：host 32/32＋真機 draws=12 fail=0、動態頁 fps=1、drops=0（status §7.592） |
| **P2 ✔** | 效果庫 11 stage 建齊＋`driver.json:TFT.pipeline` 揀鏈／slots／tile_lines（FAT 覆蓋＋reboot）；host 53/53＋cfgstruct pipeline 解析；真機改 config 即換鏈 | 已達（status §7.594） |
| P3 | async SPI DMA（submit 後 DMA 完成才還格）；多格 flight；full-frame 模式；統計／bench | 吞吐↑、無撕裂、欠壓 0 |
| **P4 ✔** | 同 render_task 概念對齊：display backend 已搬入 `render_task`，`lvgl_task` 只生產頁面 job；雙頁 ring（2026-12-09 S2a） | 文件＋狀態一致；status §7.743 |

## 5. 風險

| 風險 | 對策 |
|---|---|
| 環滿／輸出卡住 → LVGL 阻塞 | producer timeout（200 ms）→ 報錯＋計數；status 睇 drops／waits |
| 內部 DMA RAM 不足 | tile 20 行（12.8 KB×3=38.4 KB）＋LVGL buffer 2×12.8 KB；唔夠先用 PSRAM fallback（log 明示） |
| 撕裂（部分幀重疊） | FIFO 保證次序；要完全無撕裂等 P3 full-frame／三緩衝 |
| renderer 收到錯格式 | submit 檢 format 同 panel descriptor，唔配回 INVALID_ARG（唔轉） |
| stage 太慢 | stage 逐個計時入 status；>預算 log |
