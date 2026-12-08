#!/usr/bin/env bash
# modecat_test — 模式目錄（NCMODES ver 3）host 測試：落盤佈局／round-trip／
# set_remote 覆寫語義／fill_known 保留已知值／舊版相容／壞檔復原。
set -euo pipefail
T="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$T/../../.." && pwd)"
SHIM="$ROOT/tools/hosttest/pxLayer_test/include"    # esp_err.h／esp_log.h shim
OUT="$T/build"
DATA="$OUT/data"
mkdir -p "$DATA"

cc -std=c17 -Wall -Wextra -Werror -O2 \
   -I"$ROOT/firmware/components/sys/mode/include" \
   -I"$T/include" \
   -I"$SHIM" \
   -DNC_MODE_PATH="\"$DATA/modes.ncst\"" \
   "$ROOT/firmware/components/sys/mode/nc_mode_catalog.c" \
   "$T/host_esp_timer.c" \
   "$T/modecat_test.c" -o "$OUT/modecat_test"
"$OUT/modecat_test"
