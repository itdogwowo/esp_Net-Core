# pixel 域（0x31xx）指令：對齊 mp_Net-Core slave/schema/pixel.json。
#
# 0x3101/0x3102/0x3107/0x3108（模式目錄查詢／remote feed）永遠編入：
#   冇 pixel 嘅控制面板都要答得到（目錄住 sys/mode）。
# 0x3103/0x3105/0x3106（mode manager；0x3104 係回覆）只有 render_task 有 build
#   才編入。top-level CMake 按 project tasks.json 設 ENV{NC_RENDER_TASK_BUILT}；
#   component_get_requirements 的另一個 context 睇唔到普通 CMake 變數，所以用 env。
#   有 render_task 但 CONFIG_NETCORE_CONTENT=n（例如只做 TFT 的板）時，
#   原始碼的 #if CONFIG_NETCORE_CONTENT 會再關掉 content handler。
set(_nc_px_srcs "nc_pixel_action.c")
set(_nc_px_reqs nc4 mode config log)
set(_nc_px_defs "")
if("$ENV{NC_RENDER_TASK_BUILT}" STREQUAL "1")
    list(APPEND _nc_px_reqs render_task)
    list(APPEND _nc_px_defs NC_PIXEL_ACTION_CONTENT=1)
endif()

idf_component_register(
    SRCS ${_nc_px_srcs}
    INCLUDE_DIRS "include"
    REQUIRES ${_nc_px_reqs}
    # 指令表靠 NC_ACTION_TABLE_DEF 的 constructor 自己登記；冇 main 引用 →
    # 唔加 WHOLE_ARCHIVE 就會成個 object 被 linker 丟掉。
    WHOLE_ARCHIVE
)

if(NOT CMAKE_SCRIPT_MODE_FILE AND _nc_px_defs)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE ${_nc_px_defs})
endif()
