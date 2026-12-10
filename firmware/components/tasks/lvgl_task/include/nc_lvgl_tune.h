// nc_lvgl_tune.h — LVGL 顯示調參（benchmark 用；預設＝量產設定）。
//
// NC_LVGL_FULL_MODE：
//   0 = PARTIAL（預設）：LVGL 只畫 dirty 區到 scratch，blit 入持久 frame，
//       只 stage dirty 矩形、只送矩形（省頻寬，動畫最流暢）。
//   1 = FULL：LVGL 每次整屏畫入整頁 buffer；stage＋整頁送出（舊行為，對照用）。
//       注意：FULL 的 stage 會原地改 buffer，下一幀 LVGL 會整頁覆寫，所以安全。
//
// NC_LVGL_SCRATCH_LINES：PARTIAL 的繪製條帶行數（320×N×2）。
//   越大＝flush 次數越少、越省 overhead，但越多 RAM；> ~40 KB 會自動放 PSRAM。
//   2026-12-10：24 → 12。原因：`control_panel` 一頁自己要 ~24 KB internal，24 行
//   scratch（15,360 B）令「開機直入 control_panel」時 heap 只剩 191 B（檔案上傳、
//   旋鈕操作全失敗）。12 行＝7,680 B，換返 ~7.7 KB 餘裕；scratch 大小對頁率影響
//   很小（§7.732 量過 24/60/240 行＝23.1/23.0/22.4 頁/s），所以呢個交易划算。
#pragma once

#ifndef NC_LVGL_FULL_MODE
#define NC_LVGL_FULL_MODE 0
#endif

#ifndef NC_LVGL_SCRATCH_LINES
#define NC_LVGL_SCRATCH_LINES 12
#endif
