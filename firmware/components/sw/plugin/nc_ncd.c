#include "nc_ncd.h"

#include <string.h>

#include "nc_mod_abi.h"   // v2：payload ABI 版本

// 只用固定位移解欄位，不靠 struct packing —— 這樣任何編譯器/平台結果都一樣，
// 也順便讓「格式改版」變成一件看得見的事。
#define OFF_MAGIC      0
#define OFF_VERSION    4
#define OFF_KIND       6
#define OFF_CORE       7
#define OFF_LAYER      8
#define OFF_PRIO       9
#define OFF_FPS        10
#define OFF_PX         12
#define OFF_FLAGS      14
#define OFF_STACK      16
#define OFF_BUDGET     20
#define OFF_MEM        24
#define OFF_CMDS_OFF   28
#define OFF_NCMDS      32
#define OFF_META_SIZE  34
#define OFF_META_OFF   36

static uint16_t rd_u16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// ── v2（統一）：只有身份＋mem_bytes；排程／px／fps／cmds 唔再喺 manifest ──
#define V2_OFF_MAGIC 0
#define V2_OFF_VERSION 4
#define V2_OFF_KIND 6
#define V2_OFF_ABI 7
#define V2_OFF_FLAGS 8
#define V2_OFF_MEM 12
#define V2_OFF_META_OFF 16
#define V2_OFF_META_SIZE 20
#define V2_OFF_STACK 24
#define V2_OFF_CORE 28

static nc_ncd_err_t parse_v2(const uint8_t *p, size_t len, uint32_t file_size, nc_ncd_t *out)
{
    if (len < NC_NCD_V2_HDR_SIZE) {
        return NC_NCD_ERR_MAGIC;          // 截斷
    }
    const uint8_t kind = p[V2_OFF_KIND];
    if (kind != NC_NCD_KIND_TASK && kind != NC_NCD_KIND_EFFECT) {
        return NC_NCD_ERR_KIND;           // system（0）一律拒絕
    }
    const uint32_t stack = rd_u32(p + V2_OFF_STACK);
    if (stack != 0 && (stack < 1024 || stack > NC_NCD_MAX_STACK)) {
        return NC_NCD_ERR_STACK;          // 模組自述 stack：0 = 預設
    }
    const int8_t core_pref = (int8_t)p[V2_OFF_CORE];
    if (core_pref != -2 && core_pref != 0 && core_pref != 1) {
        return NC_NCD_ERR_CORE;           // -2 不講、0／1 建議（-1 不存在）
    }
    if (p[V2_OFF_ABI] != NC_MOD_ABI_V2) {
        return NC_NCD_ERR_ABI;            // payload 一定要 ABI v2（兩個 kind 同一契約）
    }
    const uint32_t mem = rd_u32(p + V2_OFF_MEM);
    if (mem > NC_NCD_MAX_MEM) {
        return NC_NCD_ERR_MEM;
    }
    const uint32_t meta_off = rd_u32(p + V2_OFF_META_OFF);
    const uint16_t meta_size = rd_u16(p + V2_OFF_META_SIZE);
    if (meta_off != 0 && (uint64_t)meta_off + meta_size > file_size) {
        return NC_NCD_ERR_META;
    }
    memset(out, 0, sizeof(*out));
    out->ver = NC_NCD_VERSION_V2;
    out->kind = kind;
    out->core = -1;                       // 排程搬去 host 政策層
    out->layer = 0;
    out->prio = 0;
    out->fps = 0;                         // 生產者唔管節奏
    out->px = 0;                          // px 係 in region
    out->stack = stack;                  // 模組自述（0 = 預設）
    out->budget_us = 0;                   // 用 host 預設（可被政策覆寫）
    out->mem_bytes = mem;
    out->flags = rd_u16(p + V2_OFF_FLAGS);
    out->meta_off = meta_off;
    out->meta_size = meta_size;
    return NC_NCD_OK;
}

const char *nc_ncd_err_name(nc_ncd_err_t err)
{
    switch (err) {
    case NC_NCD_OK:            return "ok";
    case NC_NCD_ERR_MAGIC:     return "bad magic";
    case NC_NCD_ERR_VERSION:   return "unsupported version";
    case NC_NCD_ERR_KIND:      return "bad kind";
    case NC_NCD_ERR_CORE:      return "bad core";
    case NC_NCD_ERR_LAYER:     return "bad layer";
    case NC_NCD_ERR_PRIO:      return "bad priority";
    case NC_NCD_ERR_STACK:     return "bad stack";
    case NC_NCD_ERR_FPS:       return "bad fps";
    case NC_NCD_ERR_PX:        return "bad px";
    case NC_NCD_ERR_MEM:       return "bad mem_bytes";
    case NC_NCD_ERR_BUDGET:    return "bad budget";
    case NC_NCD_ERR_CMDS:      return "bad cmd table";
    case NC_NCD_ERR_ABI:       return "payload abi != v2";
    case NC_NCD_ERR_META:      return "bad meta range";
    default:                   return "?";
    }
}

