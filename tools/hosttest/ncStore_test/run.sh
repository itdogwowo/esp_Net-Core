#!/usr/bin/env bash
# ncStore_test — NCSTORE 權威 DB（多組 WiFi 憑證）＋原子寫／壞檔保護
set -euo pipefail
T="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$T/../../.." && pwd)"
SHIM="$ROOT/tools/hosttest/pxLayer_test/include"
OUT="$T/build"
mkdir -p "$OUT"
# same POSIX feature flags as stateFile_test（mkdtemp／fileno）
# -I"$T/include" 先於共用 shim：本測試專用的 esp_heap_caps.h／sdkconfig.h 只在此生效
cc -std=c17 -Wall -Wextra -Werror -O2 -D_POSIX_C_SOURCE=200809L -D_DARWIN_C_SOURCE \
   -I"$ROOT/firmware/components/sys/state/include" \
   -I"$T/include" \
   -I"$SHIM" \
   "$ROOT/firmware/components/sys/state/nc_state_blob.c" \
   "$ROOT/firmware/components/sys/state/nc_state_db.c" \
   "$ROOT/firmware/components/sys/state/nc_cred.c" \
   "$T/ncStore_test.c" -o "$OUT/ncStore_test"
"$OUT/ncStore_test"
