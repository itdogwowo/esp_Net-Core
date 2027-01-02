// nc_player_comp.c — player compositor 核心（純 C17；零 IDF／LVGL 依賴）。
//
// 語義見 include/nc_player_comp.h：
//   · channel table（6 slots）只存 descriptor，唔 copy／唔 pin caller buffer；
//   · plan 純決策：z 排序、canvas intersect、alpha=0、full-canvas opaque 遮擋，
//     決定 NONE／DIRECT／BLEND；DIRECT 零 copy（out_px 直接指向 caller layer buffer，
//     保留原 fmt）；
//   · render_plan 只喺 BLEND 時寫 output：清背景 → 按 z 由低至高 clip＋blend，
//     輸出永遠 RGB565_LE；NONE／DIRECT 只確認成功，唔郁 out_buf。
#include "nc_player_comp.h"

#include <string.h>

// ── helpers ──────────────────────────────────────────────────────────

static void owner_copy(char *dst, const char *src)
{
    if (dst == NULL) {
        return;
    }
    memset(dst, 0, NC_COMP_OWNER_MAX);
    if (src == NULL) {
        return;
    }
    size_t n = strlen(src);
    if (n >= NC_COMP_OWNER_MAX) {
        n = NC_COMP_OWNER_MAX - 1u;
    }
    if (n > 0u) {
        memcpy(dst, src, n);
    }
    dst[n] = '\0';
}

static bool fmt_valid(uint8_t fmt)
{
    return fmt == (uint8_t)NC_COMP_FMT_RGB565_LE || fmt == (uint8_t)NC_COMP_FMT_RGB565_BE;
}

// layer 有效性（channel_set／plan 共用）：px 非 NULL、w/h > 0、fmt LE/BE、
// 有效 stride（0 => w*2）>= w*2 且放入 uint16、w*h*2 <= UINT32_MAX。
static bool layer_valid(const nc_comp_layer_t *l)
{
    if (l == NULL || l->px == NULL) {
        return false;
    }
    if (l->w == 0u || l->h == 0u) {
        return false;
    }
    if (!fmt_valid(l->fmt)) {
        return false;
    }
    const uint32_t need = (uint32_t)l->w * 2u;
    if (need > 0xFFFFu) {
        return false;
    }
    if (l->stride != 0u && (uint32_t)l->stride < need) {
        return false;
    }
    if ((uint64_t)l->w * (uint64_t)l->h * 2u > (uint64_t)UINT32_MAX) {
        return false;
    }
    return true;
}

// 有效 stride（bytes／row）；只可以喺 layer_valid 通過之後叫。
static uint32_t layer_eff_stride(const nc_comp_layer_t *l)
{
    if (l->stride != 0u) {
        return (uint32_t)l->stride;
    }
    return (uint32_t)l->w * 2u;
}

static void input_fill_layer(nc_comp_input_t *in, const nc_comp_layer_t *l)
{
    in->fmt = l->fmt;
    in->alpha = l->alpha;
    in->z = l->z;
    in->w = l->w;
    in->h = l->h;
    in->stride = (uint16_t)layer_eff_stride(l);
    in->x = l->x;
    in->y = l->y;
    in->seq = l->seq;
    in->px = l->px;
}

static uint16_t rd565(const uint8_t *p, uint8_t fmt)
{
    if (fmt == (uint8_t)NC_COMP_FMT_RGB565_BE) {
        return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
    }
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static void wr565_le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)(v >> 8);
}

// 同 nc_disp_stage.c 的 blend565 同一條公式：每通道 (src*a + dst*(255-a))/255。
static uint16_t blend565(uint16_t dst, uint16_t src, uint8_t alpha)
{
    const uint32_t a = alpha;
    const uint32_t ia = 255u - a;
    const uint32_t r = ((((uint32_t)(src >> 11) & 0x1Fu) * a +
                         ((uint32_t)(dst >> 11) & 0x1Fu) * ia) / 255u);
    const uint32_t g = ((((uint32_t)(src >> 5) & 0x3Fu) * a +
                         ((uint32_t)(dst >> 5) & 0x3Fu) * ia) / 255u);
    const uint32_t b = ((((uint32_t)src & 0x1Fu) * a +
                         ((uint32_t)dst & 0x1Fu) * ia) / 255u);
    return (uint16_t)((r << 11) | (g << 5) | b);
}

// ── 生命週期／channel 管理 ────────────────────────────────────────────

void nc_player_comp_init(nc_player_comp_t *c)
{
    if (c == NULL) {
        return;
    }
    memset(c, 0, sizeof(*c));
}

