// ncm ABI v0 —— host 與 guest（wasm 模組）之間唯一的契約。
//
// 這份 header 是「安全邊界」的具體化：
//   · guest 只能存取自己的線性記憶體；這塊記憶體由 host 從 ncm.arena 切出來
//   · 兩邊唯一的資料交換 = 這份 descriptor + 參數區 + 幀緩衝
//   · host 不會把任何指標交給 guest（wasm 沒有指標，只有 offset）
//   · guest 碰不到 /data、周邊、其他模組、host heap —— 這是 wasm 結構保證，不是自律
//
// 設計來源：docs/03_notes/effect-language.md §6、ncm-loader.md §5/§10
// 變更這份 header = 改 ABI；舊模組會因為 abi 不符被拒絕載入（不是靜靜跑錯）。
//
// 2026-11-20：效果的 export 由 `fx_init`／`fx_render`／`fx_param` 改名為
// `nce_init`／`nce_render`／`nce_param`（`fx` 全面退役，status.md §7.132）。
// **記憶體佈局冇變**；舊 `.nce` 缺新名 export，載入時被拒 —— 重 build 即可，不用改 offset。
#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NC_MOD_ABI_VERSION   0
#define NC_MOD_PAGE_BYTES    65536

// ── 線性記憶體的固定佈局（全部 32-byte 對齊）──
//   +0    descriptor（28 B，補到 32）
//   +32   參數區（16 × f32 = 64 B）
//   +96   scratch（模組自用，bytes 由 manifest 宣告，預設 4 KB）
//   +96+scratch  framebuffer（px_count × 4 B，canonical R,G,B,W）
#define NC_MOD_DESC_OFF      0
#define NC_MOD_PARAM_OFF     32
#define NC_MOD_PARAM_BYTES   64
#define NC_MOD_PARAM_COUNT   (NC_MOD_PARAM_BYTES / 4)
#define NC_MOD_DATA_OFF      96
#define NC_MOD_ALIGN         32

// ── payload 的兩種格式（同一個 .nct / .nce 容器）──
//   wasm：通用，任何晶片都吃（直譯）
//   aot ：host 上用 wamrc 編好的機器碼，綁架構；target_id 必須等於執行晶片
#define NC_MOD_FMT_WASM      0
#define NC_MOD_FMT_AOT       1

// target_id（.ncm header +24）
#define NC_MOD_TARGET_WASM   0   // 通用位元組碼
#define NC_MOD_TARGET_RV32F  1   // riscv32 ilp32f（P4 沒有 D 延伸！）
#define NC_MOD_TARGET_XTENSA 2   // S3

// ── 上限（超過就拒絕載入，不會中途撇除）──
#define NC_MOD_MAX_LINEAR    (128 * 1024)   // 2 pages
// 值數上限（effect：每值 1 B）。fb 放唔放得落由 mem_bytes 同 descriptor 檢查把關。
#define NC_MOD_MAX_PIXELS    65535u

// host 寫、guest 讀。little-endian。
typedef struct {
    uint32_t px_count;      // +0   像素數
    uint32_t width;         // +4
    uint32_t height;        // +8
    uint32_t fb_off;        // +12  幀緩衝在線性記憶體裡的 offset
    uint32_t fb_bytes;      // +16  px_count * 4
    uint32_t sc_off;        // +20  scratch offset
    uint32_t sc_bytes;      // +24  scratch bytes
} nc_mod_desc_t;             // 28 B

// ── guest 必須 export（缺 nce_render → 拒絕載入）──
//   nce_init(desc_ptr)            啟動時一次；回 0 = ok
//   nce_render(frame_id, time_us) 每幀；回 0 = ok，非 0 = 模組自報錯誤
//   nce_param(i)                  可選；沒宣告 = 不吃參數
#define NC_MOD_EXPORT_INIT    "nce_init"
#define NC_MOD_EXPORT_RENDER  "nce_render"
#define NC_MOD_EXPORT_PARAM   "nce_param"

// ── host 提供給 guest 的 import ──
// 效果（v0）：零個 —— 時間與幀號由 nce_render 的參數給。
//
// **任務模組（v1，2026-11-17）：白名單 import**。任務要有「落手做嘢」的能力，
// 所以開五個 host function；仍然係白名單制（不是全部開放），而且全部只經
// host 做，guest 冇 pointer、冇 syscall、碰不到暫存器。
//
//   wasm import module = "env"
//
//   nc_print(ptr:i32, len:i32) -> i32   線性記憶體的一段文字寫去裝置 log
//   nc_print_i32(v:i32)        -> i32   一個整數寫去 log（十進位，獨立一行）
//   nc_print2(p1:i32,l1:i32,v1:i32,p2:i32,l2:i32,v2:i32) -> i32
//                                       一行過印 "<文字1><v1> <文字2><v2>"
//                                       （給「讀 GPIO 再 print」這類一行報告用）
//   nc_now_us() -> i64               開機以來微秒（等於 MPY 的 time.ticks_us()）
//   nc_gpio_read(pin:i32)      -> i32   讀 GPIO（第一次會設成輸入＋pull-up）
//   nc_gpio_write(pin:i32,v)   -> i32   設成輸出再寫（回 0／-1）
//   nc_gpio_toggle(pin:i32)    -> i32   反轉並回新電平（-1 = 失敗）
//
// 只准「安全腳位」：以下一律拒絕（回 -1）——
//   0／3／45／46（boot strap）、7／8（本板 UART）、19／20（USB OTG）、
//   26–37（SPI flash／octal PSRAM）、43／44（UART0 預設）。
//
#define NC_MOD_IMPORT_COUNT   7

