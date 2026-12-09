// tft_class.c — 型號 class 註冊表（舊項目 tft_drv.py 的 driver_map 的 C 版）。
//
// 冇 class 的型號照樣可以用（generic descriptor 路徑）；呢個表只係給需要
// code hook 的型號。加型號 class = 新增 stxxxx.c＋喺呢度加一行。
#include "nc_tft_class.h"

#include <stddef.h>
#include <string.h>

static const nc_tft_class_t *const s_classes[] = {
    &nc_tft_class_ST7789,
    &nc_tft_class_ST7796,
};

#define CLASS_N (sizeof(s_classes) / sizeof(s_classes[0]))

static char lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static bool id_equal(const char *a, const char *b)
{
    if (a == NULL || b == NULL) {
        return false;
    }
    while (*a != '\0' && *b != '\0') {
        if (lower(*a) != lower(*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

uint8_t nc_tft_class_count(void)
{
    return (uint8_t)CLASS_N;
}

const nc_tft_class_t *nc_tft_class_at(uint8_t index)
{
    return (index < CLASS_N) ? s_classes[index] : NULL;
}

const nc_tft_class_t *nc_tft_class_find(const char *id)
{
    if (id == NULL) {
        return NULL;
    }
    for (size_t i = 0; i < CLASS_N; i++) {
        if (id_equal(s_classes[i]->id, id)) {
            return s_classes[i];
        }
    }
    return NULL;
}
