/* host test 用的 sdkconfig.h 樁。
 *
 * bus_i80.c 直接 include "sdkconfig.h"（IDF 建置時由 CMake 生成）；host test 冇 IDF，
 * 以前這支測試就係因為「sdkconfig.h: No such file or directory」而紅
 * （2026-12-07 Windows/WSL 實測：38 支之中只有 i80_backend_test 掛）。
 * 呢個樁刻意留空：bus_i80.c 只用 `#if CONFIG_NETCORE_PIXEL_I80_DIRECT`，
 * 未定義 = 0，等於走「esp_lcd 版」那條路，就係測試要驗的那條。
 * 如果之後 bus_i80.c 要用 sdkconfig 的值，在這裡補上對應 define。
 */
#ifndef HOSTTEST_SDKCONFIG_STUB_H
#define HOSTTEST_SDKCONFIG_STUB_H
#endif
