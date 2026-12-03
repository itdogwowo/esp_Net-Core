# drv_spi：SPI 主機（MOSI／SCLK／CS、時鐘、mode、DMA 槽）。
#
# 只管 SPI 硬體；像素格式、顏色次序、環、燈抑或面板都在上層。
# 2026-12-03 由 drv_spi_led 改名（同 drv_i80 一樣：driver 通用，應用決定用途）。
idf_component_register(
    SRCS "nc_spi_drv.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES esp_driver_spi heap log
)