// v1 解析保留做工具／診斷（loader 已拒絕 v1；2026-11-29 退役）。
// 真正載入只會行 v2。
nc_ncd_err_t nc_ncd_parse(const void *buf, size_t len, uint32_t file_size, nc_ncd_t *out)
{
    if (buf == NULL || out == NULL) {
        return NC_NCD_ERR_MAGIC;
    }
    if (len < 8) {
        return NC_NCD_ERR_MAGIC;          // 連 magic＋version 都唔夠
    }
    const uint8_t *p = (const uint8_t *)buf;

    if (rd_u32(p + OFF_MAGIC) != NC_NCD_MAGIC) {
        return NC_NCD_ERR_MAGIC;
    }
    const uint16_t ver = rd_u16(p + OFF_VERSION);
    if (ver == NC_NCD_VERSION_V2) {
        return parse_v2(p, len, file_size, out);
    }
    if (ver != NC_NCD_VERSION) {
        return NC_NCD_ERR_VERSION;
    }
    if (len < NC_NCD_HDR_SIZE) {
        return NC_NCD_ERR_MAGIC;
    }

    const uint8_t kind = p[OFF_KIND];
    // 載入的任務不能自稱 system：system 是「不可卸載、固定順序」的那一層，
    // 由韌體決定，不是由一個可以被換掉的檔案決定。
    if (kind != NC_NCD_KIND_NORMAL && kind != NC_NCD_KIND_EFFECT) {
        return NC_NCD_ERR_KIND;
    }

    const int8_t core = (int8_t)p[OFF_CORE];
    if (core < -1 || core > 1) {
        return NC_NCD_ERR_CORE;
    }

    const uint8_t layer = p[OFF_LAYER];
    if (layer > 7) {
        return NC_NCD_ERR_LAYER;
    }

    const uint8_t prio = p[OFF_PRIO];
    if (prio == 0 || prio > 24) {         // 0 = idle；configMAX_PRIORITIES 預設 25
        return NC_NCD_ERR_PRIO;
    }

    const uint32_t stack = rd_u32(p + OFF_STACK);
    if (stack != 0 && (stack < 1024 || stack > NC_NCD_MAX_STACK)) {
        return NC_NCD_ERR_STACK;
    }

    const uint16_t fps = rd_u16(p + OFF_FPS);
    if (fps > NC_NCD_MAX_FPS) {
        return NC_NCD_ERR_FPS;
    }

    const uint16_t px = rd_u16(p + OFF_PX);
#if NC_NCD_MAX_PX < 65535u
    if (px > NC_NCD_MAX_PX) {          // uint16 欄位：上限放寬到 65535 時這段自動消失
        return NC_NCD_ERR_PX;
    }
#endif

    const uint32_t budget = rd_u32(p + OFF_BUDGET);
    if (budget > NC_NCD_MAX_BUDGET_US) {
        return NC_NCD_ERR_BUDGET;
    }

    const uint32_t mem = rd_u32(p + OFF_MEM);
    if (mem > NC_NCD_MAX_MEM) {
        return NC_NCD_ERR_MEM;
    }

    const uint32_t cmds_off = rd_u32(p + OFF_CMDS_OFF);
    const uint16_t ncmds = rd_u16(p + OFF_NCMDS);
    if (ncmds > NC_NCD_MAX_CMDS) {
        return NC_NCD_ERR_CMDS;
    }
    if (ncmds > 0) {
        if (cmds_off == 0) {
            return NC_NCD_ERR_CMDS;
        }
        const uint64_t end = (uint64_t)cmds_off + (uint64_t)ncmds * 2u;
        if (end > file_size) {
            return NC_NCD_ERR_CMDS;       // 指令表跑到檔案外面
        }
    }

    memset(out, 0, sizeof(*out));
    out->ver = NC_NCD_VERSION;
    out->kind = kind;
    out->core = core;
    out->layer = layer;
    out->prio = prio;
    out->fps = fps;
    out->px = px;
    out->stack = stack;
    out->budget_us = budget;
    out->mem_bytes = mem;
    out->cmds_off = cmds_off;
    out->ncmds = ncmds;
    out->flags = rd_u16(p + OFF_FLAGS);
    out->meta_size = rd_u16(p + OFF_META_SIZE);
    out->meta_off = rd_u32(p + OFF_META_OFF);
    return NC_NCD_OK;
}

bool nc_ncd_cmd_at(const uint8_t *file, size_t file_size, const nc_ncd_t *m,
                   int i, uint16_t *cmd)
{
    if (file == NULL || m == NULL || cmd == NULL || i < 0 || i >= m->ncmds) {
        return false;
    }
    const size_t off = (size_t)m->cmds_off + (size_t)i * 2u;
    if (off + 2 > file_size) {
        return false;
    }
    *cmd = rd_u16(file + off);
    return true;
}
