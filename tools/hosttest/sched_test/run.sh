#!/usr/bin/env bash
# sched_test — NCSCHED codec host test（/schedule.json 的二進位快取格式）
set -euo pipefail
T="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$T/../../.." && pwd)"
SHIM="$ROOT/tools/hosttest/pxLayer_test/include"
OUT="$T/build"
mkdir -p "$OUT"
cc -std=c17 -Wall -Wextra -Werror -O2 \
   -I"$ROOT/firmware/components/tasks/schedule/include" \
   -I"$SHIM" \
   "$ROOT/firmware/components/tasks/schedule/nc_sched_fmt.c" \
   "$T/sched_test.c" -o "$OUT/sched_test"
"$OUT/sched_test"
