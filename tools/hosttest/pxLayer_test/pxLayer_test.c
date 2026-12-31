// pxLayer_test — DATA 平面第二～四層（map／modes／registry）解析的 host 測試。
//
// 用 mp_Net-Core 的真檔案做 golden（fixtures/ 係 slave/pixel 的原檔），
// 驗 struct 逐欄位；另外驗壞 JSON／未知 write／壞 range 的拒絕行為。
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nc_px_layer.h"
#include "nc_px_layer_scan.h"
#include "nc_px_asset.h"

static int g_fail;

// mode 條目現在由檔案決定數量：測試用一塊固定 pool（parse 會檢查 cap）。
static nc_px_mode_entry_t g_mode_pool[64];
#define MODE_PARSE(txt, len, out) \
    nc_px_mode_parse((txt), (len), g_mode_pool, \
                     (uint32_t)(sizeof(g_mode_pool) / sizeof(g_mode_pool[0])), (out))

static void check(bool cond, const char *name)
{
    printf("  %s %s\n", cond ? "PASS" : "FAIL", name);
    if (!cond) {
        g_fail++;
    }
}

static char *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        printf("  FAIL 開唔到 %s\n", path);
        g_fail++;
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = malloc((size_t)n + 1);
    if (buf == NULL) {
        fclose(f);
        return NULL;
    }
    const size_t got = fread(buf, 1, (size_t)n, f);
    fclose(f);
    buf[got] = '\0';
    *len = got;
    return buf;
}

static void test_map(void)
{
    printf("[1] mapping（matrix.json）\n");
    size_t n = 0;
    char *txt = read_file("tools/hosttest/pxLayer_test/fixtures/matrix.json", &n);
    if (txt == NULL) {
        return;
    }
    // 兩步解析：先數、再配 pool（group／sel 由檔案決定，唔再係固定陣列）
    uint32_t ng = 0;
    uint32_t ns = 0;
    check(nc_px_map_count(txt, n, &ng, &ns) == ESP_OK, "count 成功");
    check(ng == 2 && ns == 2, "count：2 組／2 段");
    nc_px_group_t *grp = calloc(ng, sizeof(*grp));
    nc_px_group_sel_t *sel = calloc(ns ? ns : 1, sizeof(*sel));
    nc_px_map_pool_t pool = {
        .group = grp, .cap_group = ng,
        .sel = sel, .cap_sel = ns ? ns : 1,
    };
    nc_px_map_t m;
    const esp_err_t e = nc_px_map_parse(txt, n, &pool, &m);
    free(txt);
    check(e == ESP_OK, "解析成功");
    check(m.id == 3, "id = 3");
    check(strcmp(m.name, "matrix") == 0, "name = matrix");
    check(m.ngroups == 2, "2 個群組");
    check(m.group[0].id == 1 && strcmp(m.group[0].name, "full") == 0, "group[0] = 1/full");
    check(m.group[0].nsel == 1 && m.group[0].sel[0].hw == NC_PX_HW_WS2812,
          "full.sel[0] = ws2812");
    check(strcmp(m.group[0].sel[0].slice, ":") == 0, "full.sel[0].slice = \":\"");
    check(m.group[1].id == 2 && strcmp(m.group[1].name, "motors") == 0,
          "group[1] = 2/motors");
    check(m.group[1].sel[0].hw == NC_PX_HW_UARTMOTOR1, "motors.sel[0] = uartMotor1");
    free(grp);
    free(sel);
}

static void test_mode_demo_eyes(void)
{
    printf("[2] mode（demo_eyes.json）\n");
    size_t n = 0;
    char *txt = read_file("tools/hosttest/pxLayer_test/fixtures/demo_eyes.json", &n);
    if (txt == NULL) {
        return;
    }
    nc_px_mode_t m;
    const esp_err_t e = MODE_PARSE(txt, n, &m);
    free(txt);
    check(e == ESP_OK, "解析成功");
    check(m.id == 1 && strcmp(nc_px_name_dict_global_str(m.name_id), "demo_eyes") == 0,
          "id/name");
    check(strcmp(nc_px_name_dict_global_str(m.mapping_id), "matrix") == 0,
          "mapping = matrix");
    check(m.play_loop == -1, "play_loop = -1（無限）");
    check(m.maxF == 500, "maxF = 500");
    check(m.nentry == 2, "2 個委派項");
    check(strcmp(nc_px_name_dict_global_str(m.entry[0].group_id), "full") == 0 &&
          strcmp(nc_px_name_dict_global_str(m.entry[0].effect_id), "eyes") == 0 &&
          m.entry[0].write == NC_PX_WRITE_RGB, "entry[0] = matrix.full/eyes/rgb");
    check(m.entry[0].has_range && m.entry[0].start == 0 && m.entry[0].stop == 16,
          "entry[0] range = 0:16");
    check(strcmp(nc_px_name_dict_global_str(m.entry[1].group_id), "full") == 0 &&
          strcmp(nc_px_name_dict_global_str(m.entry[1].effect_id), "wave") == 0 &&
          m.entry[1].write == NC_PX_WRITE_G, "entry[1] = matrix.full/wave/g");
    check(m.entry[1].has_range && m.entry[1].start == 16 && m.entry[1].stop == 32,
          "entry[1] range = 16:32");
}

