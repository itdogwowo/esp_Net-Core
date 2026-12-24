#!/bin/sh
# media library＋MJPEG AVI parser host test（POSIX；唔需要 IDF／板）。
set -e
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd)
OUT="${TMPDIR:-/tmp}/media_test_build"
rm -rf "$OUT"
mkdir -p "$OUT"
cc -std=c11 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L \
   -I"$ROOT/firmware/components/sw/player/include" \
   "$ROOT/tools/hosttest/media_test/main.c" \
   "$ROOT/firmware/components/sw/player/nc_media.c" \
   -o "$OUT/media_test"
"$OUT/media_test" "$ROOT/tools/hosttest/media_test/data"
