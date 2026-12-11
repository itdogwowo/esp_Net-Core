#!/usr/bin/env bash
set -euo pipefail
T="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$T/../../.." && pwd)"
SHIM="$ROOT/tools/hosttest/pxLayer_test/include"
OUT="$T/build"
mkdir -p "$OUT"
cc -std=c17 -Wall -Wextra -Werror -O2 -D_POSIX_C_SOURCE=200809L -D_DARWIN_C_SOURCE \
   -I"$ROOT/firmware/components/sys/state/include" \
   -I"$T/include" -I"$ROOT/tools/hosttest/modecat_test/include" -I"$SHIM" \
   -DNC_STATE_FILES_PREFIX="\"/tmp/nc_state_files_test\"" \
   -DTEST_ROOT="\"/tmp/nc_state_files_test\"" \
   "$ROOT/firmware/components/sys/state/nc_state_files.c" \
   "$ROOT/tools/hosttest/modecat_test/host_esp_timer.c" \
   "$T/stateFiles_test.c" -o "$OUT/stateFiles_test"
# 測試自己建立 root；prefix 只作 compile-time 隔離（runtime 路徑由 mkdtemp 建立）
"$OUT/stateFiles_test"
