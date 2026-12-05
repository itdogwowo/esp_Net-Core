#!/bin/sh
# I80 backend host test：stub nc_i80_drv＋時鐘，驗 chunk／RAMWR／同步等待。
set -e
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd)
OUT="${TMPDIR:-/tmp}/i80_backend_test_build"
rm -rf "$OUT"; mkdir -p "$OUT"
cc -std=c11 -Wall -Wextra -Werror \
   -D_POSIX_C_SOURCE=200809L \
   -I"$ROOT/tools/hosttest/i80_backend_test/stubs" \
   -I"$ROOT/firmware/components/display/display_renderer/include" \
   "$ROOT/tools/hosttest/i80_backend_test/main.c" \
   "$ROOT/tools/hosttest/i80_backend_test/stubs/hals.c" \
   "$ROOT/firmware/components/display/display_renderer/bus_i80.c" \
   -o "$OUT/i80_backend_test"
"$OUT/i80_backend_test"
