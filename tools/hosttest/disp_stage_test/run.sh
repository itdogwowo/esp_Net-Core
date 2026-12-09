#!/bin/sh
# 顯示 stage 層 host 測試：純 C（nc_disp_stage.c），無 IDF。
set -e
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd)
OUT="${TMPDIR:-/tmp}/disp_stage_test_build"
rm -rf "$OUT"; mkdir -p "$OUT"
cc -std=c11 -Wall -Wextra -Werror \
   -D_POSIX_C_SOURCE=200809L \
   -I"$ROOT/firmware/components/tasks/lvgl_task/include" \
   "$ROOT/tools/hosttest/disp_stage_test/main.c" \
   "$ROOT/firmware/components/tasks/lvgl_task/nc_disp_stage.c" \
   -lm -o "$OUT/disp_stage_test"
"$OUT/disp_stage_test"