static void test_mode_motor(void)
{
    printf("[3] mode（motor_sine.json）\n");
    size_t n = 0;
    char *txt = read_file("tools/hosttest/pxLayer_test/fixtures/motor_sine.json", &n);
    if (txt == NULL) {
        return;
    }
    nc_px_mode_t m;
    const esp_err_t e = MODE_PARSE(txt, n, &m);
    free(txt);
    check(e == ESP_OK, "解析成功");
    check(m.nentry == 1, "1 個委派項");
    check(strcmp(nc_px_name_dict_global_str(m.entry[0].group_id), "motors") == 0 &&
          strcmp(nc_px_name_dict_global_str(m.entry[0].effect_id), "uart_motor_sine") == 0 &&
          m.entry[0].write == NC_PX_WRITE_W, "matrix.motors/uart_motor_sine/w");
    check(!m.entry[0].has_range, "冇 range（整組）");
}

// 2026-12-31：mode JSON 的 pixel／video／audio.tracks（靜態媒體）
static void test_mode_tracks(void)
{
    printf("[3b] mode media tracks（pixel／video／audio）\n");
    size_t n = 0;
    char *txt = read_file("tools/hosttest/pxLayer_test/fixtures/mode_tracks.json", &n);
    if (txt == NULL) {
        return;
    }
    nc_px_mode_t m;
    const esp_err_t e = MODE_PARSE(txt, n, &m);
    free(txt);
    check(e == ESP_OK, "完整 tracks 解析成功");
    check(m.nentry == 0, "冇 map entry");
    check(m.npixel_tracks == 1 &&
          strcmp(m.pixel_tracks[0].file, "/sd/show.bin") == 0 &&
          m.pixel_tracks[0].start_frame == 0 &&
          m.pixel_tracks[0].delay_frames == 0 &&
          m.pixel_tracks[0].frames == 100,
          "pixel track");
    check(m.nvideo_tracks == 1 &&
          strcmp(m.video_tracks[0].file, "/sd/media/demo.avi") == 0 &&
          m.video_tracks[0].start_frame == 50 &&
          m.video_tracks[0].delay_frames == 30 &&
          m.video_tracks[0].frames == 300,
          "video track");
    check(m.naudio_tracks == 1 &&
          strcmp(m.audio_tracks[0].base.file,
                 "/sd/audio/demo_44100_16_2.wav") == 0 &&
          m.audio_tracks[0].base.start_frame == 0 &&
          m.audio_tracks[0].base.delay_frames == 30 &&
          m.audio_tracks[0].base.frames == 250 &&
          m.audio_tracks[0].volume == 80,
          "audio track");
    check(m.audio_limit == 80, "audio.limit");
    check(m.play_loop == 1 && m.play_count == 1 && m.play_interval == 0,
          "mode 播放參數");

    // 預設值：track 只有 file → start/delay/frames=0；audio volume=100、limit=80。
    const char *def =
        "{\"name\":\"t\",\"pixel\":{\"tracks\":[{\"file\":\"/sd/a.bin\"}]},"
        "\"video\":{\"tracks\":[{\"file\":\"/sd/media/v.avi\"}]},"
        "\"audio\":{\"tracks\":[{\"file\":\"a.wav\"}]}}";
    check(MODE_PARSE(def, strlen(def), &m) == ESP_OK, "預設值解析成功");
    check(m.pixel_tracks[0].start_frame == 0 &&
          m.pixel_tracks[0].delay_frames == 0 &&
          m.pixel_tracks[0].frames == 0, "pixel track 預設 0");
    check(m.audio_tracks[0].volume == 100 && m.audio_limit == 80,
          "audio 預設 volume=100、limit=80");

    // map 同 pixel.tracks 二選一；空 map 唔算衝突。
    const char *conflict =
        "{\"name\":\"x\",\"map\":[{\"group\":\"g\",\"effect\":\"e\",\"write\":\"w\"}],"
        "\"pixel\":{\"tracks\":[{\"file\":\"/sd/a.bin\"}]}}";
    check(MODE_PARSE(conflict, strlen(conflict), &m) == ESP_ERR_INVALID_ARG,
          "map 同 pixel.tracks 同時存在 → 拒絕");
    const char *empty_map =
        "{\"name\":\"x\",\"map\":[],"
        "\"pixel\":{\"tracks\":[{\"file\":\"/sd/a.bin\"}]}}";
    check(MODE_PARSE(empty_map, strlen(empty_map), &m) == ESP_OK,
          "空 map + pixel.tracks 合法");

    // 上限／壞資料：唔截斷，直接拒絕整份 mode。
    const char *two_pixel =
        "{\"name\":\"x\",\"pixel\":{\"tracks\":["
        "{\"file\":\"/sd/a.bin\"},{\"file\":\"/sd/b.bin\"}]}}";
    check(MODE_PARSE(two_pixel, strlen(two_pixel), &m) == ESP_ERR_INVALID_ARG,
          "pixel tracks 超過 1 條 → 拒絕");
    const char *five_audio =
        "{\"name\":\"x\",\"audio\":{\"tracks\":["
        "{\"file\":\"a.wav\"},{\"file\":\"b.wav\"},{\"file\":\"c.wav\"},"
        "{\"file\":\"d.wav\"},{\"file\":\"e.wav\"}]}}";
    check(MODE_PARSE(five_audio, strlen(five_audio), &m) == ESP_ERR_INVALID_ARG,
          "audio tracks 超過 4 條 → 拒絕");
    const char *bad_num =
        "{\"name\":\"x\",\"pixel\":{\"tracks\":["
        "{\"file\":\"/sd/a.bin\",\"start_frame\":-1}]}}";
    check(MODE_PARSE(bad_num, strlen(bad_num), &m) == ESP_ERR_INVALID_ARG,
          "負數格 → 拒絕");
    const char *bad_vol =
        "{\"name\":\"x\",\"audio\":{\"tracks\":["
        "{\"file\":\"a.wav\",\"volume\":101}],\"limit\":100}}";
    check(MODE_PARSE(bad_vol, strlen(bad_vol), &m) == ESP_ERR_INVALID_ARG,
          "volume > 100 → 拒絕");
    const char *bad_limit =
        "{\"name\":\"x\",\"audio\":{\"tracks\":[{\"file\":\"a.wav\"}],"
        "\"limit\":101}}";
    check(MODE_PARSE(bad_limit, strlen(bad_limit), &m) == ESP_ERR_INVALID_ARG,
          "limit > 100 → 拒絕");
    const char *no_file =
        "{\"name\":\"x\",\"audio\":{\"tracks\":[{\"frames\":10}]}}";
    check(MODE_PARSE(no_file, strlen(no_file), &m) == ESP_ERR_INVALID_ARG,
          "track 冇 file → 拒絕");
    const char *empty_file =
        "{\"name\":\"x\",\"video\":{\"tracks\":[{\"file\":\"\"}]}}";
    check(MODE_PARSE(empty_file, strlen(empty_file), &m) == ESP_ERR_INVALID_ARG,
          "track 空 file → 拒絕");

    // 路徑長度上限：127 字元可，128 字元要拒絕（唔靜默截斷）。
    char long1[160];
    char json[256];
    memset(long1, 'a', sizeof(long1));
    long1[0] = '/';
    long1[127] = '\0';
    snprintf(json, sizeof(json), "{\"name\":\"x\",\"video\":{\"tracks\":[{\"file\":\"%s\"}]}}",
             long1);
    check(MODE_PARSE(json, strlen(json), &m) == ESP_OK, "127 字元路徑 OK");
    long1[127] = 'a';
    long1[128] = '\0';
    snprintf(json, sizeof(json), "{\"name\":\"x\",\"video\":{\"tracks\":[{\"file\":\"%s\"}]}}",
             long1);
    check(MODE_PARSE(json, strlen(json), &m) == ESP_ERR_INVALID_ARG,
          "128 字元路徑 → 拒絕");
}


