#!/usr/bin/env bash
# 插件統一（ABI v2）純函式測試（唔需要板子／IDF／WAMR）
set -e
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
OUT="${TMPDIR:-/tmp}/pluginUnified_test"
cc -std=c11 -Wall -Wextra -Werror -D_POSIX_C_SOURCE=200809L \
   -DNC_MOD_HOST_TEST \
   -I "$ROOT/tools/hosttest/hostshim" \
   -I "$ROOT/firmware/components/sw/plugin/include" \
   "$ROOT/firmware/components/sw/plugin/nc_plugin.c" \
   "$ROOT/tools/hosttest/hostshim/mod_host.c" \
   "$ROOT/tools/hosttest/pluginUnified_test/main.c" \
   -o "$OUT"
"$OUT"