// 任務模組（.nct）的 export：task_tick 必需，task_init 可選。
// 節奏 = manifest 的 fps（0 → 預設 10 ms）；budget_us 由 manifest 宣告。
#define NC_MOD_ABI_TASK_VERSION 1
#define NC_MOD_EXPORT_TASK_INIT  "task_init"
#define NC_MOD_EXPORT_TASK_TICK  "task_tick"

#define NC_MOD_IMPORT_PRINT      "nc_print"
#define NC_MOD_IMPORT_PRINT_I32  "nc_print_i32"
#define NC_MOD_IMPORT_PRINT2     "nc_print2"
#define NC_MOD_IMPORT_NOW_US     "nc_now_us"
#define NC_MOD_IMPORT_GPIO_READ  "nc_gpio_read"
#define NC_MOD_IMPORT_GPIO_WRITE "nc_gpio_write"
#define NC_MOD_IMPORT_GPIO_TOGGLE "nc_gpio_toggle"

// ═══════════════ ABI v2：.nct／.nce 共用同一契約 ═══════════════
//
// v0（效果）同 v1（任務）嘅分別（export 名、init 參數、descriptor、imports、
// 節奏、預算）全部收斂成一個：
//   · 同一組 export：nc_declare / nc_bind / nc_init / nc_tick / nc_param
//   · 同一個 descriptor ＋ region 表（declare → bind → init 三階段）
//   · 同一組 import 白名單（兩個 kind 一樣）
//   · 同一個 tick 簽名 nc_tick(seq, time_us)
//   · kind 只係 host 政策標籤，唔影響 ABI
//
// 佈局（32-byte 對齊）：
//   +0    nc_mod_desc_v2_t（24 B，補到 32）
//   +32   region 表（NC_MOD_V2_REGION_MAX × 16 B = 128 B）
//   +160  data regions（host 在 bind 階段填 offset）
#define NC_MOD_ABI_V2          2

#define NC_MOD_V2_DESC_OFF     0
#define NC_MOD_V2_DESC_BYTES   32
#define NC_MOD_V2_TABLE_OFF    32
#define NC_MOD_V2_REGION_MAX   8
#define NC_MOD_V2_REGION_BYTES 16
#define NC_MOD_V2_DATA_OFF     160

// 方向（同 nc_plugin_region_dir_t 一致）
#define NC_MOD_REGION_IN       0
#define NC_MOD_REGION_OUT      1

typedef struct {
    uint16_t abi;           // = NC_MOD_ABI_V2
    uint16_t kind;          // 1 = task、2 = effect（政策標籤）
    uint32_t n_regions;     // guest 在 nc_declare() 寫入
    uint32_t table_off;     // = NC_MOD_V2_TABLE_OFF
    uint32_t data_off;      // = NC_MOD_V2_DATA_OFF
    uint32_t data_end;      // host 綁定後實際用到嘅尾（<= mem_bytes）
} nc_mod_desc_v2_t;         // 24 B

typedef struct {
    uint8_t  dir;           // NC_MOD_REGION_IN／OUT
    uint8_t  align;         // 0 = 16
    uint16_t name_id;       // name dictionary id（自描述）
    uint32_t bytes;
    uint32_t offset;        // host 在 bind 階段填
    uint32_t flags;         // 保留（0）
} nc_mod_region_t;          // 16 B

// v2 的 guest export（兩個 kind 都係同一組）
#define NC_MOD_V2_EXPORT_DECLARE "nc_declare"   // void -> i32（region 數；guest 寫好表）
#define NC_MOD_V2_EXPORT_BIND    "nc_bind"      // void -> i32（讀 host 填好的 offset）
#define NC_MOD_V2_EXPORT_INIT    "nc_init"      // void -> i32
#define NC_MOD_V2_EXPORT_TICK    "nc_tick"      // (seq:i32, time_us:i32) -> i32
#define NC_MOD_V2_EXPORT_PARAM   "nc_param"     // (i:i32) -> i32（可選）

