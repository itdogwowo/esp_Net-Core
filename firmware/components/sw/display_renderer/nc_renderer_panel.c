// nc_renderer_panel.c — panel descriptor JSON → nc_panel_t。
//
// 純資料解析（cJSON＋string），唔含 IDF／GPIO，所以 host test 直接編。
// 所有錯誤都經 err buffer 回報（唔 silent）；cap 滿、未知 op／cmd、參數超長都拒絕。
#include "nc_renderer_panel.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

#define ERR(...)                                                                \
    do {                                                                        \
        if (err != NULL && errcap > 0) {                                        \
            snprintf(err, errcap, __VA_ARGS__);                                 \
        }                                                                       \
        return false;                                                           \
    } while (0)

typedef struct {
    char    name[NC_PANEL_NAME_MAX];
    uint8_t val;
} reg_ent_t;

static bool num_of(const cJSON *v, int *out)
{
    if (cJSON_IsNumber(v)) {
        *out = v->valueint;
        return true;
    }
    if (cJSON_IsString(v) && v->valuestring != NULL &&
        (v->valuestring[0] == '0') &&
        (v->valuestring[1] == 'x' || v->valuestring[1] == 'X')) {
        char *end = NULL;
        const long n = strtol(v->valuestring, &end, 16);
        if (end != NULL && *end == '\0' && n >= 0 && n <= 0xFFFF) {
            *out = (int)n;
            return true;
        }
    }
    return false;
}

static bool obj_num(const cJSON *o, const char *key, int *out)
{
    return num_of(cJSON_GetObjectItemCaseSensitive(o, key), out);
}

static bool obj_u8(const cJSON *o, const char *key, uint8_t *out)
{
    int n = 0;
    if (!obj_num(o, key, &n) || n < 0 || n > 0xFF) {
        return false;
    }
    *out = (uint8_t)n;
    return true;
}

static bool obj_bool(const cJSON *o, const char *key, bool *out)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    if (cJSON_IsBool(v)) {
        *out = cJSON_IsTrue(v);
        return true;
    }
    if (cJSON_IsNumber(v) && (v->valueint == 0 || v->valueint == 1)) {
        *out = v->valueint != 0;
        return true;
    }
    return false;
}

static bool reg_lookup(const reg_ent_t *regs, int n, const char *name, uint8_t *out)
{
    for (int i = 0; i < n; i++) {
        if (strcmp(regs[i].name, name) == 0) {
            *out = regs[i].val;
            return true;
        }
    }
    return false;
}

// cmd 欄位：數字／"0x.."／regs 名
static bool cmd_resolve(const cJSON *it, const reg_ent_t *regs, int nregs, uint8_t *out)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(it, "cmd");
    int num = 0;
    if (num_of(v, &num)) {
        if (num < 0 || num > 0xFF) {
            return false;
        }
        *out = (uint8_t)num;
        return true;
    }
    if (cJSON_IsString(v) && v->valuestring != NULL) {
        // 先試 "0x.."（num_of 已經試過；到呢度代表唔係 hex）
        return reg_lookup(regs, nregs, v->valuestring, out);
    }
    return false;
}

static bool parse_data(const cJSON *it, nc_panel_cmd_t *c, char *err, size_t errcap)
{
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(it, "data");
    if (data == NULL) {
        return true;
    }
    if (!cJSON_IsArray(data)) {
        ERR("data 要係 array");
    }
    const cJSON *b = NULL;
    cJSON_ArrayForEach(b, data) {
        int v = 0;
        if (c->len >= NC_PANEL_PARAM_MAX) {
            ERR("data 超過 %d byte", NC_PANEL_PARAM_MAX);
        }
        if (!num_of(b, &v) || v < 0 || v > 0xFF) {
            ERR("data 元素要係 0..255");
        }
        c->data[c->len++] = (uint8_t)v;
    }
    return true;
}

