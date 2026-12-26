// nc_hw_action.c — 舊專案 hw_actions 遷移：0x1401 HW_CTL／0x1402 HW_QUERY。
//
// 0x1401 係**單向**（舊專案經 ESP-NOW 廣播）：成功／失敗都只 log，唔回覆。
// type（沿用舊 hw_manager.py）：0=PIN、1=PWM、3=I2C、8=VBTN；另 label=enc_delta
// （舊 code 用 type=0xFE）。
#include <string.h>

#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_log.h"
#include "nc4.h"
#include "nc_action.h"
#include "nc_enc_drv.h"
#include "nc_hw.h"
#include "nc_hw_action.h"
#include "nc_pwm_drv.h"
#include "nc_i2c_drv.h"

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

// player_task 可能唔喺度（非 display build）；weak ref，有 build 先接。
extern bool nc_player_busy(void) __attribute__((weak));
extern esp_err_t nc_player_stop(void) __attribute__((weak));

static bool stop_player_if_busy(void)
{
    if (nc_player_busy != NULL && nc_player_stop != NULL && nc_player_busy()) {
        (void)nc_player_stop();
        ESP_LOGI(TAG, "播放中→按鍵停 play（返 UI）");
        return true;
    }
    return false;
}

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
        if (stop_player_if_busy()) {
            prev[0] = value;
            return;       // 唔注入 UI；player_task 收 stop→player_mix end→reload UI
        }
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

    if (c.type == HW_TYPE_ENC_EVENT && strcmp(c.label, "enc_home") == 0) {
        if (stop_player_if_busy()) {
            return;
        }
        nc_enc_drv_inject_home();
        ESP_LOGI(TAG, "HW_CTL enc_home（長按返回）");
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
        // 其餘 label：直接 GPIO 輸出（handler 已喺 decoder task context，唔使再經
        // owner task／queue）。保留舊 GPIO owner 嘅保留腳位＋claim 檢查。
        if (c.id > 48 || nc_hw_reserved(c.id) ||
            nc_hw_pin_claimed_by_other(c.id, "gpio")) {
            ESP_LOGW(TAG, "HW_CTL pin %u 被拒（保留／已 claim）", (unsigned)c.id);
            return;
        }
        const gpio_config_t io = {
            .pin_bit_mask = (1ULL << c.id),
            .mode = GPIO_MODE_OUTPUT,
            .pull_up_en = GPIO_PULLUP_DISABLE,
            .pull_down_en = GPIO_PULLDOWN_DISABLE,
            .intr_type = GPIO_INTR_DISABLE,
        };
        esp_err_t e = gpio_config(&io);
        if (e == ESP_OK) {
            e = gpio_set_level((gpio_num_t)c.id, c.value ? 1 : 0);
        }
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
    char json[224];
    uint8_t ok = 0;

    if (type == HW_TYPE_PWM) {
        if (nc_pwm_drv_ready() && (int)id < nc_pwm_drv_count()) {
            snprintf(json, sizeof(json), "{\"pwm\":%u}", (unsigned)nc_pwm_drv_get(id));
        } else {
            snprintf(json, sizeof(json), "{\"err\":\"no_pwm\"}");
        }
    } else if (type == HW_TYPE_I2C) {
        uint8_t addrs[20];
        int n_found = 0;
        const esp_err_t e = nc_i2c_drv_scan((int)id, addrs, (int)sizeof addrs,
                                            &n_found);
        if (e != ESP_OK) {
            snprintf(json, sizeof(json), "{\"err\":\"%s\"}",
                     (e == ESP_ERR_INVALID_STATE) ? "no_i2c" : esp_err_to_name(e));
        } else {
            int n = snprintf(json, sizeof(json), "{\"bus\":%u,\"addrs\":[",
                             (unsigned)id);
            for (int i = 0; i < n_found; i++) {
                n += snprintf(json + n, sizeof(json) - (size_t)n,
                              "%s\"0x%02X\"", (i > 0) ? "," : "",
                              (unsigned)addrs[i]);
            }
            (void)snprintf(json + n, sizeof(json) - (size_t)n, "]}");
        }
    } else {
        snprintf(json, sizeof(json), "{\"err\":\"type\"}");
    }

    uint8_t rsp[256];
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