int nc_player_comp_channel_request(nc_player_comp_t *c, uint8_t kind, const char *owner)
{
    if (c == NULL) {
        return -1;
    }
    if (kind < (uint8_t)NC_COMP_KIND_VIDEO || kind >= (uint8_t)NC_COMP_KIND_MAX) {
        return -1;
    }
    for (uint32_t i = 0; i < NC_COMP_MAX_CHANNELS; i++) {
        nc_comp_channel_slot_t *s = &c->slots[i];
        if (s->used) {
            continue;
        }
        memset(s, 0, sizeof(*s));
        s->used = 1u;
        s->kind = kind;
        s->has_layer = 0u;
        owner_copy(s->owner, owner);
        return (int)i;
    }
    return -1;
}

bool nc_player_comp_channel_release(nc_player_comp_t *c, int ch)
{
    if (c == NULL || ch < 0 || ch >= (int)NC_COMP_MAX_CHANNELS) {
        return false;
    }
    nc_comp_channel_slot_t *s = &c->slots[ch];
    if (!s->used) {
        return false;
    }
    memset(s, 0, sizeof(*s));
    return true;
}

void nc_player_comp_clear_layers(nc_player_comp_t *c)
{
    if (c == NULL) {
        return;
    }
    for (uint32_t i = 0; i < NC_COMP_MAX_CHANNELS; i++) {
        c->slots[i].has_layer = 0u;
    }
}

uint8_t nc_player_comp_channel_count(const nc_player_comp_t *c)
{
    if (c == NULL) {
        return 0u;
    }
    uint8_t n = 0u;
    for (uint32_t i = 0; i < NC_COMP_MAX_CHANNELS; i++) {
        if (c->slots[i].used) {
            n++;
        }
    }
    return n;
}

uint8_t nc_player_comp_resource_count(const nc_player_comp_t *c)
{
    if (c == NULL) {
        return 0u;
    }
    uint8_t n = 0u;
    for (uint32_t i = 0; i < NC_COMP_MAX_CHANNELS; i++) {
        if (c->slots[i].used && c->slots[i].has_layer) {
            n++;
        }
    }
    return n;
}

bool nc_player_comp_channel_set(nc_player_comp_t *c, int ch, const nc_comp_layer_t *layer)
{
    if (c == NULL || ch < 0 || ch >= (int)NC_COMP_MAX_CHANNELS) {
        return false;
    }
    nc_comp_channel_slot_t *s = &c->slots[ch];
    if (!s->used) {
        return false;
    }
    if (!layer_valid(layer)) {
        return false;
    }
    nc_comp_layer_t l = *layer;
    l.stride = (uint16_t)layer_eff_stride(layer);
    l.kind = s->kind;
    l.channel = (uint8_t)ch;
    if (l.seq == 0u) {
        // 合成器配 seq：由 1 開始遞增（跳過 wrap 後的 0，因為 0 = caller 要求自動配）。
        do {
            c->next_seq++;
        } while (c->next_seq == 0u);
        l.seq = c->next_seq;
    }
    s->layer = l;
    s->has_layer = 1u;
    s->set_seq = l.seq;
    return true;
}

bool nc_player_comp_channel_clear(nc_player_comp_t *c, int ch)
{
    if (c == NULL || ch < 0 || ch >= (int)NC_COMP_MAX_CHANNELS) {
        return false;
    }
    nc_comp_channel_slot_t *s = &c->slots[ch];
    if (!s->used) {
        return false;
    }
    s->has_layer = 0u;
    return true;
}

bool nc_player_comp_channel_get(const nc_player_comp_t *c, int ch, nc_comp_input_t *out)
{
    if (c == NULL || out == NULL || ch < 0 || ch >= (int)NC_COMP_MAX_CHANNELS) {
        return false;
    }
    const nc_comp_channel_slot_t *s = &c->slots[ch];
    if (!s->used) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->channel = (uint8_t)ch;
    out->kind = s->kind;
    out->flags = NC_COMP_INPUT_REQUESTED;
    owner_copy(out->owner, s->owner);
    if (s->has_layer) {
        out->flags |= NC_COMP_INPUT_HAS_LAYER;
        input_fill_layer(out, &s->layer);
    }
    return true;
}

