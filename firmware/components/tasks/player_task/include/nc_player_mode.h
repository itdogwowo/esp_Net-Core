// nc_player_mode.h — player_task 的 mode JSON video／audio 播放控制（2027-01-02）。
//
// 控制權喺 player_task：佢自己訂閱 nc_mode_media_state（由 render_task 的 mode
// manager 發佈的唯讀意圖），決定幾時 start／stop video（nc_player_play_track）
// 同 audio（nc_audio_mode_start）。render_task／pixel 唔再直接叫 player／audio API。
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// 每個 player_mode_loop tick（10 ms）叫；讀 coherent media state snapshot。
void nc_player_mode_tick(void);

// player_task on_start／on_stop：收現有 video／audio session、清 local mirror。
void nc_player_mode_reset(void);

#ifdef __cplusplus
}
#endif
