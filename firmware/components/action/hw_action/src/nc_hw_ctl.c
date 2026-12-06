#include "nc_hw_action.h"

#include <string.h>

bool nc_hw_ctl_parse(const uint8_t *data, size_t len, nc_hw_ctl_t *out)
{
    if (data == NULL || out == NULL || len < 6u) {   // type+id+len(2)+value(2)
        return false;
    }
    const uint16_t n = (uint16_t)(data[2] | ((uint16_t)data[3] << 8));
    const size_t need = 4u + (size_t)n + 2u;
    if (need > len) {
        return false;
    }
    if (n >= NC_HW_CTL_LABEL_MAX) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->type = data[0];
    out->id = data[1];
    memcpy(out->label, &data[4], n);
    out->label[n] = '\0';
    out->value = (uint16_t)(data[4 + n] | ((uint16_t)data[5 + n] << 8));
    return true;
}
