// 測試用 sdkconfig.h shim：i80／spi 後端在 host 上一律關掉（它們要 IDF 的驅動）。
#pragma once
#define CONFIG_NETCORE_PIXEL_I80 0
#define CONFIG_NETCORE_PIXEL_SPI 0
