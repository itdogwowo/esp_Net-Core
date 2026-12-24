# jpeg_bench：esp_new_jpeg 解碼速度量測（只喺 --tests 映像編入）。
idf_component_register(
    SRCS "nc_jpeg_bench.c"
    INCLUDE_DIRS "include"
    REQUIRES nc4 task tft player player_task esp_timer fatfs espressif__esp_new_jpeg espressif__esp_jpeg espressif__libjpeg-turbo
    WHOLE_ARCHIVE
)
