#include "nc4_diag.h"

static const nc4_diag_hooks_t *s_hooks;

void nc4_diag_set_hooks(const nc4_diag_hooks_t *hooks)
{
    s_hooks = hooks;
}

const nc4_diag_hooks_t *nc4_diag_hooks(void)
{
    return s_hooks;
}

static nc4_decoder_t *s_decoder;
static nc4_diag_boot_fn_t s_boot;

void nc4_diag_set_active_decoder(nc4_decoder_t *decoder)
{
    s_decoder = decoder;
}

nc4_decoder_t *nc4_diag_active_decoder(void)
{
    return s_decoder;
}

void nc4_diag_set_boot_hook(nc4_diag_boot_fn_t fn)
{
    s_boot = fn;
}

void nc4_diag_run_boot_hook(void)
{
    if (s_boot != NULL) {
        s_boot();
    }
}
