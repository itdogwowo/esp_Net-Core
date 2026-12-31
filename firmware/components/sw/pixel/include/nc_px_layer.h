// nc_px_layer.h — DATA 平面的第二、三、四層：mapping／mode／播放清單。
//
// 四層（權威：docs/02_guides/08_pixel_subsystem.md）：
//   effect   `pixel/effects/effects.json`     波形 program（nc_px_asset_t）
//   mapping  `pixel/map/*.json`               群組排列：group.sel[] = 每種硬體選邊啲燈
//   mode     `pixel/modes/*.json`             委派：group × effect × write × range
//   show     `pixel/registry.json`            播放清單：list[] ＋ auto_play
//
// 這一支只做「JSON → struct」：唔碰檔案系統、唔碰硬件、熱路徑唔再 parse。
// 解析失敗／未知欄位 → 回錯誤或跳過該項；呼叫端負責 log（同 asset 層一致）。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "nc_px_name_dict.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NC_PX_LAYER_NAME_MAX 24
#define NC_PX_SLICE_MAX      16
// 容量唔再用固定常數：group／sel 由 `nc_px_map_count()` 數出嚟、由呼叫端配 pool。
// 下面兩個只係「壞檔／惡意 JSON」的健全性上限（唔係正常路徑的截斷）；
// 正常超過只會令 pool 配置失敗（ESP_ERR_NO_MEM），唔會靜默丟資料。
#define NC_PX_GROUP_MAX     65535u
#define NC_PX_GROUP_SEL_MAX 4194304u
#define NC_PX_LEGACY_JOB_MAX  8   // 只係舊 show／bench 固定 array；production 動態，唔係限制

// ── 靜態媒體 track（2026-12-31）──────────────────────────────────
// mode JSON 的 pixel／video／audio 各自有 `tracks[]`；三路共用同一種 track 形狀，
// 由父層 key 分派，所以 track 本身唔帶 type。
// 單位：start_frame 係「該媒體自己嘅格」（pixel .bin frame／video frame／
// audio sample frame）；delay_frames、frames、mode.maxF 係 mode 格數。
#define NC_PX_TRACK_PATH_MAX   128   // 含 NUL；127 字元上限
#define NC_PX_PIXEL_TRACK_MAX  1
#define NC_PX_VIDEO_TRACK_MAX  1
#define NC_PX_AUDIO_TRACK_MAX  4
// pixel.tracks 的 .bin：raw RGBW、每 pixel 4 B、無 header；每幀 = 裝置 px × 4 B。
#define NC_PX_PIXEL_TRACK_BPP  4u

typedef struct {
    char     file[NC_PX_TRACK_PATH_MAX];
    uint32_t start_frame;    // 檔內起始格（0-based seek）；0 = 由頭開始
    uint32_t delay_frames;   // mode 時間軸延遲（格）；0 = 即時
    uint32_t frames;         // 開始後最多播幾格；0 = 跟媒體自然長度
} nc_px_media_track_t;

typedef struct {
    nc_px_media_track_t base;   // file／start_frame／delay_frames／frames
    uint8_t             volume; // 0..100
} nc_px_audio_track_t;

// ── 硬體型別（registry 的 key；同 pixel_task.py 的 TYPE_MAP 一致）──
typedef enum {
    NC_PX_HW_NONE = 0,
    NC_PX_HW_WS2812,
    NC_PX_HW_APA102,
    NC_PX_HW_PCA9685,
    NC_PX_HW_PWM,
    NC_PX_HW_UARTMOTOR1,
    NC_PX_HW_COUNT,
} nc_px_hw_t;

// ── mapping（群組排列）──
// 一個 group = **有序的段列表**（sel）；段依書寫次序拼接 = 像素次序，
// 可以交叉型別、反序（"15:10:-1"）、隔顆（"::2"）、單顆（"7"）、重疊。
// 群組數／段數**由檔案決定**（`nc_px_map_count()`），唔再係固定陣列。
typedef struct {
    uint8_t hw;                              // nc_px_hw_t；NONE = 未認識（呼叫端跳過）
    char    slice[NC_PX_SLICE_MAX];          // ":" / "0:16" / "::2" / "15:10:-1"（Python slice 語義）
} nc_px_group_sel_t;

typedef struct {
    uint16_t id;                             // 500 組以上要用 16-bit（舊 8-bit 會撞）
    uint32_t name_id;                        // name dictionary id
    const char *name;                        // 顯示用
    const nc_px_group_sel_t *sel;            // 指入呼叫端的 pool（生命週期由呼叫端管）
    uint32_t nsel;
} nc_px_group_t;

typedef struct {
    uint16_t id;                             // 0..65535（舊 uint8 只到 255）
    uint32_t name_id;                        // name dictionary id
    const char *name;                        // 顯示用
    const nc_px_group_t *group;              // 指入呼叫端的 pool
    uint32_t ngroups;
    uint32_t hash;                           // 檔案內容 hash（快取 key 用）
} nc_px_map_t;

