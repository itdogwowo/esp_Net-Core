// nc_tft_drv.c — 顯示面板驅動：profile 初始化＋視窗＋送像素。
//
// 分層：drv_spi（nc_spi_bus）只管匯流排；這一層管「面板協議」；
// ui_port 管 LVGL。腳位 claim／保留腳判斷屬組裝層（display task），driver 唔 include nc_hw。
#include "nc_tft_drv.h"

#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nc_spi_bus.h"
#include "nc_tft_panel.h"

static const char *TAG = "drv_tft";

typedef struct {
    bool                 ready;
    bool                 inited;
    nc_tft_drv_cfg_t     cfg;
    nc_spi_bus_t        *bus;
    nc_spi_dev_t        *dev;
    const nc_tft_profile_t *profile;
    uint8_t              madctl;
    uint16_t             raw_w;
    uint16_t             raw_h;
    uint16_t             view_w;
    uint16_t             view_h;
    uint32_t             draws;
    uint32_t             pixels;
    uint32_t             fail;
    char                 last_err[64];
    char                 profile_name[16];
} tft_state_t;

static tft_state_t s_tft;

static void set_err(const char *msg)
{
    snprintf(s_tft.last_err, sizeof(s_tft.last_err), "%s", msg ? msg : "");
}

static esp_err_t send_cmd(uint8_t cmd, const uint8_t *data, size_t len)
{
    if (!s_tft.ready || s_tft.dev == NULL) {
        set_err("driver 未就緒");
        return ESP_ERR_INVALID_STATE;
    }
    const esp_err_t e = nc_spi_dev_cmd(s_tft.dev, cmd, data, len);
    if (e != ESP_OK) {
        set_err(esp_err_to_name(e));
    }
    return e;
}

static void delay_ms(uint32_t ms)
{
    if (ms > 0) {
        vTaskDelay(pdMS_TO_TICKS(ms));
    }
}

static void gpio_init_out(int pin, int level)
{
    if (pin < 0) {
        return;
    }
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << pin,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    (void)gpio_config(&io);
    gpio_set_level((gpio_num_t)pin, level ? 1 : 0);
}

static uint8_t calc_madctl(void)
{
    const nc_tft_drv_cfg_t *c = &s_tft.cfg;
    if (c->madctl_override != 0) {
        return c->madctl_override;
    }
    const int rotation = c->rotation;
    uint8_t rot = 0;
    switch (rotation) {
    case 90:  rot = 1; break;
    case 180: rot = 2; break;
    case 270: rot = 3; break;
    default:  rot = 0; break;
    }
    uint8_t m = s_tft.profile->madctl_rot[rot];
    if (c->color_order == NC_TFT_COLOR_BGR) {
        m |= s_tft.profile->bgr_bit;
    }
    return m;
}

static void update_view(void)
{
    const int rot = s_tft.cfg.rotation;
    const bool swap = (rot == 90 || rot == 270);
    s_tft.view_w = swap ? s_tft.raw_h : s_tft.raw_w;
    s_tft.view_h = swap ? s_tft.raw_w : s_tft.raw_h;
}

// ───────────────────────── 對外 ─────────────────────────