// 2026-12-31：mode steps／media 長度＋pixel.tracks .bin 幾何／frame 對應。
// fixture：pixel_track.bin = 8×8 px（64 px）、RGBW 4 B/px、4 幀（紅／綠／藍／白）。
static void test_mode_steps_media(void)
{
    printf("[3c] mode steps／media 長度（pixel.tracks .bin）\n");
    size_t n = 0;
    unsigned char *bin = (unsigned char *)read_file(
        "tools/hosttest/pxLayer_test/fixtures/pixel_track.bin", &n);
    check(bin != NULL && n == 1024, "fixture：4 幀 × 64 px × 4 B = 1024 B");
    if (bin != NULL) {
        static const unsigned char want[4][4] = {
            {255, 0, 0, 0}, {0, 255, 0, 0}, {0, 0, 255, 0}, {0, 0, 0, 255},
        };
        bool colors_ok = (n == 1024);
        for (int f = 0; f < 4 && colors_ok; f++) {
            for (int p = 0; p < 64 && colors_ok; p++) {
                for (int c = 0; c < 4; c++) {
                    if (bin[f * 256 + p * 4 + c] != want[f][c]) {
                        colors_ok = false;
                        break;
                    }
                }
            }
        }
        check(colors_ok, "fixture 每幀 64 px 同色：red／green／blue／white");
        free(bin);
    }

    uint32_t ff = 0, av = 0;
    check(nc_px_pixel_track_geometry(1024, 64, 0, &ff, &av) == ESP_OK &&
          ff == 4 && av == 4, "geometry：1024 B、64 px → 4 幀、start=0 可用 4");
    check(nc_px_pixel_track_geometry(1024, 64, 1, &ff, &av) == ESP_OK &&
          ff == 4 && av == 3, "geometry：start=1 → 可用 3");
    check(nc_px_pixel_track_geometry(1024, 64, 4, &ff, &av) == ESP_OK &&
          ff == 4 && av == 0, "geometry：start=4（EOF）→ 可用 0");
    check(nc_px_pixel_track_geometry(1024, 64, 9, &ff, &av) == ESP_OK && av == 0,
          "geometry：start 越界 → 可用 0（唔 crash）");
    check(nc_px_pixel_track_geometry(1023, 64, 0, &ff, &av) == ESP_ERR_INVALID_ARG,
          "geometry：大細唔係 256 B 整數倍 → INVALID_ARG");
    check(nc_px_pixel_track_geometry(0, 64, 0, &ff, &av) == ESP_ERR_INVALID_ARG,
          "geometry：空檔 → INVALID_ARG");
    check(nc_px_pixel_track_geometry(1024, 0, 0, &ff, &av) == ESP_ERR_INVALID_ARG,
          "geometry：px=0 → INVALID_ARG");

    nc_px_mode_t m;
    // pixel track：delay=2、frames=3 → 2+3=5（start_frame 唔影響 mode 長度）
    const char *pt =
        "{\"name\":\"pt\",\"pixel\":{\"tracks\":[{\"file\":\"/sd/pixel_track.bin\","
        "\"start_frame\":1,\"delay_frames\":2,\"frames\":3}]}}";
    check(MODE_PARSE(pt, strlen(pt), &m) == ESP_OK, "pixel track mode 解析成功");
    check(m.npixel_tracks == 1 && m.nentry == 0, "pixel-only：1 條 track、0 entry");
    check(nc_px_mode_steps(&m) == 5, "steps = delay(2)+frames(3) = 5");
    check(nc_px_mode_steps_avail(&m, 3) == 5, "steps_avail 同 5（frames>0 唔用檔長）");

    // frames=0 → layer 唔知檔長 => 0（unknown）；apply 時用 start_frame..EOF 幀數。
    const char *pt_eof =
        "{\"name\":\"pt_eof\",\"pixel\":{\"tracks\":[{\"file\":\"/sd/pixel_track.bin\","
        "\"start_frame\":1,\"delay_frames\":2,\"frames\":0}]}}";
    check(MODE_PARSE(pt_eof, strlen(pt_eof), &m) == ESP_OK, "pixel frames=0 解析成功");
    check(nc_px_mode_steps(&m) == 0, "frames=0：layer 唔知檔長 → 0（unknown）");
    check(nc_px_mode_steps_avail(&m, 3) == 5, "frames=0、avail=3 → delay(2)+3 = 5");
    check(nc_px_mode_steps_avail(&m, 0) == 2,
          "frames=0、avail=0（start 越界）→ 淨 delay 2（全黑）");

    const char *pt_eof0 =
        "{\"name\":\"pt_eof0\",\"pixel\":{\"tracks\":[{\"file\":\"/sd/pixel_track.bin\"}]}}";
    check(MODE_PARSE(pt_eof0, strlen(pt_eof0), &m) == ESP_OK, "pixel 全預設 解析成功");
    check(nc_px_mode_steps_avail(&m, 4) == 4, "delay=0、frames=0、avail=4 → 4 步");
    check(nc_px_mode_steps_avail(&m, 0) == 0, "delay=0、frames=0、avail=0 → 0（unknown）");

    // maxF 照舊封頂：natural=5（delay 2 + frames 3）
    const char *pt_cap =
        "{\"name\":\"pt_cap\",\"maxF\":4,\"pixel\":{\"tracks\":[{\"file\":\"/sd/a.bin\","
        "\"delay_frames\":2,\"frames\":3}]}}";
    check(MODE_PARSE(pt_cap, strlen(pt_cap), &m) == ESP_OK, "pixel + maxF 解析成功");
    check(nc_px_mode_steps(&m) == 4, "maxF=4 < natural 5 → 4");
    const char *pt_cap2 =
        "{\"name\":\"pt_cap2\",\"maxF\":20,\"pixel\":{\"tracks\":[{\"file\":\"/sd/a.bin\","
        "\"delay_frames\":2,\"frames\":3}]}}";
    check(MODE_PARSE(pt_cap2, strlen(pt_cap2), &m) == ESP_OK, "pixel + maxF=20 解析成功");
    check(nc_px_mode_steps(&m) == 5, "maxF=20 > natural 5 → 跟 natural 5");
    const char *pt_cap3 =
        "{\"name\":\"pt_cap3\",\"maxF\":3,\"pixel\":{\"tracks\":[{\"file\":\"/sd/a.bin\","
        "\"delay_frames\":2,\"frames\":0}]}}";
    check(MODE_PARSE(pt_cap3, strlen(pt_cap3), &m) == ESP_OK, "pixel frames=0 + maxF 解析成功");
    check(nc_px_mode_steps_avail(&m, 4) == 3, "frames=0、avail=4、maxF=3 → 3");

    // ring header step 係 16-bit：natural > 65535 一律 clamp（避免 step wrap、mode 唔完）。
    const char *pt_huge =
        "{\"name\":\"pt_huge\",\"pixel\":{\"tracks\":[{\"file\":\"/sd/a.bin\","
        "\"delay_frames\":60000,\"frames\":10000}]}}";
    check(MODE_PARSE(pt_huge, strlen(pt_huge), &m) == ESP_OK, "pixel 超長（70000 步）解析成功");
    check(nc_px_mode_steps(&m) == NC_PX_MODE_STEPS_MAX,
          "delay 60000+frames 10000=70000 → clamp 65535");
    check(nc_px_mode_steps_avail(&m, 1) == NC_PX_MODE_STEPS_MAX,
          "steps_avail 同樣 clamp 65535");
    const char *pt_huge_cap =
        "{\"name\":\"pt_huge_cap\",\"maxF\":1000,\"pixel\":{\"tracks\":[{\"file\":\"/sd/a.bin\","
        "\"delay_frames\":60000,\"frames\":10000}]}}";
    check(MODE_PARSE(pt_huge_cap, strlen(pt_huge_cap), &m) == ESP_OK,
          "pixel 超長 + maxF=1000 解析成功");
    check(nc_px_mode_steps(&m) == 1000, "maxF=1000 先封頂 → 1000（唔受 65535 clamp 影響）");
    const char *pt_huge_maxf =
        "{\"name\":\"pt_huge_maxf\",\"maxF\":65535,\"pixel\":{\"tracks\":[{\"file\":\"/sd/a.bin\","
        "\"delay_frames\":60000,\"frames\":10000}]}}";
    check(MODE_PARSE(pt_huge_maxf, strlen(pt_huge_maxf), &m) == ESP_OK,
          "pixel 超長 + maxF=65535 解析成功");
    check(nc_px_mode_steps(&m) == 65535, "maxF=65535 → 65535");
    const char *va_huge =
        "{\"name\":\"va_huge\",\"video\":{\"tracks\":[{\"file\":\"/sd/v.avi\","
        "\"delay_frames\":60000,\"frames\":10000}]},"
        "\"audio\":{\"tracks\":[{\"file\":\"/sd/a.wav\",\"delay_frames\":70000,"
        "\"frames\":1}]}}";
    check(MODE_PARSE(va_huge, strlen(va_huge), &m) == ESP_OK, "video／audio 超長解析成功");
    check(nc_px_mode_steps(&m) == NC_PX_MODE_STEPS_MAX,
          "video 70000／audio 70001 → clamp 65535");
    const char *pt0_huge =
        "{\"name\":\"pt0_huge\",\"pixel\":{\"tracks\":[{\"file\":\"/sd/a.bin\","
        "\"delay_frames\":10}]}}";
    check(MODE_PARSE(pt0_huge, strlen(pt0_huge), &m) == ESP_OK, "pixel frames=0 超長解析成功");
    check(nc_px_mode_steps_avail(&m, 70000) == NC_PX_MODE_STEPS_MAX,
          "frames=0、delay 10+avail 70000 → clamp 65535");

    // video／audio-only（冇 map、冇 pixel）：每條 frames>0 貢獻 delay+frames，取最大。
    const char *va =
        "{\"name\":\"va\",\"video\":{\"tracks\":[{\"file\":\"/sd/media/v.avi\","
        "\"delay_frames\":10,\"frames\":30}]},"
        "\"audio\":{\"tracks\":[{\"file\":\"/sd/audio/a.wav\",\"delay_frames\":20,"
        "\"frames\":50}]}}";
    check(MODE_PARSE(va, strlen(va), &m) == ESP_OK, "video+audio-only 解析成功");
    check(m.nentry == 0 && m.npixel_tracks == 0 && m.nvideo_tracks == 1 &&
          m.naudio_tracks == 1, "video+audio-only：冇 map／pixel");
    check(nc_px_mode_steps(&m) == 70, "video 10+30=40、audio 20+50=70 → 70");
    const char *va_cap =
        "{\"name\":\"va_cap\",\"maxF\":60,\"video\":{\"tracks\":[{\"file\":\"/sd/media/v.avi\","
        "\"delay_frames\":10,\"frames\":30}]},"
        "\"audio\":{\"tracks\":[{\"file\":\"/sd/audio/a.wav\",\"delay_frames\":20,"
        "\"frames\":50}]}}";
    check(MODE_PARSE(va_cap, strlen(va_cap), &m) == ESP_OK, "video+audio + maxF 解析成功");
    check(nc_px_mode_steps(&m) == 60, "maxF=60 < 70 → 60");
    const char *va_cap2 =
        "{\"name\":\"va_cap2\",\"maxF\":100,\"video\":{\"tracks\":[{\"file\":\"/sd/media/v.avi\","
        "\"delay_frames\":10,\"frames\":30}]}}";
    check(MODE_PARSE(va_cap2, strlen(va_cap2), &m) == ESP_OK, "video + maxF=100 解析成功");
    check(nc_px_mode_steps(&m) == 40, "maxF=100 > natural 40 → 40");

    // video frames=0：自然長度未知 → 貢獻 0（唔可以淨計 delay）；maxF 照樣封頂。
    const char *v0 =
        "{\"name\":\"v0\",\"video\":{\"tracks\":[{\"file\":\"/sd/v.avi\","
        "\"delay_frames\":30,\"frames\":0}]}}";
    check(MODE_PARSE(v0, strlen(v0), &m) == ESP_OK, "video frames=0 解析成功");
    check(nc_px_mode_steps(&m) == 0, "video frames=0 → 0（未知；delay 唔計）");
    const char *v0_cap =
        "{\"name\":\"v0_cap\",\"maxF\":45,\"video\":{\"tracks\":[{\"file\":\"/sd/v.avi\","
        "\"delay_frames\":30,\"frames\":0}]}}";
    check(MODE_PARSE(v0_cap, strlen(v0_cap), &m) == ESP_OK, "video frames=0 + maxF 解析成功");
    check(nc_px_mode_steps(&m) == 45, "video frames=0 + maxF=45 → 45");

    // pixel frames=0 + video 較長：pixel 用檔長，video 用 frames，取最大。
    const char *mix =
        "{\"name\":\"mix\",\"pixel\":{\"tracks\":[{\"file\":\"/sd/p.bin\"}]},"
        "\"video\":{\"tracks\":[{\"file\":\"/sd/v.avi\",\"delay_frames\":5,\"frames\":20}]}}";
    check(MODE_PARSE(mix, strlen(mix), &m) == ESP_OK, "pixel + video 解析成功");
    check(nc_px_mode_steps(&m) == 25, "layer：pixel unknown(0)、video 5+20=25 → 25");
    check(nc_px_mode_steps_avail(&m, 2) == 25,
          "apply：pixel avail=2 → max(2,25) = 25");

    // 效果自然長度（end_Time=32）＋ media 延長／maxF；冇 media 的舊行為不變。
    nc_px_layer_clear();
    check(nc_px_asset_tbl_alloc(8) != NULL, "asset 表配置成功");
    const char *eff =
        "{\"effects\":[{\"name\":\"fx32\",\"program\":["
        "{\"type\":\"math_now\",\"F\":10,\"l_max\":100,\"end_Time\":32}]},"
        "{\"name\":\"fxbig\",\"speed\":2,\"program\":["
        "{\"type\":\"math_now\",\"F\":10,\"l_max\":100,\"end_Time\":40000}]}]}";
    check(nc_px_asset_add_json(eff, strlen(eff), "effects.json") == ESP_OK,
          "加入 fx32（32 步）＋ fxbig（speed 2 × 40000 = 80000 步）");
    const char *plain =
        "{\"name\":\"plain\",\"map\":[{\"group\":\"full\",\"effect\":\"fx32\",\"write\":\"rgb\"}]}";
    check(MODE_PARSE(plain, strlen(plain), &m) == ESP_OK, "map-only 解析成功");
    check(nc_px_mode_steps(&m) == 32, "map-only 自然長度 = 32（舊行為不變）");
    const char *plain_cap =
        "{\"name\":\"plain_cap\",\"maxF\":10,\"map\":[{\"group\":\"full\",\"effect\":\"fx32\","
        "\"write\":\"rgb\"}]}";
    check(MODE_PARSE(plain_cap, strlen(plain_cap), &m) == ESP_OK, "map-only + maxF 解析成功");
    check(nc_px_mode_steps(&m) == 10, "map-only + maxF=10 → 10（舊行為不變）");
    const char *plain_big =
        "{\"name\":\"plain_big\",\"map\":[{\"group\":\"full\",\"effect\":\"fxbig\","
        "\"write\":\"rgb\"}]}";
    check(MODE_PARSE(plain_big, strlen(plain_big), &m) == ESP_OK, "map-only fxbig 解析成功");
    check(nc_px_mode_steps(&m) == NC_PX_MODE_STEPS_MAX,
          "map-only 效果自然 80000 → clamp 65535（16-bit step）");
    const char *plain_big_cap =
        "{\"name\":\"plain_big_cap\",\"maxF\":50000,\"map\":[{\"group\":\"full\","
        "\"effect\":\"fxbig\",\"write\":\"rgb\"}]}";
    check(MODE_PARSE(plain_big_cap, strlen(plain_big_cap), &m) == ESP_OK,
          "map-only fxbig + maxF 解析成功");
    check(nc_px_mode_steps(&m) == 50000, "map-only fxbig + maxF=50000 → 50000");
    const char *mapv =
        "{\"name\":\"mapv\",\"map\":[{\"group\":\"full\",\"effect\":\"fx32\",\"write\":\"rgb\"}],"
        "\"video\":{\"tracks\":[{\"file\":\"/sd/v.avi\",\"delay_frames\":10,\"frames\":100}]}}";
    check(MODE_PARSE(mapv, strlen(mapv), &m) == ESP_OK, "map+video 解析成功");
    check(nc_px_mode_steps(&m) == 110, "map effect 32、video 10+100=110 → 110");
    const char *mapv_cap =
        "{\"name\":\"mapv_cap\",\"maxF\":50,\"map\":[{\"group\":\"full\",\"effect\":\"fx32\","
        "\"write\":\"rgb\"}],"
        "\"video\":{\"tracks\":[{\"file\":\"/sd/v.avi\",\"delay_frames\":10,\"frames\":100}]}}";
    check(MODE_PARSE(mapv_cap, strlen(mapv_cap), &m) == ESP_OK, "map+video + maxF 解析成功");
    check(nc_px_mode_steps(&m) == 50, "map+video + maxF=50 → 50");
    nc_px_layer_clear();

    // frame 對應：delay／frames／EOF／start 越界 → false（黑格）；否則回檔內 frame index。
    nc_px_media_track_t tr = {
        .start_frame = 1, .delay_frames = 2, .frames = 2,
    };
    uint32_t idx = 999;
    check(!nc_px_pixel_track_frame_at(&tr, 3, 0, &idx), "frame_at：delay 內 → 黑");
    check(!nc_px_pixel_track_frame_at(&tr, 3, 1, &idx), "frame_at：delay 最後一格 → 黑");
    check(nc_px_pixel_track_frame_at(&tr, 3, 2, &idx) && idx == 1,
          "frame_at：delay 後第一格 → 檔 frame 1");
    check(nc_px_pixel_track_frame_at(&tr, 3, 3, &idx) && idx == 2,
          "frame_at：第二格 → 檔 frame 2");
    check(!nc_px_pixel_track_frame_at(&tr, 3, 4, &idx), "frame_at：frames=2 已完 → 黑");
    tr.frames = 0;
    check(nc_px_pixel_track_frame_at(&tr, 3, 2, &idx) && idx == 1,
          "frame_at：frames=0、delay 後 → 檔 frame 1");
    check(nc_px_pixel_track_frame_at(&tr, 3, 4, &idx) && idx == 3,
          "frame_at：frames=0、第 3 格 → 檔 frame 3（EOF 前）");
    check(!nc_px_pixel_track_frame_at(&tr, 3, 5, &idx), "frame_at：frames=0、EOF → 黑");
    tr.start_frame = 7;
    tr.delay_frames = 0;
    tr.frames = 4;
    check(!nc_px_pixel_track_frame_at(&tr, 0, 0, &idx),
          "frame_at：start 越界（avail=0）→ 黑");
    check(!nc_px_pixel_track_frame_at(NULL, 3, 0, &idx), "frame_at：NULL track → false");

    // 用 fixture 真 bytes 行一次 timeline：delay=2、frames=3、start=1
    // → t=0/1 黑、t=2/3/4 讀 frame 1/2/3（綠／藍／白）。
    size_t bn = 0;
    unsigned char *b2 = (unsigned char *)read_file(
        "tools/hosttest/pxLayer_test/fixtures/pixel_track.bin", &bn);
    nc_px_media_track_t tl = {
        .start_frame = 1, .delay_frames = 2, .frames = 3,
    };
    static const unsigned char exp_rgb[3][4] = {
        {0, 255, 0, 0}, {0, 0, 255, 0}, {0, 0, 0, 255},
    };
    bool tl_ok = (b2 != NULL && bn == 1024);
    for (uint32_t t = 0; t < 6 && tl_ok; t++) {
        uint32_t fi = 0;
        const bool on = nc_px_pixel_track_frame_at(&tl, 3, t, &fi);
        if (t < 2 || t > 4) {
            if (on) {
                tl_ok = false;
            }
        } else {
            const int k = (int)t - 2;
            if (!on || fi != (uint32_t)(1 + k)) {
                tl_ok = false;
                break;
            }
            for (int c = 0; c < 4; c++) {
                if (b2[fi * 256 + c] != exp_rgb[k][c]) {
                    tl_ok = false;
                }
            }
        }
    }
    check(tl_ok, "timeline：t=0/1 黑、t=2/3/4 → fixture frame 1/2/3（綠／藍／白）");
    free(b2);
}

