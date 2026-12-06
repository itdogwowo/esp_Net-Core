idf_component_register(
    SRCS "nc_hw_action.c" "src/nc_hw_ctl.c"
    INCLUDE_DIRS "include"
    REQUIRES nc4 hw log
    PRIV_REQUIRES drv_enc drv_pwm hw_gpio
    # 指令表由 NC_ACTION_TABLE_DEF 的 constructor 自己登記；冇 main 引用 → 要 WHOLE_ARCHIVE。
    WHOLE_ARCHIVE
)
