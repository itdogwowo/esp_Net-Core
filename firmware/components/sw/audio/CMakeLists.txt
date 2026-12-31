# sw/audio：mode JSON audio.tracks 播放 runtime 的純 C 核心（2026-12-31）。
#
# WAV header reader＋4 軌 s16 定點混音＋soft limiter＋mode session（start／stop／
# pump／status／steps）。唔識 FreeRTOS／I2S：輸出經 nc_audio_sink_t callbacks，
# firmware 由 tasks/audio_task 註冊 I2S／null sink；host test 註冊 mock sink。
#
# 同時被 firmware 同 host test（tools/hosttest/audio_test）直接編譯；host 只讀
# 本目錄 .c＋include，唔使 IDF。
idf_component_register(
    SRCS "nc_wav.c" "nc_audio_engine.c" "nc_audio_mode.c"
    INCLUDE_DIRS "include"
    REQUIRES pixel
)
