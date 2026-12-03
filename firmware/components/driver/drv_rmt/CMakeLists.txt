# drv_rmt：RMT TX（一條 channel、DMA／記憶體、bytes／copy encoder、完成回呼）。
#
# 只管硬體：tick 解析度、槽、encoder、送完。波形（bit0／bit1）由應用提供，
# driver 唔知 WS2812／IR／DShot 的分別。
#
# IDF v6.1.1 用新 API（rmt_new_tx_channel + rmt_transmit + on_trans_done），
# 唔再係舊版的 rmt_config_t／rmt_item32_t。
idf_component_register(
    SRCS "nc_rmt_drv.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_driver_rmt
    PRIV_REQUIRES esp_driver_gpio esp_hw_support freertos heap log
)