void nc_player_comp_snapshot(const nc_player_comp_t *c, uint16_t canvas_w, uint16_t canvas_h,
                             nc_comp_snapshot_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (c == NULL) {
        return;
    }

    // 有有效 canvas 就借 plan 計 visible／hidden；canvas 無效（0／太大）就只報
    // requested／has_layer。
    nc_comp_plan_t plan;
    bool planned = false;
    if (canvas_w > 0u && canvas_h > 0u) {
        planned = nc_player_comp_plan(c, canvas_w, canvas_h, &plan);
    }

    uint8_t n_channels = 0u;
    uint8_t n_resources = 0u;
    for (uint32_t i = 0; i < NC_COMP_MAX_CHANNELS; i++) {
        const nc_comp_channel_slot_t *s = &c->slots[i];
        if (!s->used) {
            continue;
        }
        n_channels++;
        if (s->has_layer) {
            n_resources++;
        }
    }
    out->n_channels = n_channels;
    out->n_resources = n_resources;
    if (planned) {
        out->n_channels = plan.n_channels;
        out->n_resources = plan.n_resources;
        out->n_visible = plan.n_visible;
        out->n_hidden = plan.n_hidden;
    }

    uint8_t k = 0u;
    for (uint32_t i = 0; i < NC_COMP_MAX_CHANNELS; i++) {
        const nc_comp_channel_slot_t *s = &c->slots[i];
        if (!s->used) {
            continue;
        }
        nc_comp_input_t *in = &out->inputs[k++];
        in->channel = (uint8_t)i;
        in->kind = s->kind;
        in->flags = NC_COMP_INPUT_REQUESTED;
        owner_copy(in->owner, s->owner);
        if (!s->has_layer) {
            continue;
        }
        in->flags |= NC_COMP_INPUT_HAS_LAYER;
        input_fill_layer(in, &s->layer);
        if (planned) {
            bool visible = false;
            for (uint32_t j = 0;
                 j < NC_COMP_MAX_CHANNELS && j < (uint32_t)plan.n_layers; j++) {
                if (plan.layers[j].channel == (uint8_t)i) {
                    visible = true;
                    break;
                }
            }
            in->flags |= visible ? NC_COMP_INPUT_VISIBLE : NC_COMP_INPUT_HIDDEN;
        }
    }
}

// ── 決策 ──────────────────────────────────────────────────────────────

