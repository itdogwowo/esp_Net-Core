// nc_px_effect_hook.c — 效果插件 tick 鉤子（單一 slot）。
#include "nc_px_effect_hook.h"

static nc_px_effect_tick_fn_t s_hook;

void nc_px_effect_set_tick_hook(nc_px_effect_tick_fn_t fn)
{
    s_hook = fn;
}

nc_px_effect_tick_fn_t nc_px_effect_tick_hook(void)
{
    return s_hook;
}

static nc_px_effect_load_fn_t s_load;

void nc_px_effect_set_load_hook(nc_px_effect_load_fn_t fn)
{
    s_load = fn;
}

nc_px_effect_load_fn_t nc_px_effect_load_hook(void)
{
    return s_load;
}

static nc_px_effect_params_fn_t s_params;

void nc_px_effect_set_params_hook(nc_px_effect_params_fn_t fn)
{
    s_params = fn;
}

nc_px_effect_params_fn_t nc_px_effect_params_hook(void)
{
    return s_params;
}
