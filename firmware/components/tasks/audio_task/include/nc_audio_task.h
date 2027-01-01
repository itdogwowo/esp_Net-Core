// nc_audio_task.h — audio_task（mode JSON audio.tracks 播放任務；2026-12-31）。
//
// 呢個 component 冇需要對外 call 嘅 API：task 用 NC_TASK_AUTO_REG 自己登記，
// player_task mode controller（nc_player_mode.c）只需要 nc_audio.h 嘅
// nc_audio_mode_start／stop／status。audio_task 只做 sink／pump。
// 真正 backend（I2S 或明示 null sink）喺 audio_loop 第一輪註冊；所以
// 「CONFIG_NETCORE_AUDIO=y 但 tasks.json 冇 audio_task／loop 未開」=
// backend 未註冊 → nc_audio_mode_start() 回 no_backend（唔會扮有聲）。
#pragma once

#define NC_AUDIO_TASK_NAME "audio_task"