static void test_show(void)
{
    printf("[4] registry（registry.json）\n");
    size_t n = 0;
    char *txt = read_file("tools/hosttest/pxLayer_test/fixtures/registry.json", &n);
    if (txt == NULL) {
        return;
    }
    nc_px_show_t s;
    const esp_err_t e = nc_px_show_parse(txt, n, &s);
    free(txt);
    check(e == ESP_OK, "解析成功");
    check(!s.auto_play, "auto_play = false");
    check(s.nlist == 0, "list 空");

    // 合成一份有 list 的
    const char *doc = "{\"version\":1,\"auto_play\":true,\"list\":[\"demo_eyes\",2]}";
    check(nc_px_show_parse(doc, strlen(doc), &s) == ESP_OK, "合成版解析成功");
    check(s.auto_play && s.nlist == 1 &&
          strcmp(s.list[0], "demo_eyes") == 0,
          "auto_play=true、list[0]=demo_eyes（數字項跳過）");
}

// [6] reload 語義：nc_px_layer_clear() 一定要連效果表一齊清。
// 唔清的話 nc_px_asset_scan() 會把同名效果當重複丟掉（「撞名：…（保留第一個）」），
// 結果改 effects.json 之後要 reboot 才生效，刪走的效果仍然留在 RAM。
static void test_reload_clears(void)
{
    printf("[6] reload 清表\n");
    const char *eff = "{\"effects\":[{\"name\":\"e1\",\"program\":["
                      "{\"type\":\"math_now\",\"F\":10,\"l_max\":100,\"end_Time\":32}]}]}";
    nc_px_asset_tbl_alloc(8);
    check(nc_px_asset_add_json(eff, strlen(eff), "effects.json") == ESP_OK, "加入 1 個效果");
    check(nc_px_asset_count() == 1, "效果表 = 1");
    nc_px_layer_clear();
    check(nc_px_asset_count() == 0, "layer_clear 亦清效果表（唔會殘留舊效果）");
}

