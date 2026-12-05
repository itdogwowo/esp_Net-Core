#!/bin/sh
# 編碼器解碼 host 測試（純 header inline，無 IDF）。
set -e
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd)
OUT="${TMPDIR:-/tmp}/enc_test_build"
rm -rf "$OUT"; mkdir -p "$OUT"
cc -std=c11 -Wall -Wextra -Werror \
   -I"$ROOT/tools/hosttest/enc_test/stubs" \
   -I"$ROOT/firmware/components/driver/drv_enc/include" \
   "$ROOT/tools/hosttest/enc_test/main.c" \
   -o "$OUT/enc_test"
"$OUT/enc_test"
