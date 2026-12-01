# 定時排程（schedule）：/schedule.json → 虛擬線 sched
#
# 現時只有格式層（nc_sched_fmt.c，純 C、host test 可直接編）。
# 裝置側（讀檔／快取／task）會喺同一個 component 加檔，唔使改 main 的 CMake。
idf_component_register(SRCS "nc_sched_fmt.c"
                       INCLUDE_DIRS "include")
