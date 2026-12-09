// nc_ui_demo.c — M1 顯示測試頁（英文；中文 UI 喺 M2 由 ui_design/ JSON 來）。
//
// 目的：證明「面板 + LVGL + flush」整條路跑得通，而且睇得到數字：
//   · 三條色條（R／G／B）確認像素次序／顏色冇調轉；
//   · FPS／draw／pixels 即時數字（唔使接 USB 都睇得到）；
//   · 進度條每 50 ms 掃一次，確認 partial flush 冇撕裂。
//
// 只可以由 display task 呼叫（LVGL 唔係 thread-safe）。
#include "nc_ui_demo.h"

#include <stdio.h>

#include "esp_log.h"
#include "lvgl.h"
#include "nc_renderer.h"

static const char *TAG = "ui";

static lv_obj_t *s_fps;
static lv_obj_t *s_stats;
static lv_obj_t *s_scan;
static uint32_t  s_frames;
static uint32_t  s_last_ms;
static uint32_t  s_fps_val;

static void label_style(lv_obj_t *o, uint32_t color)
{
    lv_obj_set_style_text_color(o, lv_color_hex(color), 0);
}

static lv_obj_t *mk_label(lv_obj_t *parent, const char *text, uint32_t color, int32_t x,
                          int32_t y)
{
    lv_obj_t *o = lv_label_create(parent);
    lv_label_set_text(o, text);
    label_style(o, color);
    lv_obj_set_pos(o, x, y);
    return o;
}

void nc_ui_demo_build(void)
{
    lv_obj_t *scr = lv_screen_active();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0E1116), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_set_scrollable(scr, false);

    mk_label(scr, "CONTROL PANEL F", 0xF2F5FA, 12, 8);
    mk_label(scr, "M1  SPI/QSPI display + LVGL", 0x8AA0B8, 12, 30);

    // 三條色條：R／G／B 次序一錯就即刻睇得出
    static const lv_color_t bars[3] = {
        LV_COLOR_MAKE(0xE0, 0x30, 0x30),
        LV_COLOR_MAKE(0x30, 0xC0, 0x50),
        LV_COLOR_MAKE(0x30, 0x70, 0xE8),
    };
    static const char *names[3] = { "RED  F00", "GREEN 0F0", "BLUE 00F" };
    for (int i = 0; i < 3; i++) {
        lv_obj_t *b = lv_obj_create(scr);
        lv_obj_set_size(b, 92, 58);
        lv_obj_set_pos(b, 12 + i * 100, 56);
        lv_obj_set_style_bg_color(b, bars[i], 0);
        lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(b, 8, 0);
        lv_obj_set_style_border_width(b, 0, 0);
        lv_obj_set_scrollable(b, false);
        lv_obj_t *lb = lv_label_create(b);
        lv_label_set_text(lb, names[i]);
        lv_obj_set_style_text_color(lb, lv_color_hex(0xFFFFFF), 0);
        lv_obj_center(lb);
    }

    // 進度條：每 50 ms 掃一次（partial flush 嘅節奏）
    s_scan = lv_bar_create(scr);
    lv_obj_set_size(s_scan, 288, 12);
    lv_obj_set_pos(s_scan, 12, 128);
    lv_bar_set_range(s_scan, 0, 100);
    lv_bar_set_value(s_scan, 0, LV_ANIM_OFF);

    s_fps = mk_label(scr, "FPS --", 0x62E6A8, 12, 152);
    s_stats = mk_label(scr, "draw 0  px 0", 0x8AA0B8, 12, 176);
    mk_label(scr, "panel: --", 0x8AA0B8, 12, 200);

    lv_obj_t *pn = lv_label_create(scr);
    lv_label_set_text_fmt(pn, "panel %s %ux%u rot %u  MADCTL 0x%02X",
                          nc_renderer_panel_id(), (unsigned)nc_renderer_view_width(),
                          (unsigned)nc_renderer_view_height(), (unsigned)nc_renderer_rotation(),
                          (unsigned)nc_renderer_madctl());
    label_style(pn, 0x8AA0B8);
    lv_obj_set_pos(pn, 12, 200);

    s_last_ms = lv_tick_get();
    s_frames = 0;
}

void nc_ui_demo_tick(void)
{
    if (s_fps == NULL) {
        return;
    }
    s_frames++;
    const uint32_t now = lv_tick_get();
    const uint32_t dt = now - s_last_ms;
    if (dt >= 500) {
        s_fps_val = (s_frames * 1000u) / dt;
        s_frames = 0;
        s_last_ms = now;
        lv_label_set_text_fmt(s_fps, "FPS %u", (unsigned)s_fps_val);
        lv_label_set_text_fmt(s_stats, "draw %u  px %u",
                              (unsigned)nc_renderer_draws(), (unsigned)nc_renderer_pixels());
        static uint32_t last_scan;
        last_scan = (last_scan + 10) % 100;
        lv_bar_set_value(s_scan, (int32_t)last_scan, LV_ANIM_OFF);
        static uint32_t last_log;
        if (now - last_log >= 2000u) {
            last_log = now;
            ESP_LOGI(TAG, "fps %u  draws %u  px %u  flush_fail %u  MADCTL 0x%02X",
                     (unsigned)s_fps_val, (unsigned)nc_renderer_draws(),
                     (unsigned)nc_renderer_pixels(), (unsigned)nc_renderer_fail(),
                     (unsigned)nc_renderer_madctl());
        }
    }
}
