cmake_minimum_required(VERSION 3.16)
project(lv_web_sim C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# SDL2 用 emscripten port：LVGL 自己的 SDL driver（lvgl target）都要見到
# SDL2/SDL.h，所以要 project-wide（唔可以只喺 index target）。
add_compile_options("-sUSE_SDL=2")

# lv_conf.h sits next to lvgl/ (LVGL CMake looks for it in the project root).
add_subdirectory(lvgl)

file(GLOB MY_SOURCES "${PROJECT_SOURCE_DIR}/*.c")
add_executable(index ${MY_SOURCES})
set(CMAKE_EXECUTABLE_SUFFIX ".html")
# 版本化檔名（同舊 build 一樣）：index_20261209e.html/.js/.wasm/.data，避瀏覽器 cache。
set_target_properties(index PROPERTIES OUTPUT_NAME "index_20261209e")

target_compile_options(index PRIVATE "-sUSE_SDL=2")
target_link_libraries(index lvgl SDL2)

# 真 LVGL 模擬器：無 SINGLE_FILE（js/wasm/data 分開，方便版本化），
# preload 字型＋韌體內建頁；頁面在執行期由 WebMaster 寫入 MEMFS。
target_link_options(index PRIVATE
  "-sUSE_SDL=2"
  "-sALLOW_MEMORY_GROWTH=1"
  "-sINITIAL_MEMORY=33554432"
  "-sSTACK_SIZE=1048576"
  "-sEXPORTED_FUNCTIONS=['_main','_sim_load_page','_sim_rotary','_sim_confirm','_sim_back','_sim_debug','_sim_frame_info','_sim_font_info']"
  "-sEXPORTED_RUNTIME_METHODS=['ccall','cwrap','UTF8ToString','FS_createDataFile','FS_createPath','FS_unlink']"
  "--preload-file=${PROJECT_SOURCE_DIR}/data@/data"
  "--shell-file=${PROJECT_SOURCE_DIR}/shell.html"
)
