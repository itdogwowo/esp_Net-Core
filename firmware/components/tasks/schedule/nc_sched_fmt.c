// NCSCHED codec：`/schedule.json` 的二進位快取（見 nc_sched_fmt.h 的格式說明）。
//
// 呢個檔案係**純 C**、冇 ESP-IDF 依賴，所以 host test 可以直接編譯同一份 code。
#include "nc_sched_fmt.h"

#include <string.h>

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void wr16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

// CRC32/IEEE 的增量版本（table-less：排程檔細，唔值得 1 KB 表）。
static uint32_t crc_update(uint32_t crc, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    while (len-- > 0) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }
    return crc;
}

uint32_t nc_sched_crc32(const void *data, size_t len)
{
    return ~crc_update(0xFFFFFFFFu, data, len);
}

// blob 的 CRC 範圍 = header[0..28) ＋ item 表 ＋ frames（即「除 crc 自己之外」）。
static uint32_t blob_crc(const uint8_t *buf, size_t total)
{
    uint32_t crc = crc_update(0xFFFFFFFFu, buf, 28);
    crc = crc_update(crc, buf + NC_SCHED_HDR, total - NC_SCHED_HDR);
    return ~crc;
}

size_t nc_sched_size(const nc_sched_meta_t *meta, const nc_sched_item_t *items, size_t n)
{
    (void)meta;
    if (n > NC_SCHED_MAX_ITEMS || (n > 0 && items == NULL)) {
        return 0;
    }
    size_t frames = 0;
    for (size_t i = 0; i < n; i++) {
        if (items[i].frame == NULL || items[i].len < NC_SCHED_MIN_FRAME) {
            return 0;
        }
        frames += items[i].len;
        if (frames > 0xFFFFFFFFu) {
            return 0;
        }
    }
    return (size_t)NC_SCHED_HDR + n * NC_SCHED_ITEM + frames;
}

size_t nc_sched_encode(uint8_t *out, size_t cap, const nc_sched_meta_t *meta,
                       const nc_sched_item_t *items, size_t n)
{
    if (out == NULL || meta == NULL) {
        return 0;
    }
    const size_t need = nc_sched_size(meta, items, n);
    if (need == 0 || cap < need) {
        return 0;
    }
    memset(out, 0, need);
    static const char magic[NC_SCHED_MAGIC_BYTES] = { 'N', 'C', 'S', 'C', 'H', 'E', 'D', '\0' };
    memcpy(out, magic, NC_SCHED_MAGIC_BYTES);
    wr16(out + 8, (uint16_t)NC_SCHED_VER);
    wr16(out + 10, (uint16_t)n);
    wr16(out + 12, (uint16_t)meta->repeat);
    wr16(out + 14, 0);                          // rsv
    wr32(out + 16, meta->src_size);
    wr32(out + 20, meta->src_mtime);

    uint8_t *tab = out + NC_SCHED_HDR;
    uint8_t *frames = tab + n * NC_SCHED_ITEM;
    size_t off = 0;
    for (size_t i = 0; i < n; i++) {
        uint8_t *e = tab + i * NC_SCHED_ITEM;
        wr32(e, items[i].ms);
        wr16(e + 4, (uint16_t)off);
        wr16(e + 6, items[i].len);
        memcpy(frames + off, items[i].frame, items[i].len);
        off += items[i].len;
    }
    wr32(out + 24, (uint32_t)off);              // frames_len
    wr32(out + 28, blob_crc(out, need));
    return need;
}

esp_err_t nc_sched_decode(const uint8_t *buf, size_t len, nc_sched_blob_t *out)
{
    if (buf == NULL || out == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(out, 0, sizeof(*out));
    if (len < NC_SCHED_HDR) {
        return ESP_ERR_INVALID_SIZE;
    }
    static const char magic[NC_SCHED_MAGIC_BYTES] = { 'N', 'C', 'S', 'C', 'H', 'E', 'D', '\0' };
    if (memcmp(buf, magic, NC_SCHED_MAGIC_BYTES) != 0) {
        return ESP_ERR_INVALID_STATE;
    }
    if (rd16(buf + 8) != NC_SCHED_VER) {
        return ESP_ERR_INVALID_STATE;
    }
    const uint32_t n = rd16(buf + 10);
    if (n > NC_SCHED_MAX_ITEMS) {
        return ESP_ERR_INVALID_SIZE;
    }
    const uint32_t frames_len = rd32(buf + 24);
    const size_t expect = (size_t)NC_SCHED_HDR + (size_t)n * NC_SCHED_ITEM + frames_len;
    if (len != expect) {
        return ESP_ERR_INVALID_SIZE;
    }
    // item 表先做範圍檢查（唔使 CRC 都判得到），之後才驗 CRC：
    // 兩者任一壞都係「cache 唔可用」，分別在於 log 講邊個。
    //   off 必須由 0 順序接住、len ≥ 最小幀、唔可以越界。
    const uint8_t *tab = buf + NC_SCHED_HDR;
    size_t off = 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *e = tab + i * NC_SCHED_ITEM;
        const uint16_t eoff = rd16(e + 4);
        const uint16_t elen = rd16(e + 6);
        if (eoff != off || elen < NC_SCHED_MIN_FRAME) {
            return ESP_ERR_INVALID_SIZE;
        }
        off += elen;
        if (off > frames_len) {
            return ESP_ERR_INVALID_SIZE;
        }
    }
    if (off != frames_len) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (blob_crc(buf, len) != rd32(buf + 28)) {
        return ESP_FAIL;
    }
    out->meta.repeat = (int16_t)rd16(buf + 12);
    out->meta.src_size = rd32(buf + 16);
    out->meta.src_mtime = rd32(buf + 20);
    out->meta.frames_len = frames_len;
    out->n_items = n;
    out->items = tab;
    out->frames = tab + n * NC_SCHED_ITEM;
    return ESP_OK;
}

uint32_t nc_sched_item_ms(const nc_sched_blob_t *b, size_t i)
{
    if (b == NULL || b->items == NULL || i >= b->n_items) {
        return 0;
    }
    return rd32(b->items + i * NC_SCHED_ITEM);
}

esp_err_t nc_sched_item_frame(const nc_sched_blob_t *b, size_t i,
                              const uint8_t **frame, size_t *len)
{
    if (b == NULL || b->items == NULL || b->frames == NULL ||
        frame == NULL || len == NULL || i >= b->n_items) {
        return ESP_ERR_INVALID_ARG;
    }
    const uint8_t *e = b->items + i * NC_SCHED_ITEM;
    const uint16_t off = rd16(e + 4);
    const uint16_t flen = rd16(e + 6);
    if ((size_t)off + flen > b->meta.frames_len) {
        return ESP_ERR_INVALID_SIZE;
    }
    *frame = b->frames + off;
    *len = flen;
    return ESP_OK;
}
