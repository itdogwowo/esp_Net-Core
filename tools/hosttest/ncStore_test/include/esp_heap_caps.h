// host 版 esp_heap_caps.h：直接對應 malloc／free（ESP 上會按 caps 分 PSRAM／internal）。
#pragma once

#include <stdlib.h>

#define MALLOC_CAP_SPIRAM   0x01
#define MALLOC_CAP_INTERNAL 0x02
#define MALLOC_CAP_8BIT     0x04
#define MALLOC_CAP_DEFAULT  0x08

static inline void *heap_caps_malloc(size_t n, int caps)
{
    (void)caps;
    return malloc(n);
}

static inline void heap_caps_free(void *p)
{
    free(p);
}