bool nc_player_comp_plan(const nc_player_comp_t *c, uint16_t canvas_w, uint16_t canvas_h,
                         nc_comp_plan_t *out)
{
    if (c == NULL || out == NULL) {
        return false;
    }
    if (canvas_w == 0u || canvas_h == 0u) {
        return false;
    }
    const uint64_t canvas_bytes = (uint64_t)canvas_w * (uint64_t)canvas_h * 2u;
    if (canvas_bytes > (uint64_t)UINT32_MAX) {
        return false;
    }

    memset(out, 0, sizeof(*out));
    out->canvas_w = canvas_w;
    out->canvas_h = canvas_h;
    out->bg565 = 0u;   // plan 階段未決定背景色；render_plan(BLEND) 才填 caller 的 bg565

    uint8_t n_channels = 0u;
    uint8_t n_resources = 0u;
    nc_comp_layer_t cand[NC_COMP_MAX_CHANNELS];
    uint8_t n_cand = 0u;

    for (uint32_t i = 0; i < NC_COMP_MAX_CHANNELS; i++) {
        const nc_comp_channel_slot_t *s = &c->slots[i];
        if (!s->used) {
            continue;
        }
        n_channels++;
        if (!s->has_layer) {
            continue;
        }
        // has_layer 就算 resource（即使手動改壞 layer 都計 hidden）。
        n_resources++;
        const nc_comp_layer_t *l = &s->layer;
        if (!layer_valid(l)) {
            continue;
        }
        // 同 canvas intersect；完全唔重疊 → hidden。
        const int32_t lx1 = (int32_t)l->x + (int32_t)l->w;
        const int32_t ly1 = (int32_t)l->y + (int32_t)l->h;
        const int32_t x0 = l->x > 0 ? (int32_t)l->x : 0;
        const int32_t y0 = l->y > 0 ? (int32_t)l->y : 0;
        const int32_t x1 = lx1 < (int32_t)canvas_w ? lx1 : (int32_t)canvas_w;
        const int32_t y1 = ly1 < (int32_t)canvas_h ? ly1 : (int32_t)canvas_h;
        if (x0 >= x1 || y0 >= y1) {
            continue;
        }
        if (l->alpha == 0u) {
            continue;
        }
        cand[n_cand++] = *l;
    }

    // 按 z 升序、tie-break channel index 升序（插入排序 = stable）。
    for (uint8_t i = 1u; i < n_cand; i++) {
        const nc_comp_layer_t key = cand[i];
        uint8_t j = i;
        while (j > 0u) {
            const nc_comp_layer_t *prev = &cand[j - 1u];
            const bool after = (prev->z > key.z) ||
                               (prev->z == key.z && prev->channel > key.channel);
            if (!after) {
                break;
            }
            cand[j] = *prev;
            j--;
        }
        cand[j] = key;
    }

    // 遮擋：由最高 index 向下搵第一個 alpha==255 且完全覆蓋整個 canvas 的 layer。
    // 佢下面所有 candidates 被完全遮住（dropped）；effective = candidates[cut..]。
    int cut = -1;
    for (int i = (int)n_cand - 1; i >= 0; i--) {
        const nc_comp_layer_t *l = &cand[i];
        if (l->alpha != 255u) {
            continue;
        }
        if (l->x <= 0 && l->y <= 0 &&
            (int32_t)l->x + (int32_t)l->w >= (int32_t)canvas_w &&
            (int32_t)l->y + (int32_t)l->h >= (int32_t)canvas_h) {
            cut = i;
            break;
        }
    }
    const uint8_t first = cut >= 0 ? (uint8_t)cut : 0u;
    const uint8_t n_visible = (uint8_t)(n_cand - first);

    for (uint8_t i = 0u; i < n_visible; i++) {
        out->layers[i] = cand[first + i];
    }
    out->n_channels = n_channels;
    out->n_resources = n_resources;
    out->n_visible = n_visible;
    out->n_hidden = (uint8_t)(n_resources - n_visible);
    out->n_layers = n_visible;

    if (n_visible == 0u) {
        out->mode = (uint8_t)NC_COMP_MODE_NONE;
        return true;
    }

    bool direct = false;
    if (n_visible == 1u) {
        const nc_comp_layer_t *l = &out->layers[0];
        const int32_t lx1 = (int32_t)l->x + (int32_t)l->w;
        const int32_t ly1 = (int32_t)l->y + (int32_t)l->h;
        if (l->px != NULL && l->alpha == 255u && fmt_valid(l->fmt) &&
            layer_eff_stride(l) == (uint32_t)l->w * 2u &&
            l->x >= 0 && l->y >= 0 &&
            lx1 <= (int32_t)canvas_w && ly1 <= (int32_t)canvas_h) {
            direct = true;
            out->mode = (uint8_t)NC_COMP_MODE_DIRECT;
            out->out_px = l->px;
            out->out_x = l->x;
            out->out_y = l->y;
            out->out_w = l->w;
            out->out_h = l->h;
            out->out_fmt = l->fmt;
            out->out_bytes = (uint32_t)((uint64_t)l->w * (uint64_t)l->h * 2u);
        }
    }
    if (!direct) {
        out->mode = (uint8_t)NC_COMP_MODE_BLEND;
        out->out_px = NULL;
        out->out_x = 0;
        out->out_y = 0;
        out->out_w = canvas_w;
        out->out_h = canvas_h;
        out->out_fmt = (uint8_t)NC_COMP_FMT_RGB565_LE;
        out->out_bytes = (uint32_t)canvas_bytes;
    }
    return true;
}

// ── 輸出 ──────────────────────────────────────────────────────────────

