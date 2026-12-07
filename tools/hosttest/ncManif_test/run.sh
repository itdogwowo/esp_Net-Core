#!/usr/bin/env bash
# ncManif_test — NCMANIF（檔案索引）格式：header／SET／DEL／FLAG＋逐筆 CRC
set -euo pipefail
T="$(cd "$(dirname "$0")" && pwd)"
ROOT="$(cd "$T/../../.." && pwd)"
OUT="$T/build"
mkdir -p "$OUT"
cc -std=c17 -Wall -Wextra -Werror -O2 \
   -I"$ROOT/firmware/components/action/file_action/include" \
   "$ROOT/firmware/components/action/file_action/nc_manifest.c" \
   "$T/ncManif_test.c" -o "$OUT/ncManif_test"
"$OUT/ncManif_test"
