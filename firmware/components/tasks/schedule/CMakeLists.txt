# 定時排程（schedule）：/data/schedule.json → 虛擬線 sched
#
# nc_sched_fmt.c —— NCSCHED 快取格式（純 C、host test sched_test 直接編）
# nc_sched_task.c —— 讀檔／cache 重建／1 ms task／push 落 sched bus
idf_component_register(SRCS "nc_sched_fmt.c" "nc_sched_task.c"
                       INCLUDE_DIRS "include"
                       REQUIRES nc4 task esp_timer log espressif__cjson
                       WHOLE_ARCHIVE)
