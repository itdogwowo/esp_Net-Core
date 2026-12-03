// nc_px_effect_hook.h — 效果器（pixel_effect_task）每圈呼叫的「效果插件 tick」鉤子。
//
// 為什麼要這個：effect 插件（`.nce` producer）嘅消費者係 pixel_effect_task；
// 所以「叫插件 tick＋publish nce」應該由效果器喺自己嘅核心、自己嘅迴圈入面做，
// 而唔係開一個常駐 ncm host task 喺另一核。ncm 只負責「載入／卸載」，載入完
// 註冊一個函數；效果器每圈叫它一次（內部自己按 manifest fps rate-limit）。
//
// 契約：
//   · 只可以有一個 hook（後註冊覆蓋先註冊；NULL = 清除）。
//   · hook 喺 effect loop 內（effect 自己嘅 core）同步呼叫，唔可以長時間阻塞。
//   · 冇註冊 = 乜都唔做（effect task 照行，nce 保持全 0 黑）。
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*nc_px_effect_tick_fn_t)(void);
// 「請 ncm 掃描／載入效果插件」鉤子：效果器喺 loop 開始前叫一次。
// ncm 只喺呢一刻做掃描／載入（唔係常駐 host）。
typedef void (*nc_px_effect_load_fn_t)(void);

void nc_px_effect_set_tick_hook(nc_px_effect_tick_fn_t fn);
nc_px_effect_tick_fn_t nc_px_effect_tick_hook(void);

void nc_px_effect_set_load_hook(nc_px_effect_load_fn_t fn);
nc_px_effect_load_fn_t nc_px_effect_load_hook(void);

// 效果參數鉤子（2026-12-03）：mode JSON 的 params 喺換場時交俾載入器。
// 載入器（ncm）把 value 寫入效果宣告的 params block（標準 slot 0..5）。
typedef void (*nc_px_effect_params_fn_t)(const char *effect, const char *key, uint32_t value);
void nc_px_effect_set_params_hook(nc_px_effect_params_fn_t fn);
nc_px_effect_params_fn_t nc_px_effect_params_hook(void);

#ifdef __cplusplus
}
#endif
