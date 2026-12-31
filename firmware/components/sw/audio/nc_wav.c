// nc_wav.c — 純 C WAV header reader（見 nc_wav.h）。
#include "nc_wav.h"

#include <string.h>

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

const char *nc_wav_err_name(nc_wav_err_t err)
{
    switch (err) {
    case NC_WAV_OK:                    return "ok";
    case NC_WAV_ERR_ARG:               return "arg";
    case NC_WAV_ERR_OPEN:              return "open";
    case NC_WAV_ERR_IO:                return "io";
    case NC_WAV_ERR_RIFF:              return "riff";
    case NC_WAV_ERR_FMT:               return "fmt";
    case NC_WAV_ERR_DATA:              return "data";
    case NC_WAV_ERR_UNSUPPORTED_FORMAT:return "unsupported_format";
    case NC_WAV_ERR_UNSUPPORTED_BITS:  return "unsupported_bits";
    case NC_WAV_ERR_UNSUPPORTED_CHANNELS: return "unsupported_channels";
    default:                           return "unknown";
    }
}

static esp_err_t fail(nc_wav_err_t *why, nc_wav_err_t e)
{
    if (why != NULL) {
        *why = e;
    }
    switch (e) {
    case NC_WAV_ERR_ARG:               return ESP_ERR_INVALID_ARG;
    case NC_WAV_ERR_OPEN:              return ESP_ERR_NOT_FOUND;
    case NC_WAV_ERR_IO:                return ESP_FAIL;
    case NC_WAV_ERR_RIFF:
    case NC_WAV_ERR_FMT:
    case NC_WAV_ERR_DATA:              return ESP_ERR_INVALID_ARG;
    case NC_WAV_ERR_UNSUPPORTED_FORMAT:
    case NC_WAV_ERR_UNSUPPORTED_BITS:
    case NC_WAV_ERR_UNSUPPORTED_CHANNELS:
        return ESP_ERR_NOT_SUPPORTED;
    default:                           return ESP_FAIL;
    }
}

