// nc_hw_action.c — 舊專案 hw_actions 遷移：0x1401 HW_CTL／0x1402 HW_QUERY。
//
// 0x1401 係**單向**（舊專案經 ESP-NOW 廣播）：成功／失敗都只 log，唔回覆。
// type（沿用舊 hw_manager.py）：0=PIN、1=PWM、3=I2C、8=VBTN；另 label=enc_delta
// （舊 code 用 type=0xFE）。
#include <string.h>

#include "esp_log.h"
#include "nc4.h"
#include "nc_action.h"
#include "nc_enc_drv.h"
#include "nc_hw.h"
#include "nc_hw_gpio.h"
#include "nc_hw_action.h"
#include "nc_pwm_drv.h"

static const char *TAG = "hw_action";

#define NC4_CMD_HW_CTL     0x1401
#define NC4_CMD_HW_QUERY   0x1402
#define NC4_CMD_HW_QUERY_RSP 0x1409

#define HW_TYPE_PIN  0u
#define HW_TYPE_PWM  1u
#define HW_TYPE_I2C  3u
#define HW_TYPE_VBTN 8u
#define HW_TYPE_ENC_EVENT 0xFEu

static uint8_t s_btn_prev[2] = {1, 1};    // [0]=back、[1]=confirm（active-low）
static uint8_t s_vbtn_prev[2] = {1, 1};   // 舊 _VBTN_SYNC：vbtn0=btn、vbtn1=encC

static void send_payload(nc4_ctx_t *ctx, uint16_t cmd, const uint8_t *p, size_t n)
{
    if (ctx == NULL || ctx->send == NULL) {
        return;
    }
    uint8_t frame[NC4_HDR_LEN + 256 + NC4_CRC_LEN];
    if (n > 256) {
        return;
    }
    const int len = nc4_pack_into(frame, sizeof(frame), cmd, nc4_reply_addr(ctx), p, n);
    if (len > 0) {
        (void)ctx->send(ctx->send_arg, frame, (size_t)len);
    }
}

static void inject_button_edge(uint8_t *prev, bool is_confirm, uint8_t value)
{
    // 舊協議 active-low：0 = 按下。只喺 1→0 邊沿注入一次（對齊實體按鈕）。
    if (value == 0 && prev[0] != 0) {
        if (is_confirm) {
            nc_enc_drv_inject_confirm();
        } else {
            nc_enc_drv_inject_back();
        }
    }
    prev[0] = value;
}

static void on_hw_ctl(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)ctx;
    nc_hw_ctl_t c;
    if (!nc_hw_ctl_parse(f->data, f->len, &c)) {
        ESP_LOGW(TAG, "HW_CTL payload 唔合法（len=%u）", (unsigned)f->len);
        return;
    }

    if (c.type == HW_TYPE_ENC_EVENT || strcmp(c.label, "enc_delta") == 0) {
        const int16_t d = (int16_t)c.value;   // u16 signed delta
        nc_enc_drv_inject_delta(d);
        ESP_LOGI(TAG, "HW_CTL enc_delta=%+d", d);
        return;
    }

    if (c.type == HW_TYPE_VBTN) {
        if (c.id <= 1) {
            inject_button_edge(s_vbtn_prev + c.id, c.id == 1, (uint8_t)c.value);
            ESP_LOGI(TAG, "HW_CTL vbtn%u=%u", (unsigned)c.id, (unsigned)c.value);
        } else {
            ESP_LOGW(TAG, "HW_CTL vbtn id=%u 未支援（0=back、1=confirm）", (unsigned)c.id);
        }
        return;
    }

    if (c.type == HW_TYPE_PIN) {
        if (strcmp(c.label, "btn") == 0 || strcmp(c.label, "back") == 0) {
            inject_button_edge(s_btn_prev + 0, false, (uint8_t)c.value);
            ESP_LOGI(TAG, "HW_CTL btn=%u", (unsigned)c.value);
            return;
        }
        if (strcmp(c.label, "encC") == 0 || strcmp(c.label, "confirm") == 0) {
            inject_button_edge(s_btn_prev + 1, true, (uint8_t)c.value);
            ESP_LOGI(TAG, "HW_CTL encC=%u", (unsigned)c.value);
            return;
        }
        // 其餘 label：當直接 GPIO 輸出（經 hw_gpio owner，唔會繞過 claim）。
        nc_hw_cmd_t cmd = {
            .op = NC_HW_GPIO_SET,
            .pin = c.id,
            .arg = (uint8_t)(c.value ? 1 : 0),
        };
        const esp_err_t e = nc_hw_send(NC_HW_GPIO_NAME, &cmd);
        ESP_LOGI(TAG, "HW_CTL pin %u=%u → %s", (unsigned)c.id, (unsigned)c.value,
                 esp_err_to_name(e));
        return;
    }

    if (c.type == HW_TYPE_PWM) {
        if (!nc_pwm_drv_ready()) {
            ESP_LOGW(TAG, "HW_CTL PWM %u：PWM 未 install", (unsigned)c.id);
            return;
        }
        const esp_err_t e = nc_pwm_drv_set((int)c.id, c.value);
        ESP_LOGI(TAG, "HW_CTL pwm %u=%u → %s", (unsigned)c.id, (unsigned)c.value,
                 esp_err_to_name(e));
        return;
    }

    ESP_LOGW(TAG, "HW_CTL 未支援 type=0x%02X label=%s", c.type, c.label);
}

static void on_hw_query(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    if (f->len < 2) {
        return;
    }
    const uint8_t type = f->data[0];
    const uint8_t id = f->data[1];
    char json[96];
    uint8_t ok = 0;

    if (type == HW_TYPE_PWM) {
        if (nc_pwm_drv_ready() && (int)id < nc_pwm_drv_count()) {
            snprintf(json, sizeof(json), "{\"pwm\":%u}", (unsigned)nc_pwm_drv_get(id));
        } else {
            snprintf(json, sizeof(json), "{\"err\":\"no_pwm\"}");
        }
    } else if (type == HW_TYPE_I2C) {
        snprintf(json, sizeof(json), "{\"err\":\"i2c_not_migrated\"}");
    } else {
        snprintf(json, sizeof(json), "{\"err\":\"type\"}");
    }

    uint8_t rsp[128];
    const size_t jl = strlen(json);
    rsp[0] = ok;
    rsp[1] = type;
    rsp[2] = id;
    rsp[3] = (uint8_t)(jl & 0xFFu);
    rsp[4] = (uint8_t)(jl >> 8);
    memcpy(&rsp[5], json, jl);
    send_payload(ctx, NC4_CMD_HW_QUERY_RSP, rsp, 5 + jl);
}

static const nc_action_t s_actions[] = {
    { NC4_CMD_HW_CTL,   on_hw_ctl,   "hw" },
    { NC4_CMD_HW_QUERY, on_hw_query, "hw" },
};
NC_ACTION_TABLE_DEF(nc_hw_action_table, "hw", s_actions);

// 舊協議 HW_CTL 係單向廣播；保留舊行為（廣播下執行、唔回覆）。
static const nc_bcast_rule_t s_bcast[] = {
    { NC4_CMD_HW_CTL, NC_ACT_BCAST_EXEC_SILENT },
};
NC_ACTION_BCAST_DEF(s_bcast);
