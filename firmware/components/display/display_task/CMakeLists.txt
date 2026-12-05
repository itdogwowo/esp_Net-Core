# display_task：顯示輸出（drv_tft ＋ LVGL）＋顯示任務。
#
# 只有 NC_DISPLAY=ON 的建置才會被加入 EXTRA_COMPONENT_DIRS（見 firmware/CMakeLists.txt）；
# LVGL 依賴寫在本 component 的 idf_component.yml → 其他 project 完全唔 fetch／唔編。
# 鐵律 11：LVGL 係 production 依賴（不是 test）；UI 測試頁住同一 component，M2 搬去 ui/。
idf_component_register(
    SRCS "nc_display_task.c" "nc_ui_demo.c"
    INCLUDE_DIRS "include"
    REQUIRES task hw config log
    PRIV_REQUIRES drv_tft esp_timer lvgl__lvgl
    # 任務用 constructor 自我登記（NC_TASK_AUTO_REG）；唔用 WHOLE_ARCHIVE 會被
    # linker 當冇人引用而丟掉 —— 開機就冇 display 任務（而且 size 一樣，好易漏）。
    WHOLE_ARCHIVE
)