esp_err_t nc_wav_parse_fp(FILE *fp, nc_wav_info_t *out, nc_wav_err_t *why)
{
    if (why != NULL) {
        *why = NC_WAV_OK;
    }
    if (out == NULL || fp == NULL) {
        return fail(why, NC_WAV_ERR_ARG);
    }
    memset(out, 0, sizeof(*out));

    // 用 seek end 拿實際檔案大小：natural frame count 要對實際 bytes，
    // 唔可以只信 header（截短／串流 WAV）。
    if (fseek(fp, 0, SEEK_END) != 0) {
        return fail(why, NC_WAV_ERR_IO);
    }
    const long end = ftell(fp);
    if (end < 0) {
        return fail(why, NC_WAV_ERR_IO);
    }
    if (fseek(fp, 0, SEEK_SET) != 0) {
        return fail(why, NC_WAV_ERR_IO);
    }
    const uint64_t file_size = (uint64_t)end;

    uint8_t hdr[12];
    if (file_size < 12 || fread(hdr, 1, sizeof(hdr), fp) != sizeof(hdr)) {
        return fail(why, NC_WAV_ERR_RIFF);
    }
    if (memcmp(hdr, "RIFF", 4) != 0 || memcmp(hdr + 8, "WAVE", 4) != 0) {
        return fail(why, NC_WAV_ERR_RIFF);
    }
    // RIFF size 好多工具寫得唔準（串流／邊寫邊改）；只做最低限度 sanity check。
    if (rd32(hdr + 4) < 4) {
        return fail(why, NC_WAV_ERR_RIFF);
    }

    bool have_fmt = false;
    bool have_data = false;
    uint8_t fmt[16];
    uint32_t data_off = 0;
    uint32_t declared = 0;
    uint64_t pos = 12;

    while (pos + 8 <= file_size) {
        uint8_t ch[8];
        if (fseek(fp, (long)pos, SEEK_SET) != 0 || fread(ch, 1, 8, fp) != 8) {
            return fail(why, NC_WAV_ERR_IO);
        }
        const uint64_t cdata = pos + 8;
        const uint32_t csize = rd32(ch + 4);
        if (cdata > file_size) {
            break;
        }
        if (memcmp(ch, "fmt ", 4) == 0) {
            if (csize < 16 || cdata + 16 > file_size) {
                return fail(why, NC_WAV_ERR_FMT);
            }
            if (fseek(fp, (long)cdata, SEEK_SET) != 0 || fread(fmt, 1, 16, fp) != 16) {
                return fail(why, NC_WAV_ERR_FMT);
            }
            have_fmt = true;
            // 唔需要再讀；繼續搵 data。未知 fmt extension bytes 由 csize 跳過。
        } else if (memcmp(ch, "data", 4) == 0) {
            data_off = (uint32_t)cdata;
            declared = csize;
            have_data = true;
            break;
        }
        const uint64_t next = cdata + (uint64_t)csize + (uint64_t)(csize & 1u);
        if (next <= pos) {                   // overflow／壞 chunk size
            return fail(why, NC_WAV_ERR_RIFF);
        }
        if (next > file_size) {
            break;                           // chunk list 被截；下面缺 fmt／data 會報
        }
        pos = next;
    }
    if (!have_fmt) {
        return fail(why, NC_WAV_ERR_FMT);
    }
    if (!have_data) {
        return fail(why, NC_WAV_ERR_DATA);
    }

    out->format_tag = rd16(fmt + 0);
    out->channels = rd16(fmt + 2);
    out->sample_rate = rd32(fmt + 4);
    out->byte_rate = rd32(fmt + 8);
    out->block_align = rd16(fmt + 12);
    out->bits_per_sample = rd16(fmt + 14);

    if (out->format_tag != 1) {
        return fail(why, NC_WAV_ERR_UNSUPPORTED_FORMAT);
    }
    if (out->bits_per_sample != 16) {
        return fail(why, NC_WAV_ERR_UNSUPPORTED_BITS);
    }
    if (out->channels != 1 && out->channels != 2) {
        return fail(why, NC_WAV_ERR_UNSUPPORTED_CHANNELS);
    }
    if (out->sample_rate == 0 || out->sample_rate > 1000000u) {
        return fail(why, NC_WAV_ERR_FMT);
    }
    const uint32_t expect_align = (uint32_t)out->channels * 2u;
    // 16-bit PCM 的 block_align／byte_rate 係 header 自洽性檢查；唔一致
    // （例如 8-bit header 扮 16-bit）就明示拒絕，唔靠估算。
    if (out->block_align != expect_align) {
        return fail(why, NC_WAV_ERR_FMT);
    }
    if (out->byte_rate != out->sample_rate * expect_align) {
        return fail(why, NC_WAV_ERR_FMT);
    }

    const uint64_t avail = (data_off <= file_size) ? (file_size - data_off) : 0u;
    uint64_t use = 0;
    bool truncated = false;
    if (declared == 0xFFFFFFFFu) {
        use = avail;                         // 串流 WAV：讀到 EOF
    } else if ((uint64_t)declared > avail) {
        use = avail;                         // 截短：natural 長度用實際 bytes
        truncated = true;
    } else {
        use = declared;
    }
    uint64_t frames = use / expect_align;
    if (frames > 0xFFFFFFFFu) {
        frames = 0xFFFFFFFFu;
    }
    out->declared_data_bytes = declared;
    out->data_bytes = (uint32_t)(frames * expect_align);
    out->total_frames = (uint32_t)frames;
    out->data_offset = data_off;
    out->truncated = truncated;
    return ESP_OK;
}

esp_err_t nc_wav_parse_file(const char *path, nc_wav_info_t *out, nc_wav_err_t *why)
{
    if (why != NULL) {
        *why = NC_WAV_OK;
    }
    if (path == NULL || out == NULL) {
        return fail(why, NC_WAV_ERR_ARG);
    }
    FILE *fp = fopen(path, "rb");
    if (fp == NULL) {
        return fail(why, NC_WAV_ERR_OPEN);
    }
    const esp_err_t e = nc_wav_parse_fp(fp, out, why);
    (void)fclose(fp);
    return e;
}
