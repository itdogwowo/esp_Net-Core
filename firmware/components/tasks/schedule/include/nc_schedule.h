// 定時排程（schedule）：/data/schedule.json 的指令按時間軸注入 NC4 解碼鏈。
//
// 為什麼要它：master 開機後要「5 秒廣播一次 MODE_SET」這類時間軸動作。現時所有
// 動作都由主機經 USB 送入，一拔線就冇。排程把主機的一個動作搬進裝置開機流程。
//
// 注入路徑（同 mp_Net-Core 的 vBus 同形）：
//     schedule task ──push 整幀──► nc4_bus("sched") ──► decodeN（本地執行）
//                                              └──► routes[].out 的 link（轉寄）
//   `sched` 係 PUSH bus、冇 transport；出口由路由表決定，唔會變成第二套規則。
//   main.c B10 建 bus 之後叫 nc_schedule_bind_bus()。
//
// 檔案格式見 docs/03_notes/schedule.md；快取格式見 nc_sched_fmt.h。
#pragma once

#include <stddef.h>

#include "esp_err.h"
#include "nc4_bus.h"

#ifdef __cplusplus
extern "C" {
#endif

// 綁定本機來源 `nctx` 的 bus（main B10 建好之後叫一次）。NULL = 解除。
esp_err_t nc_schedule_bind_bus(nc4_bus_handle_t bus);

// 排程狀態（`status sched.status`／診斷用）；回寫入 byte 數（0 = 失敗）。
size_t nc_schedule_json(char *out, size_t cap);

#ifdef __cplusplus
}
#endif
