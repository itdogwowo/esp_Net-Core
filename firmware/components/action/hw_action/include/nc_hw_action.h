// nc_hw_action.h — 舊專案 hw_actions（NC4 0x1401 HW_CTL／0x1402 HW_QUERY）遷移。
//
// 舊專案 `slave/schema/hw.json`：
//   0x1401 HW_CTL   type(u8) id(u8) label(str_u16len) value(u16)
//   0x1402 HW_QUERY type(u8) id(u8)          → 0x1409 HW_QUERY_RSP
//
// 本檔只包「wire payload 解析」（純 C、host test 可驗）；實際套用喺 nc_hw_action.c。
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define NC_HW_CTL_LABEL_MAX 24

typedef struct {
    uint8_t  type;
    uint8_t  id;
    char     label[NC_HW_CTL_LABEL_MAX];
    uint16_t value;
} nc_hw_ctl_t;

// 解析 0x1401 payload：type | id | label_len(u16 LE) | label | value(u16 LE)。
// 截斷／長度不符／label 太長 → false（呼叫端 log，唔會靜靜食錯）。
bool nc_hw_ctl_parse(const uint8_t *data, size_t len, nc_hw_ctl_t *out);

#ifdef __cplusplus
}
#endif
