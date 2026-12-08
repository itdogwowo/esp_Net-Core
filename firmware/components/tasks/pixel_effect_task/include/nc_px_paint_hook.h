// nc_px_paint_hook.h — 效果層（nc_px_content）→ 配對層（pixel_paint_task）的回呼。
//
// 為什麼唔放喺 paint 的 nc_px_paint_api.h：paint 已經 REQUIRES pixel_effect_task，
// 如果 effect 又 include paint 的 header 就會循環。所以契約放喺 effect 呢邊，
// paint include 它並實作（paint 睇得到 effect 的 include dir）。
#pragma once

#include "esp_err.h"
#include "nc_px_layer.h"

#ifdef __cplusplus
extern "C" {
#endif

// 建 layout（content 揀好 mode 之後，paint 喺自己任務建）；成功回 ESP_OK。
esp_err_t nc_px_paint_apply_mode(const nc_px_mode_t *mode);
// 重播同一隻：bump plan gen（效果相位歸零）＋重新 publish aprog。
void      nc_px_paint_restart_plan(void);
// 進 fallback（每幀填黑、canvas 清 0）；content 熄燈用。
void      nc_px_paint_fallback(const char *why);

#ifdef __cplusplus
}
#endif