// ── params block（2026-12-04 v2）：**可變長度**，最多 255 個 slot ──
//
// 用家定案：slot 數唔再固定 16（32 B），用一個 8-bit 記錄就夠（255 非常充足）。
// 效果宣告一個 IN region（name_id = NC_MOD_PARAMS_REGION_ID）；host 喺 bind 後寫入：
//
//   +0  count u8      總 slot 數（≥ 6；通常 = 6 + extras 數）
//   +1  version u8    = 0
//   +2  slot[count] × u16
//
// region bytes = 2 + 2 × count。count 由 host 按 schema 寫（module 只宣告大小）；
// slot 0..5 = 標準（pixel_n／speed／reverse／step／spacing／offset），
// slot 6..count-1 = extras（**次序 = schema entry 次序**，效果自己註冊）。
// 值域：大部分 12-bit；pixel_n／count 用盡 u16／u8；reverse 0/1。
//
// 儲存分工（用家 2026-12-04）：
//   · **runtime／壓縮**：只存 slot（ID = 次序）——效果自己記住次序；
//   · **用戶看的 JSON**：key（名）本身無次序，所以另存一份**字典表**記錄次序
//     （catalog 的 `keys` 陣列，次序 = slot 次序）→ 載入時名 → slot。
#define NC_MOD_PARAMS_REGION_ID    0xFFFFu
#define NC_MOD_PARAMS_HDR          2u      // count u8 + version u8
#define NC_MOD_PARAMS_STD          6u      // 標準 slot 數（永遠喺最前）
#define NC_MOD_PARAMS_MAX_SLOTS    255u
#define NC_MOD_PARAMS_MAX_EXTRAS   (NC_MOD_PARAMS_MAX_SLOTS - NC_MOD_PARAMS_STD)

#define NC_MOD_PARAMS_PIXEL_N      0u
#define NC_MOD_PARAMS_SPEED        1u
#define NC_MOD_PARAMS_REVERSE      2u
#define NC_MOD_PARAMS_STEP         3u
#define NC_MOD_PARAMS_SPACING      4u
#define NC_MOD_PARAMS_OFFSET       5u
#define NC_MOD_PARAMS_EXTRA_FIRST  NC_MOD_PARAMS_STD

// ── extras schema（2026-12-04 v1：精簡格式）：模組**自述**，住喺自己宣告的 OUT region ──
//
// 模組喺 nc_declare() 宣告一個 OUT region：name_id = NC_MOD_PARAMS_SCHEMA_ID、
// bytes ≥ 4；喺 nc_init()（bind 之後，offset 已知）寫入：
//
//   +0   count u16        0..NC_MOD_PARAMS_MAX_EXTRAS（249）
//   +2   version u16      = NC_MOD_PARAMS_SCHEMA_VER（今日 1）
//   +4   entry[count] × 9 B
//        +0 name_off u16  region 相對（表後面 NUL-terminated ASCII 名；region < 64 KB）
//        +2 min u16
//        +4 max u16
//        +6 def u16
//        +8 type u8       NC_MOD_PARAM_TYPE_*（high bits 保留 = 0）
//
// 舊版（16 B：u32 name_off／min/max＋flags）已淘汰 → version 0 會明示拒絕。
// 次序 = slot 次序：entry i → slot NC_MOD_PARAMS_EXTRA_FIRST + i。
// 名只喺 load 時讀一次、copy 入 host RAM（catalog／UI 用）；runtime 永遠只讀 slot。
// 標準 6 個 slot 唔可以重複宣告（用標準名 = 載入失敗，唔係靜默覆蓋）。
#define NC_MOD_PARAMS_SCHEMA_ID    0xFFFEu
#define NC_MOD_PARAMS_SCHEMA_VER   1u
#define NC_MOD_PARAMS_SCHEMA_HDR   4u    // count u16 + version u16
#define NC_MOD_PARAMS_SCHEMA_ENTRY 9u    // name_off／min／max／def / type

#define NC_MOD_PARAM_TYPE_U16     0
#define NC_MOD_PARAM_TYPE_I16     1
#define NC_MOD_PARAM_TYPE_BOOL    2
#define NC_MOD_PARAM_TYPE_U32     3   // 未支援：值要佔兩個 slot、def 要 u32（schema v2）
#define NC_MOD_PARAM_TYPE_COLOR   4   // 顏色表 ID（u16）；顏色表格式將來再定（DATA，一個檔多色）
                                      // 唔用 packed RGB：ID 穩定、換色板唔使改效果

// guest 寫 schema 時可以用這個 struct 排 entry（邏輯 layout 9 B；WAT 直接 store8/16）。
typedef struct {
    uint16_t name_off;
    uint16_t min;
    uint16_t max;
    uint16_t def;
    uint8_t  type;       // NC_MOD_PARAM_TYPE_*（high bits 0）
} nc_mod_param_desc_t;

// ── 每幀預算（host 量測；連續超支就降級）──
#define NC_MOD_FRAME_BUDGET_US   16000   // 33 ms 幀的一半
// 2026-12-03：3 → 8。換場（build layout／寫 cache）會令 effect task 被擋
// 40–70 ms（實測 600 px、WAMR tick 本身只 2.2 ms），連續幾幀超支就會把
// 一個完全冇問題的 .nce 停用。8 次（≈160 ms）仍然可以在 0.2 秒內抓到真慢的模組。
#define NC_MOD_BUDGET_STRIKES    8       // 連續 8 次超支 → 標記 bad

#ifdef __cplusplus
}
#endif
