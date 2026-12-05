# drv_spi：通用 SPI／QSPI 匯流排（1/2/4/8 線自動）＋ device（CS／DC／時鐘）＋ DMA 槽。
#
# 分兩層：
#   · nc_spi_bus.c  通用 bus + device：cmd／frame 多相位、線寬自動切換。
#                   唔知 LCD／燈／像素（那些是 display_renderer／render 的事）。
#   · nc_spi_drv.c  舊「同步送位元流」介面的相容層（LED 後端用）。
idf_component_register(
    SRCS "nc_spi_bus.c" "nc_spi_drv.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES esp_driver_spi esp_driver_gpio heap log
)
