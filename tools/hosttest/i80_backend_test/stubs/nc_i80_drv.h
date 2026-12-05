// host 測試用 nc_i80_drv stub：記錄 submit_cmd／tx_param，模擬 slot 完成。
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define NC_I80_DRV_SLOTS_MAX 3

typedef struct {
    const int *pins;
    const int *lane_pins;
    uint8_t    lanes;
    int        wr_pin;
    int        dc_pin;
    int        cs_pin;
    bool       cs_active_high;
    uint8_t    cmd_bits;
    uint8_t    dc_idle_level;
    uint8_t    dc_cmd_level;
    uint8_t    dc_dummy_level;
    uint8_t    dc_data_level;
    uint32_t   pclk_hz;
    uint32_t   slot_bytes;
    uint8_t    slots;
    uint8_t    bus_width;
} nc_i80_drv_cfg_t;

esp_err_t nc_i80_drv_install(const nc_i80_drv_cfg_t *cfg);
void      nc_i80_drv_uninstall(void);
uint32_t  nc_i80_drv_slot_bytes(void);
uint8_t  *nc_i80_drv_slot_buf(int slot);
bool      nc_i80_drv_submit_cmd(int slot, int lcd_cmd, size_t bytes);
bool      nc_i80_drv_tx_param(int lcd_cmd, const void *params, size_t n);
bool      nc_i80_drv_slot_done(int slot);
