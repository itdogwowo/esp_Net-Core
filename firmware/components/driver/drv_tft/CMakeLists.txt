# drv_tft：顯示面板驅動（panel-agnostic）。
#
# 分層：drv_spi（匯流排）← drv_tft（面板協議＋profile）← ui_port（LVGL）。
# profile 表（ST7789…）係純資料；換面板唔使改驅動邏輯。
idf_component_register(
    SRCS "nc_tft_drv.c" "nc_tft_panel.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "."
    # 公開標頭 nc_tft_drv.h 用 nc_spi_bus_cfg_t → drv_spi 一定要 public（REQUIRES）
    REQUIRES drv_spi
    PRIV_REQUIRES esp_driver_gpio log
)