bool nc_player_comp_render_plan(nc_comp_plan_t *plan, uint8_t *out_buf,
                                uint32_t out_cap, uint16_t bg565)
{
    if (plan == NULL) {
        return false;
    }
    const uint16_t cw = plan->canvas_w;
    const uint16_t ch = plan->canvas_h;
    if (cw == 0u || ch == 0u) {
        return false;
    }
    const uint64_t canvas_bytes = (uint64_t)cw * (uint64_t)ch * 2u;
    if (canvas_bytes > (uint64_t)UINT32_MAX) {
        return false;
    }

    if (plan->mode == (uint8_t)NC_COMP_MODE_NONE) {
        return true;
    }
    if (plan->mode == (uint8_t)NC_COMP_MODE_DIRECT) {
        // DIRECT：out_px 已經係 caller layer buffer（plan 設定）；唔寫任何像素。
        return true;
    }
    if (plan->mode != (uint8_t)NC_COMP_MODE_BLEND) {
        return false;
    }
    if (out_buf == NULL) {
        return false;
    }
    // 容量檢查用 uint64：out_cap 必須夠 plan->out_bytes 同 canvas bytes。
    if ((uint64_t)out_cap < (uint64_t)plan->out_bytes ||
        (uint64_t)out_cap < canvas_bytes) {
        return false;
    }

    // 1) 清背景（output LE：低 byte 先）。
    const uint32_t n_px = (uint32_t)cw * (uint32_t)ch;
    for (uint32_t i = 0u; i < n_px; i++) {
        wr565_le(out_buf + (size_t)i * 2u, bg565);
    }

    // 2) 逐層（z 升序）clip 到 canvas 再畫。
    uint8_t n_layers = plan->n_layers;
    if (n_layers > NC_COMP_MAX_CHANNELS) {
        n_layers = (uint8_t)NC_COMP_MAX_CHANNELS;
    }
    for (uint8_t li = 0u; li < n_layers; li++) {
        const nc_comp_layer_t *l = &plan->layers[li];
        if (!layer_valid(l) || l->alpha == 0u) {
            continue;
        }
        const uint8_t alpha = l->alpha;
        const uint32_t stride = layer_eff_stride(l);
        const int32_t lx1 = (int32_t)l->x + (int32_t)l->w;
        const int32_t ly1 = (int32_t)l->y + (int32_t)l->h;
        const int32_t x0 = l->x > 0 ? (int32_t)l->x : 0;
        const int32_t y0 = l->y > 0 ? (int32_t)l->y : 0;
        const int32_t x1 = lx1 < (int32_t)cw ? lx1 : (int32_t)cw;
        const int32_t y1 = ly1 < (int32_t)ch ? ly1 : (int32_t)ch;
        if (x0 >= x1 || y0 >= y1) {
            continue;
        }
        const bool full_inside = (l->x >= 0 && l->y >= 0 &&
                                  lx1 <= (int32_t)cw && ly1 <= (int32_t)ch);

        if (alpha == 255u && l->fmt == (uint8_t)NC_COMP_FMT_RGB565_LE) {
            if (full_inside && stride == (uint32_t)l->w * 2u && l->x == 0 &&
                l->w == cw) {
                // 快路徑：全層喺畫布內、緊湊 LE、而且佔滿整行（x=0,w=canvas_w）
                // → source／output 每行都連續，一次過 memcpy。
                memcpy(out_buf + (size_t)(uint16_t)l->y * (size_t)cw * 2u,
                       l->px, (size_t)l->w * (size_t)l->h * 2u);
                continue;
            }
            // LE opaque：逐行 clip span memcpy（stride > w*2 都啱，因為行內像素連續）。
            const size_t span = (size_t)(x1 - x0) * 2u;
            for (int32_t y = y0; y < y1; y++) {
                const uint8_t *src = l->px + (size_t)(y - l->y) * (size_t)stride +
                                     (size_t)(x0 - l->x) * 2u;
                uint8_t *dst = out_buf + ((size_t)y * (size_t)cw + (size_t)x0) * 2u;
                memcpy(dst, src, span);
            }
            continue;
        }

        // 其餘：BE（或 blend）逐 pixel。
        const size_t row_bytes = (size_t)cw * 2u;
        for (int32_t y = y0; y < y1; y++) {
            const uint8_t *srow = l->px + (size_t)(y - l->y) * (size_t)stride;
            uint8_t *drow = out_buf + (size_t)y * row_bytes;
            for (int32_t x = x0; x < x1; x++) {
                const uint16_t s = rd565(srow + (size_t)(x - l->x) * 2u, l->fmt);
                uint8_t *d = drow + (size_t)x * 2u;
                if (alpha == 255u) {
                    wr565_le(d, s);
                } else {
                    const uint16_t dv = (uint16_t)((uint16_t)d[0] | ((uint16_t)d[1] << 8));
                    wr565_le(d, blend565(dv, s, alpha));
                }
            }
        }
    }

    plan->out_px = out_buf;
    plan->out_fmt = (uint8_t)NC_COMP_FMT_RGB565_LE;
    plan->bg565 = bg565;   // out_bytes 不變
    return true;
}

bool nc_player_comp_build(const nc_player_comp_t *c, uint16_t canvas_w, uint16_t canvas_h,
                          uint8_t *out_buf, uint32_t out_cap, uint16_t bg565,
                          nc_comp_plan_t *out)
{
    if (out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    if (!nc_player_comp_plan(c, canvas_w, canvas_h, out)) {
        return false;
    }
    return nc_player_comp_render_plan(out, out_buf, out_cap, bg565);
}

const char *nc_player_comp_kind_name(uint8_t kind)
{
    switch (kind) {
    case NC_COMP_KIND_NONE:
        return "none";
    case NC_COMP_KIND_VIDEO:
        return "video";
    case NC_COMP_KIND_UI:
        return "ui";
    case NC_COMP_KIND_PIXEL:
        return "pixel";
    case NC_COMP_KIND_EXTRA:
        return "extra";
    default:
        return "unknown";
    }
}
