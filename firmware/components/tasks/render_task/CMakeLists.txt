# render_task（tasks 層）：公用輸出層 —— 推送／渲染（LED 現在、LCD 將來）。
#
# 2026-11-25：render 唔屬 pixel 系列（其他子系統都會用）。它擁有環／lane／後端／
# 節拍；pixel 的編碼由另一個 component（pixel_encode_task）經 nc_render_encode_* 呼叫，
# 中間只傳「格索引」隊列，唔 copy 像素。
# 硬體在 components/driver/drv_i80、drv_spi、drv_rmt；環／編碼在 components/sw/pixel。
# LCD 通道（P2b）：只有 TFT build（NC_TFT=ON）先加 tft 依賴（display backend、
# 頁 ring、亮度偏好都住 tft）；純 pixel／LED 的 project 完全唔會見到呢段（保持零依賴）。
# render 唔再 link lvgl_task：LVGL 只係其中一個 page producer。
#
# display backend（S2）：面板／stage 鏈／submit；NC_HAS_LCD 未開時 .c 內容為空。
idf_component_register(
    SRCS "nc_render_task.c" "nc_pixel_backend_mock.c" "nc_pixel_backend_direct.c"
         "nc_i80_out.c" "nc_pixel_backend_spi.c" "nc_pixel_backend_rmt.c" "nc_render_clock.c"
         "nc_display_backend.c" "nc_px_content.c" "nc_px_content_action.c" "nc_pixel_backend_pca.c"
         "nc_mode_media.c"
    INCLUDE_DIRS "include"
    REQUIRES task mem hw core log config pixel state mode nc4
    PRIV_REQUIRES freertos esp_timer esp_driver_gpio drv_i80 drv_spi drv_rmt nc_clock drv_pca9685 drv_i2c drv_ws2812 drv_apa102
    WHOLE_ARCHIVE
)

# 用 explicit include＋link：tft 只喺 NC_TFT 時加入 EXTRA_COMPONENT_DIRS，
# 動態 REQUIRES 喺 component discovery 階段攞唔到。
if(NC_TFT)
    target_include_directories(${COMPONENT_LIB} PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/../../sw/tft/include")
    target_link_libraries(${COMPONENT_LIB} PRIVATE idf::tft)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NC_HAS_LCD=1)
endif()