static void test_negative(void)
{
    printf("[5] 拒絕／跳過\n");
    nc_px_mode_t m;
    const char *bad = "{\"name\":";
    check(MODE_PARSE(bad, strlen(bad), &m) == ESP_ERR_INVALID_ARG, "壞 JSON → INVALID_ARG");

    const char *w = "{\"name\":\"x\",\"map\":[{\"group\":\"g\",\"effect\":\"e\",\"write\":\"xyz\"}]}";
    check(MODE_PARSE(w, strlen(w), &m) == ESP_OK, "未知 write：整體仍 OK");
    check(m.nentry == 0, "未知 write → 該項跳過");

    const char *r = "{\"map\":[{\"group\":\"g\",\"effect\":\"e\",\"write\":\"rgb\",\"range\":\"a:b\"}]}";
    check(MODE_PARSE(r, strlen(r), &m) == ESP_OK, "壞 range：整體仍 OK");
    check(m.nentry == 1 && !m.entry[0].has_range, "壞 range → 該項當冇 range");

    const char *ok2 = "{\"map\":[{\"group\":\"g\",\"effect\":\"e\",\"write\":\"w\"},"
                      "{\"effect\":\"e2\",\"write\":\"w\"}]}";
    check(MODE_PARSE(ok2, strlen(ok2), &m) == ESP_OK, "缺欄位：整體仍 OK");
    check(m.nentry == 1, "缺 group 的項跳過");

    int16_t a, b, c;
    check(nc_px_slice_parse(":", &a, &b, &c) && a == 0 && b == 0 && c == 0, "slice \":\"");
    check(nc_px_slice_parse("0:16", &a, &b, &c) && a == 0 && b == 16, "slice \"0:16\"");
    check(nc_px_slice_parse("16:", &a, &b, &c) && a == 16 && b == 0, "slice \"16:\"");
    check(nc_px_slice_parse("::-1", &a, &b, &c) && c == -1, "slice \"::-1\"");
    check(!nc_px_slice_parse("a:b", &a, &b, &c), "slice 壞字串回 false");

    uint8_t hw = 0, w2 = 0;
    check(nc_px_hw_parse("ws2812", &hw) && hw == NC_PX_HW_WS2812, "hw parse ws2812");
    check(nc_px_hw_parse("uartMotor1", &hw) && hw == NC_PX_HW_UARTMOTOR1, "hw parse uartMotor1");
    check(!nc_px_hw_parse("bogus", &hw), "hw 未知回 false");
    check(nc_px_write_parse("rgbw", &w2) && w2 == NC_PX_WRITE_RGBW, "write parse rgbw");
    check(!nc_px_write_parse("rgbx", &w2), "write 未知回 false");
}

int main(void)
{
    printf("pxLayer_test — map／modes／registry（golden = mp 真檔）\n");
    test_map();
    test_mode_demo_eyes();
    test_mode_motor();
    test_mode_tracks();
    test_mode_steps_media();
    test_show();
    test_negative();
    test_reload_clears();
    printf("\n%s（%d 個失敗）\n", g_fail ? "FAILED" : "ALL PASS", g_fail);
    return g_fail ? 1 : 0;
}
