#!/bin/sh
# 面板 profile 表的 host 測試（POSIX；唔需要 IDF／板）。
set -e
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd)
OUT="${TMPDIR:-/tmp}/panel_test_build"
mkdir -p "$OUT"
cc -std=c11 -Wall -Wextra -Werror \
   -I"$ROOT/firmware/components/driver/drv_tft" \
   "$ROOT/tools/hosttest/panel_test/main.c" \
   "$ROOT/firmware/components/driver/drv_tft/nc_tft_panel.c" \
   -o "$OUT/panel_test"
"$OUT/panel_test"
