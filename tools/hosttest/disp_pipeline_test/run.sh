#!/bin/sh
# 顯示緩衝層 host 測試：純 C（nc_disp_q.c＋nc_disp_stage.c），無 IDF。
set -e
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd)
OUT="${TMPDIR:-/tmp}/disp_pipeline_test_build"
rm -rf "$OUT"; mkdir -p "$OUT"
cc -std=c11 -Wall -Wextra -Werror \
   -D_POSIX_C_SOURCE=200809L \
   -I"$ROOT/firmware/components/display/display_pipeline/include" \
   "$ROOT/tools/hosttest/disp_pipeline_test/main.c" \
   "$ROOT/firmware/components/display/display_pipeline/src/nc_disp_q.c" \
   "$ROOT/firmware/components/display/display_pipeline/src/nc_disp_stage.c" \
   -lm -o "$OUT/disp_pipeline_test"
"$OUT/disp_pipeline_test"