// 解析用 bump pool：呼叫端一次過配（大小 = 所有 map 檔 count 的總和），
// 解析時只向前推，唔 malloc、唔碎片；`nc_px_layer_clear()` 會 reset。
typedef struct {
    nc_px_group_t     *group;
    uint32_t           cap_group;
    uint32_t           used_group;
    nc_px_group_sel_t *sel;
    uint32_t           cap_sel;
    uint32_t           used_sel;
} nc_px_map_pool_t;

// ── mode（委派）──
// write 名同 pixel_layout 的 _SCATTER 一致：r/g/b/w/ww/rgb/rgbw/wwww
typedef enum {
    NC_PX_WRITE_R = 0,
    NC_PX_WRITE_G,
    NC_PX_WRITE_B,
    NC_PX_WRITE_W,
    NC_PX_WRITE_WW,
    NC_PX_WRITE_RGB,
    NC_PX_WRITE_RGBW,
    NC_PX_WRITE_WWWW,
    NC_PX_WRITE_COUNT,
} nc_px_write_t;

typedef struct {
    uint32_t group_id;                       // name dictionary id（已解析 group 名）
    uint32_t effect_id;                      // name dictionary id
    const char *group;                       // 顯示／舊測試用
    const char *effect;                      // 顯示／舊測試用
    uint32_t map_id;                         // 引用帶 map prefix 時記住；BAD = 跟 mode
    uint8_t write;                           // nc_px_write_t
    bool    has_range;
    int16_t start;                           // range 省略 = 0（整組）
    int16_t stop;                            // 0 = 到最尾（Python 的 "："）
    int16_t step;                            // 0 = 1
} nc_px_mode_entry_t;

typedef struct {
    uint16_t           id;                   // 0..65535（舊 uint8 只到 255）
    uint32_t           name_id;
    const char        *name;                 // 顯示用
    uint32_t           mapping_id;           // mode 預設 mapping（BAD = 空）
    const char        *mapping;              // 顯示用
    uint32_t           map_id;               // 已解析 map；BAD = 未指定
    int16_t            play_loop;            // 總出現次數：-1=每循環都播（預設）、0=唔播、N=最多 N 次
    int16_t            play_count;           // 同一次出現連播幾次：-1=無限、>=1（預設 1）
    uint16_t           play_interval;        // 每隔幾個循環播一次：0=每循環（預設）
    uint16_t           maxF;                 // 每次播放最多幾多幀；0 = 唔限
    // 效果參數（2026-12-03）：mode JSON 頂層 "params": { "<效果>": { "<key>": <num> } }
    // 標準 key：pixel_n／speed／reverse／step／spacing／offset（最多 6 條）。
    uint8_t            nparam;
    struct {
        uint32_t effect_id;                  // 效果名（name dictionary id）
        uint32_t key_id;                     // key 名
        uint32_t value;
    } param[6];
    // 白混合（production Show 用）：0..100；JSON `"white"` 或 `"white_mix"`。
    // 缺欄位 = 0（舊 JSON 完全相容）。逐幀對四個通道做
    //   out = (out*(100-w) + 255*w) / 100
    // 即 w=80 → 「80% 白 ＋ 20% 效果」。由 pair 任務套用（effect 只算值），唔關渲染器事。
    uint8_t            white;
    uint32_t           nentry;
    const nc_px_mode_entry_t *entry;   // 指入呼叫端 pool（mode 條目數由檔案決定）
    // 靜態媒體輸出（2026-12-31 新格式）。pixel_tracks 同 map 都係 LED 來源，
    // 兩者不可同時出現；video／audio 可以同 map 並存。
    uint8_t            npixel_tracks;
    uint8_t            nvideo_tracks;
    uint8_t            naudio_tracks;
    nc_px_media_track_t pixel_tracks[NC_PX_PIXEL_TRACK_MAX];
    nc_px_media_track_t video_tracks[NC_PX_VIDEO_TRACK_MAX];
    nc_px_audio_track_t audio_tracks[NC_PX_AUDIO_TRACK_MAX];
    uint8_t            audio_limit;    // 0..100；audio 混音軟限幅，預設 80
    uint32_t           hash;           // 檔案內容 hash（快取 key 用）
} nc_px_mode_t;

// ── show（播放清單）──
// 播放結束後行為（2026-12-08 用家可選）：手動選 mode 播完一圈之後——
//   LOOP＝無限循環同一隻（預設，同 mp `_apply_target` 語義）
//   NEXT＝跳去 registry list 入面佢之後嗰隻（按次序繼續 auto-play）
//   STOP＝停（熄燈，等新指令）
typedef enum {
    NC_PX_ON_END_LOOP = 0,
    NC_PX_ON_END_NEXT = 1,
    NC_PX_ON_END_STOP = 2,
} nc_px_on_end_t;

typedef struct {
    bool        auto_play;
    int8_t      on_end;                        // registry.json 的 on_end（-1＝未設→LOOP）
    uint16_t    hold_ms;                       // 圈尾凍結最後一格幾耐（registry 統一設定；0=即轉）
    uint32_t    nlist;
    uint32_t    cap;
    const char **list;                         // 顯示字串（舊測試／log）
    uint32_t    *list_ids;                     // name dictionary ids
} nc_px_show_t;