static bool parse_cmd_item(const cJSON *it, const reg_ent_t *regs, int nregs,
                           nc_panel_cmd_t *c, char *err, size_t errcap)
{
    memset(c, 0, sizeof(*c));
    if (!cJSON_IsObject(it)) {
        ERR("命令要係物件");
    }
    if (!cmd_resolve(it, regs, nregs, &c->cmd)) {
        ERR("cmd 無法解析（regs 名或 0x..）");
    }
    int delay = 0;
    if (cJSON_GetObjectItemCaseSensitive(it, "delay_ms") != NULL) {
        if (!obj_num(it, "delay_ms", &delay) || delay < 0 || delay > 5000) {
            ERR("delay_ms 無效");
        }
        c->delay_ms = (uint16_t)delay;
    }
    return parse_data(it, c, err, errcap);
}

bool nc_panel_parse(const char *json, size_t len, nc_panel_t *out,
                    char *err, size_t errcap)
{
    if (json == NULL || out == NULL || len == 0) {
        ERR("參數無效");
    }
    memset(out, 0, sizeof(*out));
    out->qspi_cmd_op = 0x02;
    out->qspi_write_op = 0x32;
    out->backlight_active = 1;
    out->xy_bytes = 2;

    cJSON *root = cJSON_ParseWithLength(json, len);
    if (root == NULL) {
        ERR("不是合法 JSON");
    }

    const cJSON *id = cJSON_GetObjectItemCaseSensitive(root, "id");
    if (!cJSON_IsString(id) || id->valuestring == NULL ||
        strlen(id->valuestring) >= sizeof(out->id)) {
        cJSON_Delete(root);
        ERR("缺／過長 id");
    }
    snprintf(out->id, sizeof(out->id), "%s", id->valuestring);
    const cJSON *desc = cJSON_GetObjectItemCaseSensitive(root, "desc");
    if (cJSON_IsString(desc) && desc->valuestring != NULL) {
        snprintf(out->desc, sizeof(out->desc), "%s", desc->valuestring);
    }

    // ── transport ──
    const cJSON *tr = cJSON_GetObjectItemCaseSensitive(root, "transport");
    if (!cJSON_IsObject(tr)) {
        cJSON_Delete(root);
        ERR("缺 transport");
    }
    const cJSON *kind = cJSON_GetObjectItemCaseSensitive(tr, "kind");
    if (!cJSON_IsString(kind) || kind->valuestring == NULL) {
        cJSON_Delete(root);
        ERR("transport.kind 缺失");
    }
    if (strcmp(kind->valuestring, "spi") == 0) {
        out->transport = NC_PANEL_TRANSPORT_SPI;
    } else if (strcmp(kind->valuestring, "i80") == 0) {
        out->transport = NC_PANEL_TRANSPORT_I80;
    } else if (strcmp(kind->valuestring, "rgb") == 0) {
        out->transport = NC_PANEL_TRANSPORT_RGB;
    } else if (strcmp(kind->valuestring, "dsi") == 0) {
        out->transport = NC_PANEL_TRANSPORT_DSI;
    } else {
        cJSON_Delete(root);
        ERR("transport.kind 唔支援");
    }
    int lanes = 0;
    if (!obj_num(tr, "lanes", &lanes) || lanes <= 0 || lanes > 16) {
        cJSON_Delete(root);
        ERR("transport.lanes 無效");
    }
    out->lanes = (uint8_t)lanes;
    if (cJSON_GetObjectItemCaseSensitive(tr, "dc") != NULL) {
        if (!obj_bool(tr, "dc", &out->dc)) {
            cJSON_Delete(root);
            ERR("transport.dc 要係 bool");
        }
    }
    const cJSON *qspi = cJSON_GetObjectItemCaseSensitive(tr, "qspi");
    if (cJSON_IsObject(qspi)) {
        uint8_t v = 0;
        if (obj_u8(qspi, "cmd_opcode", &v)) {
            out->qspi_cmd_op = v;
        }
        if (obj_u8(qspi, "write_opcode", &v)) {
            out->qspi_write_op = v;
        }
    }

    // ── panel 模式 ──
    const cJSON *panel = cJSON_GetObjectItemCaseSensitive(root, "panel");
    if (!cJSON_IsObject(panel)) {
        cJSON_Delete(root);
        ERR("缺 panel");
    }
    int w = 0, h = 0;
    if (!obj_num(panel, "width", &w) || w <= 0 || w > 4096 ||
        !obj_num(panel, "height", &h) || h <= 0 || h > 4096) {
        cJSON_Delete(root);
        ERR("panel.width/height 無效");
    }
    out->width = (uint16_t)w;
    out->height = (uint16_t)h;
    int off = 0;
    if (obj_num(panel, "x_offset", &off) && off >= 0 && off <= 1024) {
        out->x_off = (uint16_t)off;
    }
    if (obj_num(panel, "y_offset", &off) && off >= 0 && off <= 1024) {
        out->y_off = (uint16_t)off;
    }
    int rot = 0;
    if (obj_num(panel, "rotation", &rot) &&
        (rot == 0 || rot == 90 || rot == 180 || rot == 270)) {
        out->rotation = (uint8_t)(rot / 90);
    } else {
        cJSON_Delete(root);
        ERR("panel.rotation 要 0/90/180/270");
    }
    const cJSON *co = cJSON_GetObjectItemCaseSensitive(panel, "color_order");
    if (cJSON_IsString(co) && co->valuestring != NULL) {
        if (strcmp(co->valuestring, "BGR") == 0) {
            out->color_order = 1;
        } else if (strcmp(co->valuestring, "RGB") != 0) {
            cJSON_Delete(root);
            ERR("panel.color_order 要 RGB/BGR");
        }
    }
    if (cJSON_GetObjectItemCaseSensitive(panel, "invert") != NULL) {
        bool inv = false;
        if (!obj_bool(panel, "invert", &inv)) {
            cJSON_Delete(root);
            ERR("panel.invert 要係 bool");
        }
        out->invert = inv ? 1 : 0;
    }
    const cJSON *cf = cJSON_GetObjectItemCaseSensitive(panel, "color_format");
    if (cJSON_IsString(cf) && cf->valuestring != NULL) {
        if (strcmp(cf->valuestring, "RGB565_BE") == 0) {
            out->color_format = NC_PANEL_FMT_RGB565_BE;
        } else if (strcmp(cf->valuestring, "RGB565_LE") == 0) {
            out->color_format = NC_PANEL_FMT_RGB565_LE;
        } else if (strcmp(cf->valuestring, "RGB888") == 0) {
            out->color_format = NC_PANEL_FMT_RGB888;
        } else {
            cJSON_Delete(root);
            ERR("panel.color_format 唔支援");
        }
    }
    int iv = 0;
    if (obj_num(panel, "init_variant", &iv) && iv >= 0 && iv <= 3) {
        out->init_variant = (uint8_t)iv;
    }
    int bl = 0;
    if (obj_num(panel, "backlight_active", &bl) && (bl == 0 || bl == 1)) {
        out->backlight_active = (uint8_t)bl;
    }

    // ── madctl／colmod ──
    const cJSON *mad = cJSON_GetObjectItemCaseSensitive(root, "madctl");
    if (!cJSON_IsObject(mad)) {
        cJSON_Delete(root);
        ERR("缺 madctl");
    }
    const cJSON *rot_arr = cJSON_GetObjectItemCaseSensitive(mad, "rot");
    if (!cJSON_IsArray(rot_arr) || cJSON_GetArraySize(rot_arr) != 4) {
        cJSON_Delete(root);
        ERR("madctl.rot 要 4 個值");
    }
    for (int i = 0; i < 4; i++) {
        int v = 0;
        if (!num_of(cJSON_GetArrayItem(rot_arr, i), &v) || v < 0 || v > 0xFF) {
            cJSON_Delete(root);
            ERR("madctl.rot 值無效");
        }
        out->madctl_rot[i] = (uint8_t)v;
    }
    uint8_t bgr = 0;
    if (!obj_u8(mad, "bgr_bit", &bgr)) {
        cJSON_Delete(root);
        ERR("madctl.bgr_bit 無效");
    }
    out->bgr_bit = bgr;

    const cJSON *cm = cJSON_GetObjectItemCaseSensitive(root, "colmod");
    if (!cJSON_IsObject(cm)) {
        cJSON_Delete(root);
        ERR("缺 colmod");
    }
    uint8_t c565 = 0, c888 = 0;
    if (!obj_u8(cm, "RGB565", &c565) || !obj_u8(cm, "RGB888", &c888)) {
        cJSON_Delete(root);
        ERR("colmod.RGB565/RGB888 無效");
    }
    out->colmod_565 = c565;
    out->colmod_888 = c888;

    // ── regs ──
    const cJSON *regs_obj = cJSON_GetObjectItemCaseSensitive(root, "regs");
    if (!cJSON_IsObject(regs_obj)) {
        cJSON_Delete(root);
        ERR("缺 regs");
    }
    reg_ent_t regs[NC_PANEL_REG_MAX];
    int nregs = 0;
    const cJSON *rit = NULL;
    cJSON_ArrayForEach(rit, regs_obj) {
        int v = 0;
        if (rit->string == NULL || !num_of(rit, &v) || v < 0 || v > 0xFF) {
            cJSON_Delete(root);
            ERR("regs 項無效");
        }
        if (nregs >= NC_PANEL_REG_MAX) {
            cJSON_Delete(root);
            ERR("regs 太多");
        }
        snprintf(regs[nregs].name, sizeof(regs[nregs].name), "%s", rit->string);
        regs[nregs].val = (uint8_t)v;
        nregs++;
    }
    uint8_t rv = 0;
    if (!reg_lookup(regs, nregs, "slpout", &rv)) {
        cJSON_Delete(root);
        ERR("regs 缺 slpout");
    }
    out->reg_slpout = rv;
    if (!reg_lookup(regs, nregs, "madctl", &rv)) {
        cJSON_Delete(root);
        ERR("regs 缺 madctl");
    }
    out->reg_madctl = rv;
    if (!reg_lookup(regs, nregs, "colmod", &rv)) {
        cJSON_Delete(root);
        ERR("regs 缺 colmod");
    }
    out->reg_colmod = rv;
    if (!reg_lookup(regs, nregs, "caset", &rv)) {
        cJSON_Delete(root);
        ERR("regs 缺 caset");
    }
    out->reg_caset = rv;
    if (!reg_lookup(regs, nregs, "raset", &rv)) {
        cJSON_Delete(root);
        ERR("regs 缺 raset");
    }
    out->reg_raset = rv;
    if (!reg_lookup(regs, nregs, "ramwr", &rv)) {
        cJSON_Delete(root);
        ERR("regs 缺 ramwr");
    }
    out->reg_ramwr = rv;
    if (!reg_lookup(regs, nregs, "inv_on", &rv)) {
        cJSON_Delete(root);
        ERR("regs 缺 inv_on");
    }
    out->reg_inv_on = rv;
    if (!reg_lookup(regs, nregs, "inv_off", &rv)) {
        cJSON_Delete(root);
        ERR("regs 缺 inv_off");
    }
    out->reg_inv_off = rv;
    if (!reg_lookup(regs, nregs, "dispon", &rv)) {
        cJSON_Delete(root);
        ERR("regs 缺 dispon");
    }
    out->reg_dispon = rv;

    // ── init sequence ──
    const cJSON *init = cJSON_GetObjectItemCaseSensitive(root, "init");
    if (!cJSON_IsArray(init)) {
        cJSON_Delete(root);
        ERR("缺 init");
    }
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, init) {
        if (out->n_init >= NC_PANEL_INIT_MAX) {
            cJSON_Delete(root);
            ERR("init 太多（>%d）", NC_PANEL_INIT_MAX);
        }
        nc_panel_init_t *dst = &out->init[out->n_init];
        const cJSON *op = cJSON_GetObjectItemCaseSensitive(it, "op");
        const char *ops = cJSON_IsString(op) ? op->valuestring : "cmd";
        if (strcmp(ops, "cmd") == 0) {
            dst->op = NC_PANEL_OP_CMD;
            if (!parse_cmd_item(it, regs, nregs, &dst->c, err, errcap)) {
                cJSON_Delete(root);
                return false;
            }
            const cJSON *mode = cJSON_GetObjectItemCaseSensitive(it, "mode");
            if (cJSON_IsString(mode) && mode->valuestring != NULL) {
                if (strcmp(mode->valuestring, "madctl") == 0) {
                    dst->arg = NC_PANEL_ARG_MADCTL;
                } else if (strcmp(mode->valuestring, "colmod") == 0) {
                    dst->arg = NC_PANEL_ARG_COLMOD;
                } else {
                    cJSON_Delete(root);
                    ERR("mode 只可以 madctl/colmod");
                }
            }
        } else if (strcmp(ops, "variant") == 0) {
            dst->op = NC_PANEL_OP_VARIANT;
        } else if (strcmp(ops, "inv") == 0) {
            dst->op = NC_PANEL_OP_INV;
        } else if (strcmp(ops, "delay") == 0) {
            dst->op = NC_PANEL_OP_DELAY;
            int d = 0;
            if (!obj_num(it, "delay_ms", &d) || d < 0 || d > 5000) {
                cJSON_Delete(root);
                ERR("delay 無效");
            }
            dst->c.delay_ms = (uint16_t)d;
        } else {
            cJSON_Delete(root);
            ERR("未知 init op");
        }
        out->n_init++;
    }

    // ── variants ──
    const cJSON *vars = cJSON_GetObjectItemCaseSensitive(root, "variants");
    if (cJSON_IsObject(vars)) {
        const cJSON *v = NULL;
        cJSON_ArrayForEach(v, vars) {
            if (v->string == NULL) {
                continue;
            }
            int idx = v->string[0] - '1';
            if (idx < 0 || idx > 2 || v->string[1] != '\0') {
                cJSON_Delete(root);
                ERR("variants key 只可以 \"1\"/\"2\"/\"3\"");
            }
            if (!cJSON_IsArray(v)) {
                cJSON_Delete(root);
                ERR("variants 值要係 array");
            }
            const cJSON *item = NULL;
            cJSON_ArrayForEach(item, v) {
                if (out->n_variant[idx] >= NC_PANEL_VARIANT_MAX) {
                    cJSON_Delete(root);
                    ERR("variant %d 命令太多", idx + 1);
                }
                if (!parse_cmd_item(item, regs, nregs,
                                    &out->variants[idx][out->n_variant[idx]],
                                    err, errcap)) {
                    cJSON_Delete(root);
                    return false;
                }
                out->n_variant[idx]++;
            }
        }
    }

    // ── display ──
    const cJSON *disp = cJSON_GetObjectItemCaseSensitive(root, "display");
    if (cJSON_IsObject(disp)) {
        int xy = 0;
        if (obj_num(disp, "xy_bytes", &xy) && (xy == 1 || xy == 2)) {
            out->xy_bytes = (uint8_t)xy;
        }
    }

    cJSON_Delete(root);
    return true;
}

const char *nc_panel_transport_name(uint8_t t)
{
    switch (t) {
    case NC_PANEL_TRANSPORT_SPI: return "spi";
    case NC_PANEL_TRANSPORT_I80: return "i80";
    case NC_PANEL_TRANSPORT_RGB: return "rgb";
    case NC_PANEL_TRANSPORT_DSI: return "dsi";
    default: return "?";
    }
}
