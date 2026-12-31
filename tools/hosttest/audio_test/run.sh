#!/usr/bin/env bash
# audio_test — mode JSON audio.tracks runtime（WAV／4 軌混音／soft limiter／
# timeline／mock sink）host 測試；唔需要 IDF／板。
#
#   bash tools/hosttest/audio_test/run.sh
#   CC=clang bash tools/hosttest/audio_test/run.sh
set -euo pipefail
cd "$(dirname "$0")/../../.."

CC=${CC:-cc}
A=firmware/components/sw/audio
PXF=firmware/components/sw/pixel
T=tools/hosttest/audio_test
OUT="$T/build"
mkdir -p "$OUT"

"$CC" -std=c17 -Wall -Wextra -Werror -O1 -D_POSIX_C_SOURCE=200809L \
    -I"$A/include" -I"$PXF/include" -I"tools/hosttest/hostshim" \
    "$A/nc_wav.c" \
    "$A/nc_audio_engine.c" \
    "$A/nc_audio_mode.c" \
    "$T/main.c" \
    -o "$OUT/audio_test"

"$OUT/audio_test" "$T/data"
