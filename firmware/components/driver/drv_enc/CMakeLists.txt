# drv_enc：旋轉編碼器（A/B 正交 ISR 解碼）＋ confirm／back 按鈕。
# 只管 GPIO；UI 事件映射留 display_task。
idf_component_register(
    SRCS "nc_enc_drv.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES esp_driver_gpio esp_timer log
)
