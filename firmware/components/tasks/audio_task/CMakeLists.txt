# audio_task：mode JSON audio.tracks 播放任務（FreeRTOS loop＋I2S／null sink）。
#
# 原始碼由 CONFIG_NETCORE_AUDIO（Kconfig 喺 sw/audio/Kconfig）開關：
#   · n → nc_audio_task.c 整段 #if 掉 → 空 object（唔登記 task、唔行 loop）；
#   · y → 編入 audio task；仲要 project tasks.json 有 audio_task entry
#         （level>=0、affinity 非 [0,0]）loop 先開；loop 開咗先註冊 backend。
# ⚠ 唔可以喺 component CMake 用 if(CONFIG_*) 條件化 REQUIRES：
#   第一次 configure 時 CONFIG_* 仲未生成（同 sys/store CMake 註解一樣理由）。
#   所以呢度無條件列 deps；CONFIG_NETCORE_AUDIO_I2S=n 時 I2S code 被 #if 走，
#   linker 唔會拉入未用嘅 I2S symbol。
# task 用 constructor 自己登記（NC_TASK_AUTO_REG）；冇 symbol 被 main 直接引用，
# 所以一定要 WHOLE_ARCHIVE，否則 linker 會丟走 constructor。
idf_component_register(
    SRCS "nc_audio_task.c"
    INCLUDE_DIRS "include"
    REQUIRES task audio
    PRIV_REQUIRES freertos esp_timer log esp_driver_gpio esp_driver_i2s
    WHOLE_ARCHIVE
)
