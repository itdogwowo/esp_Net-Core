// nc_state_var.c — NCSTATE store 變量名解析／讀取（UI JSON 輸入參數）。

#include "nc_state_var.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nc_state_api.h"
#include "nc_state_schema.h"
#include "nc_state_schema_data.h"

static bool alias_for(const nc_state_keydef_t *def, char *out, size_t cap)
{
    if (def == NULL || out == NULL || cap == 0) {
        return false;
    }
    const nc_state_unitdef_t *u = nc_state_unit(def->unit);
    if (u == NULL || u->name == NULL || def->path == NULL) {
        return false;
    }
    const char *colon = strrchr(def->path, ':');
    const char *pathname = (colon != NULL) ? colon + 1 : def->path;
    const char *p = strrchr(pathname, '.');
    p = (p != NULL) ? p + 1 : pathname;
    char leaf[48];
    size_t n = 0;
    while (p[n] != '\0' && p[n] != '[' && n + 1 < sizeof(leaf)) {
        leaf[n] = p[n];
        n++;
    }
    leaf[n] = '\0';
    if (n == 0) {
        return false;
    }
    snprintf(out, cap, "%s.%s", u->name, leaf);
    return true;
}

bool nc_state_var_key(const char *name, uint32_t *out_key)
{
    if (name == NULL || name[0] == '\0') {
        return false;
    }
    uint32_t key = 0;
    // 1) 人名 alias（只限 class=value；避免和其他 struct key 撞名）
    char alias[80];
    for (uint16_t i = 0; i < nc_state_key_count(); i++) {
        const nc_state_keydef_t *d = nc_state_key_at(i);
        if (d == NULL || d->cls != NC_STATE_CLS_VALUE) {
            continue;
        }
        if (alias_for(d, alias, sizeof(alias)) && strcmp(name, alias) == 0) {
            key = d->id;
            if (out_key != NULL) {
                *out_key = key;
            }
            return true;
        }
    }
    // 2) schema C 名（NC_KEY_*）
    const nc_state_keydef_t *d = nc_state_key_name(name);
    if (d != NULL) {
        if (out_key != NULL) {
            *out_key = d->id;
        }
        return true;
    }
    // 3) 數字 key id（hex／decimal）
    char *end = NULL;
    const unsigned long v = strtoul(name, &end, 0);
    if (end != name && *end == '\0' && v <= 0xFFFFFFFFul) {
        key = (uint32_t)v;
        if (nc_state_key(key) == NULL) {
            return false;
        }
        if (out_key != NULL) {
            *out_key = key;
        }
        return true;
    }
    return false;
}

bool nc_state_var_get_i64(const char *name, int64_t *out)
{
    uint32_t key = 0;
    if (out == NULL || !nc_state_var_key(name, &key)) {
        return false;
    }
    const nc_state_keydef_t *def = nc_state_key(key);
    if (def == NULL) {
        return false;
    }
    if (def->type == NC_STATE_T_UINT) {
        uint32_t v = 0;
        if (!nc_state_get_u32(key, &v)) {
            return false;
        }
        *out = (int64_t)v;
        return true;
    }
    if (def->type == NC_STATE_T_SINT) {
        int32_t v = 0;
        if (!nc_state_get_i32(key, &v)) {
            return false;
        }
        *out = (int64_t)v;
        return true;
    }
    if (def->type == NC_STATE_T_BOOL) {
        bool v = false;
        if (!nc_state_get_bool(key, &v)) {
            return false;
        }
        *out = v ? 1 : 0;
        return true;
    }
    return false;   // BYTES：state store 只存數值
}

bool nc_state_var_get_str(const char *name, char *out, size_t cap)
{
    int64_t v = 0;
    if (out == NULL || cap == 0 || !nc_state_var_get_i64(name, &v)) {
        return false;
    }
    snprintf(out, cap, "%lld", (long long)v);
    return true;
}