esp_err_t nc_tft_drv_install(const nc_tft_drv_cfg_t *cfg)
{
    if (cfg == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_tft.ready) {
        return ESP_ERR_INVALID_STATE;
    }
    memset(&s_tft, 0, sizeof(s_tft));

    const nc_tft_profile_t *profile = nc_tft_profile_find(cfg->profile);
    if (profile == NULL) {
        ESP_LOGE(TAG, "未知 panel profile %s", cfg->profile ? cfg->profile : "(null)");
        return ESP_ERR_NOT_SUPPORTED;
    }
    const int rotation = cfg->rotation;
    if (rotation != 0 && rotation != 90 && rotation != 180 && rotation != 270) {
        ESP_LOGE(TAG, "rotation=%u 唔支援（0/90/180/270）", (unsigned)cfg->rotation);
        return ESP_ERR_INVALID_ARG;
    }
    if (cfg->width == 0 || cfg->height == 0) {
        ESP_LOGE(TAG, "width／height 未填");
        return ESP_ERR_INVALID_ARG;
    }

    nc_spi_bus_t *bus = NULL;
    esp_err_t e = nc_spi_bus_install(&cfg->spi, &bus);
    if (e != ESP_OK) {
        set_err(esp_err_to_name(e));
        return e;
    }
    nc_spi_dev_cfg_t dcfg;
    memset(&dcfg, 0, sizeof(dcfg));
    dcfg.cs = cfg->cs;
    dcfg.dc = cfg->dc;
    dcfg.clock_hz = cfg->spi.clock_hz;
    dcfg.mode = cfg->spi.mode;
    dcfg.queue_depth = 2;
    nc_spi_dev_t *dev = NULL;
    e = nc_spi_dev_add(bus, &dcfg, &dev);
    if (e != ESP_OK) {
        nc_spi_bus_uninstall(bus);
        set_err(esp_err_to_name(e));
        return e;
    }

    s_tft.cfg = *cfg;
    s_tft.bus = bus;
    s_tft.dev = dev;
    s_tft.profile = profile;
    s_tft.raw_w = cfg->width;
    s_tft.raw_h = cfg->height;
    s_tft.madctl = calc_madctl();
    update_view();
    snprintf(s_tft.profile_name, sizeof(s_tft.profile_name), "%s", profile->name);

    if (cfg->rst >= 0) {
        gpio_init_out(cfg->rst, 1);
    }
    if (cfg->bl >= 0) {
        gpio_init_out(cfg->bl, 0);
    }

    s_tft.ready = true;
    ESP_LOGI(TAG, "面板 %s %ux%u、rotation %u、UI %ux%u、MADCTL 0x%02X、%s",
             profile->name, (unsigned)s_tft.raw_w, (unsigned)s_tft.raw_h,
             (unsigned)cfg->rotation, (unsigned)s_tft.view_w, (unsigned)s_tft.view_h,
             s_tft.madctl, nc_spi_dev_qspi(dev) ? "QSPI" : "SPI+DC");
    return ESP_OK;
}

void nc_tft_drv_uninstall(void)
{
    if (!s_tft.ready) {
        return;
    }
    if (s_tft.dev != NULL) {
        nc_spi_dev_remove(s_tft.dev);
        s_tft.dev = NULL;
    }
    if (s_tft.bus != NULL) {
        nc_spi_bus_uninstall(s_tft.bus);
        s_tft.bus = NULL;
    }
    memset(&s_tft, 0, sizeof(s_tft));
}

bool nc_tft_drv_ready(void)
{
    return s_tft.ready;
}

esp_err_t nc_tft_backlight(bool on)
{
    if (!s_tft.ready) {
        return ESP_ERR_INVALID_STATE;
    }
    if (s_tft.cfg.bl < 0) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    gpio_set_level((gpio_num_t)s_tft.cfg.bl, on ? 1 : 0);
    ESP_LOGI(TAG, "背光 %s（GPIO %d）", on ? "ON" : "OFF", s_tft.cfg.bl);
    return ESP_OK;
}

esp_err_t nc_tft_init(void)
{
    if (!s_tft.ready) {
        return ESP_ERR_INVALID_STATE;
    }
    const nc_tft_drv_cfg_t *c = &s_tft.cfg;
    const nc_tft_profile_t *p = s_tft.profile;

    // 舊專案教訓：先開背光／電源，面板才收得到 init 命令（RM67162 類）。
    (void)nc_tft_backlight(true);

    if (c->rst >= 0) {
        gpio_set_level((gpio_num_t)c->rst, 1);
        delay_ms(10);
        gpio_set_level((gpio_num_t)c->rst, 0);
        delay_ms(50);
        gpio_set_level((gpio_num_t)c->rst, 1);
        delay_ms(50);
    }
    delay_ms(100);

    esp_err_t e = send_cmd(0x11, NULL, 0);   // SLPOUT
    delay_ms(120);
    if (e != ESP_OK) {
        return e;
    }
    uint8_t mad = s_tft.madctl;
    e = send_cmd(0x36, &mad, 1);             // MADCTL（只送一次）
    if (e != ESP_OK) {
        return e;
    }
    uint8_t colmod = p->colmod_565;
    e = send_cmd(0x3A, &colmod, 1);          // COLMOD
    if (e != ESP_OK) {
        return e;
    }

    // variant 逐級疊加（0 = 唔加）
    uint8_t variant = c->init_variant;
    if (variant > 3) {
        variant = 3;
    }
    for (uint8_t v = 1; v <= variant; v++) {
        const nc_tft_cmd_t *tbl = p->variant[v];
        const size_t n = p->n_variant[v];
        for (size_t i = 0; tbl != NULL && i < n; i++) {
            e = send_cmd(tbl[i].cmd, tbl[i].len ? tbl[i].data : NULL, tbl[i].len);
            if (e != ESP_OK) {
                return e;
            }
            delay_ms(tbl[i].delay_ms);
        }
    }

    e = send_cmd(c->invert ? 0x21 : 0x20, NULL, 0);  // inversion on/off
    if (e != ESP_OK) {
        return e;
    }
    e = send_cmd(0x29, NULL, 0);                      // DISPON
    delay_ms(50);
    if (e != ESP_OK) {
        return e;
    }
    e = nc_tft_set_window(0, 0, s_tft.view_w - 1, s_tft.view_h - 1);
    if (e != ESP_OK) {
        return e;
    }
    s_tft.inited = true;
    ESP_LOGI(TAG, "init 完成：variant %u、invert %u、UI %ux%u",
             (unsigned)variant, (unsigned)c->invert,
             (unsigned)s_tft.view_w, (unsigned)s_tft.view_h);
    return ESP_OK;
}

