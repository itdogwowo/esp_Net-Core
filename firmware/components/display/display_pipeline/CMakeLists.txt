# display_pipeline：顯示緩衝管線（tile 環＋stage 鏈）＋ renderer 之上嘅緩衝層。
#
# 只依賴 heap／freertos／esp_timer；唔知 LVGL、唔知 panel descriptor、唔知總線。
# 環（nc_disp_q.c）同 stage（nc_disp_stage.c）係純 C，host test 編同一份。
idf_component_register(
    SRCS "src/nc_disp_q.c" "src/nc_disp_stage.c" "src/nc_disp_pipeline.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES esp_timer heap log
)
