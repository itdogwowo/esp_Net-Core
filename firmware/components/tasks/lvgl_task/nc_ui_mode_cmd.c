// nc_ui_mode_cmd.c — display-only build 的 NC4 `0x3105 MODE_SET` 入口。
//
// 為什麼要它：CP-F 係 display-only（CONFIG_NETCORE_CONTENT 未開 → 冇 render_task 的
// content mode manager），所以 `0x3105 MODE_SET` 以前完全冇 handler：經 S3 送達但唔會
// 令 UI 跳模式，只能靠 `/data/ui/action` 模擬「入 edit → 轉下一格 → confirm」。
// 呢個 module 只喺冇 CONFIG_NETCORE_CONTENT 時編入；有 content manager 的 build 照舊由
// nc_px_content_action.c 處理 0x3105（避免重複登記同一條 cmd）。
//
// 語義跟 nc_px_content_action.c：MODE_SET 冇 ACK；payload =
//   [type u8 (0=all、1=LED), mode_id u8, start_delay_ms u16 LE, brightness u8 (255=不變)]
// mode_id 係目錄 id 的低 byte（0x0103 → 送 0x03）。
#include "sdkconfig.h"

#if !CONFIG_NETCORE_CONTENT

#include <stdint.h>

#include "esp_err.h"
#include "esp_log.h"

#include "nc4.h"
#include "nc_action.h"
#include "nc_ui_spec.h"

static const char *TAG = "ui_mode";

#define CMD_MODE_SET 0x3105

static void on_mode_set(nc4_ctx_t *ctx, const nc4_frame_t *f)
{
    (void)ctx;
    const uint8_t type = (f->len >= 1) ? f->data[0] : 0;
    const uint8_t raw_id = (f->len >= 2) ? f->data[1] : 0;
    const uint16_t delay = (f->len >= 4)
                               ? (uint16_t)(f->data[2] | ((uint16_t)f->data[3] << 8))
                               : 0;
    const uint8_t bri = (f->len >= 5) ? f->data[4] : 255;
    if (type != 0 && type != 1) {
        ESP_LOGW(TAG, "MODE_SET：mode_type=%u 未支援（只有 LED=1／全部=0）", type);
        return;
    }
    if (raw_id == 0) {
        ESP_LOGW(TAG, "MODE_SET：mode_id=0 無效");
        return;
    }
    const uint16_t mode_id = (uint16_t)(0x0100u | raw_id);
    nc_ui_mode_request(mode_id, delay, bri);
    ESP_LOGI(TAG, "MODE_SET（display-only）：type=%u mode=0x%04X delay=%u ms brightness=%u → UI",
             (unsigned)type, (unsigned)mode_id, (unsigned)delay, (unsigned)bri);
}

static const nc_action_t s_actions[] = {
    { CMD_MODE_SET, on_mode_set, "display" },
};

NC_ACTION_TABLE_DEF(nc_ui_mode_action_table, "ui_mode", s_actions);

// 同 content build 一樣：廣播 MODE_SET 要執行、唔回覆。
static const nc_bcast_rule_t s_ui_mode_bcast_rules[] = {
    { CMD_MODE_SET, NC_ACT_BCAST_EXEC_SILENT },
};

NC_ACTION_BCAST_DEF(s_ui_mode_bcast_rules);

#endif  // !CONFIG_NETCORE_CONTENT