// ═══════════════════════ API ═══════════════════════
// 全部：回 ESP_OK = 至少解析到一個有效項；ESP_ERR_INVALID_ARG = JSON／schema 壞。
// map 兩步：先 `nc_px_map_count()` 數要幾多 group／sel，配好 pool，再 `nc_px_map_parse()`。
// pool 由呼叫端擁有；parse 只向前推，容量不足回 ESP_ERR_NO_MEM（唔會截斷）。
void      nc_px_map_pool_reset(nc_px_map_pool_t *pool);
void      nc_px_show_free(nc_px_show_t *show);
esp_err_t nc_px_map_count(const char *json, size_t len, uint32_t *ngroups, uint32_t *nsels);
esp_err_t nc_px_map_parse(const char *json, size_t len, nc_px_map_pool_t *pool,
                          nc_px_map_t *out);
// 上一次 mode 解析被丟棄的 entry 數／第一個被丟的名字（診斷用：唔可以靜默）
void nc_px_layer_set_drop_hook(void (*fn)(const char *mode, const char *effect));
uint32_t nc_px_mode_last_dropped(void);
const char *nc_px_mode_last_dropped_name(void);

esp_err_t nc_px_mode_count(const char *json, size_t len, uint32_t *nentry);
esp_err_t nc_px_mode_parse(const char *json, size_t len, nc_px_mode_entry_t *pool,
                           uint32_t cap, nc_px_mode_t *out);
// ring header 的 step 係 uint16_t（0 保留給 STEP_NONE）→ 一個 mode 最多 65535 步。
// 下面兩個 steps helper 會 clamp 到這個上限，避免 header step wrap；caller 只會
// 見到已 clamp 的 steps_total（paint apply 會明示 log 一次）。
#define NC_PX_MODE_STEPS_MAX 0xFFFFu
// 一個 mode 完整播一輪幾多**步**（視覺幀）：
//   · 各 entry 效果 program 波長的 `speed × total / gcd(step,total)` 取最大；
//   · 靜態 media tracks：每條 frames>0 貢獻 delay_frames + frames（mode 格），取最大；
//     frames==0 的 pixel track 由 apply 時用檔案長度計（見 nc_px_mode_steps_avail）；
//     frames==0 的 video／audio 自然長度未知 → 貢獻 0（除非 maxF 封頂）。
//   · 最後 mode 有 `maxF` 就封頂（mp 語義：自然長度較短就跟自然，否則跟 maxF）。
//   · 結果一律 clamp 到 NC_PX_MODE_STEPS_MAX。
// 0 = 未知（.nce 等無 program、亦冇 maxF、亦冇已知 media 長度）。時間 = 步數 × frame_interval_ms。
uint32_t nc_px_mode_steps(const nc_px_mode_t *mode);
// 同上，但 pixel track frames==0 時用 `pixel_avail_frames`（由 apply 時檔案的
// start_frame..EOF 得出）做自然長度；其他 track 規則不變。maxF 照樣封頂。
// pixel track 唔存在時 `pixel_avail_frames` 會被忽略。
uint32_t nc_px_mode_steps_avail(const nc_px_mode_t *mode, uint32_t pixel_avail_frames);

// ── pixel.tracks raw .bin 幾何／時間軸（host-testable；唔碰 FS）──
// file_bytes = 檔案總大細；px = 裝置像素數；start_frame = 檔內起點。
// 回 ESP_OK：*file_frames = 總幀數、*avail_frames = start_frame 起可用幀數（越界 = 0）。
// 回 ESP_ERR_INVALID_ARG：px==0、file_bytes==0、或大細唔係 (px × 4 B) 的整數倍。
esp_err_t nc_px_pixel_track_geometry(uint64_t file_bytes, uint32_t px, uint32_t start_frame,
                                     uint32_t *file_frames, uint32_t *avail_frames);
// pixel track 喺 mode 時間軸第 mode_frame 幀（0-based）應該讀 .bin 邊一幀。
// avail_frames = nc_px_pixel_track_geometry 的可用幀數。
// 回 false = 呢幀出黑：delay 未到／frames 已播完／start_frame+k 超出 EOF。
bool nc_px_pixel_track_frame_at(const nc_px_media_track_t *track, uint32_t avail_frames,
                                uint32_t mode_frame, uint32_t *file_frame);
esp_err_t nc_px_show_parse(const char *json, size_t len, nc_px_show_t *out);

// 名字 ↔ 代號（給 log／測試用）
const char *nc_px_hw_name(uint8_t hw);
bool        nc_px_hw_parse(const char *name, uint8_t *out);
const char *nc_px_write_name(uint8_t w);
bool        nc_px_write_parse(const char *name, uint8_t *out);

// Python slice 字串 → (start, stop, step)；`stop == 0` 代表「到最尾」、`step == 0` 代表 1。
bool nc_px_slice_parse(const char *s, int16_t *start, int16_t *stop, int16_t *step);

#ifdef __cplusplus
}
#endif
