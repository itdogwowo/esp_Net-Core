# tft：純軟件面板層（舊項目 TFT class 家族）——panel descriptor 解讀＋
# init／rotation／window／draw＋總線 adapter（SpiBusAdapter／I80BusAdapter）
# ＋ display page ring／亮度偏好（TFT-only／player 唔使 LVGL 都用到）。
#
# 型號差異全部係資料（schema v2），runtime 只讀 FAT `/data/tft/<profile>.json`：
#   · 冇內嵌 driver pack、冇 panel_pack、冇 fallback——冇檔＝明示 panel 唔存在；
#   · repo 型號庫 `ports/TFT/` 只做來源（唔入 firmware）；出廠預置由 project
#     `data/tft/` 經 main 的 seed 機制寫去 FAT（見 firmware/main/CMakeLists.txt）；
#   · 型號 class 層已退場：加型號＝加 JSON 上傳 FAT，唔使改 C。
idf_component_register(
    SRCS "tft.c" "tft_cache.c" "tft_panel.c" "tft_ctrl_gpio.c" "tft_bus_spi.c" "tft_bus_i80.c"
         # stage 鏈（純 C、只食 buffer）由 render 的 display backend 執行；
         # 放喺 tft 係因為佢同 panel／frame 格式係同一層軟件（唔碰硬件）。
         "nc_disp_stage.c" "nc_disp_stage_chain.c"
         # display page ring（slot／queue／stats／external）＋亮度偏好：
         # 住 tft 層，TFT-only、player-without-LVGL 都唔使 link lvgl_task。
         "nc_display_out.c" "nc_display_settings.c"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "."
    # 公開標頭 nc_tft_bus_spi.h 用 nc_spi_bus_* → drv_spi 要 public（transitive include）
    REQUIRES drv_spi
    PRIV_REQUIRES espressif__cjson esp_driver_gpio esp_driver_ledc esp_timer drv_i80 log
                 cache config state freertos
)