esp_err_t nc_tft_set_window(int x0, int y0, int x1, int y1)
{
    if (!s_tft.ready) {
        return ESP_ERR_INVALID_STATE;
    }
    if (x0 < 0 || y0 < 0 || x1 < x0 || y1 < y0) {
        return ESP_ERR_INVALID_ARG;
    }
    const uint8_t caset[4] = {
        (uint8_t)(x0 >> 8), (uint8_t)(x0 & 0xFF),
        (uint8_t)(x1 >> 8), (uint8_t)(x1 & 0xFF),
    };
    const uint8_t paset[4] = {
        (uint8_t)(y0 >> 8), (uint8_t)(y0 & 0xFF),
        (uint8_t)(y1 >> 8), (uint8_t)(y1 & 0xFF),
    };
    esp_err_t e = send_cmd(0x2A, caset, sizeof(caset));
    if (e != ESP_OK) {
        return e;
    }
    return send_cmd(0x2B, paset, sizeof(paset));
}

esp_err_t nc_tft_write_pixels(const void *rgb565_be, size_t bytes)
{
    if (!s_tft.ready || (rgb565_be == NULL && bytes > 0)) {
        return ESP_ERR_INVALID_STATE;
    }
    const esp_err_t e = nc_spi_dev_frame(s_tft.dev, 0x2C, rgb565_be, bytes);
    if (e != ESP_OK) {
        s_tft.fail++;
        set_err(esp_err_to_name(e));
        return e;
    }
    s_tft.draws++;
    s_tft.pixels += (uint32_t)(bytes / 2);
    return ESP_OK;
}

esp_err_t nc_tft_draw_bitmap(int x, int y, int w, int h, const void *rgb565_be)
{
    if (!s_tft.ready || w <= 0 || h <= 0) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t e = nc_tft_set_window(x, y, x + w - 1, y + h - 1);
    if (e != ESP_OK) {
        return e;
    }
    return nc_tft_write_pixels(rgb565_be, (size_t)w * (size_t)h * 2u);
}

esp_err_t nc_tft_set_madctl(uint8_t madctl)
{
    if (!s_tft.ready) {
        return ESP_ERR_INVALID_STATE;
    }
    const esp_err_t e = send_cmd(0x36, &madctl, 1);
    if (e == ESP_OK) {
        s_tft.madctl = madctl;
    }
    return e;
}

uint16_t nc_tft_raw_width(void)  { return s_tft.raw_w; }
uint16_t nc_tft_raw_height(void) { return s_tft.raw_h; }
uint16_t nc_tft_view_width(void) { return s_tft.view_w; }
uint16_t nc_tft_view_height(void){ return s_tft.view_h; }
uint8_t  nc_tft_rotation(void)   { return s_tft.cfg.rotation; }
uint8_t  nc_tft_madctl(void)     { return s_tft.madctl; }
const char *nc_tft_profile_name(void) { return s_tft.profile_name; }
int      nc_tft_bus_index(void)  { return -1; }   // 舊欄位：改用 nc_tft_drv_ready() 判斷
bool     nc_tft_qspi(void)       { return s_tft.dev != NULL && nc_spi_dev_qspi(s_tft.dev); }
uint32_t nc_tft_draws(void)      { return s_tft.draws; }
uint32_t nc_tft_pixels(void)     { return s_tft.pixels; }
uint32_t nc_tft_fail(void)       { return s_tft.fail; }
const char *nc_tft_last_err(void){ return s_tft.last_err; }
