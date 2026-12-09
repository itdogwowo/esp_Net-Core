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

# glibc：-std=c17 係嚴格 ANSI，會收起 <stdio.h> 的 fileno／<unistd.h> 的 fsync
# 宣告 → nc_mode_catalog.c 用 fsync(fileno(f)) 會 implicit declaration（-Werror 失敗）。
# stateFile_test 同樣處理；macOS 要埋 _DARWIN_C_SOURCE 才有 mkdtemp。
cc -std=c17 -Wall -Wextra -Werror -O2 -D_POSIX_C_SOURCE=200809L -D_DARWIN_C_SOURCE \
   -I"$ROOT/firmware/components/sys/mode/include" \
   -I"$T/include" \
   -I"$SHIM" \
   -DNC_MODE_PATH="\"$DATA/modes.ncst\"" \
   "$ROOT/firmware/components/sys/mode/nc_mode_catalog.c" \
   "$T/host_esp_timer.c" \
   "$T/modecat_test.c" -o "$OUT/modecat_test"
"$OUT/modecat_test"
