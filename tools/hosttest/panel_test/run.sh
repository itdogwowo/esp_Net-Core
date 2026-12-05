#!/bin/sh
# 面板 descriptor＋pack 表的 host 測試（POSIX；唔需要 IDF／板）。
set -e
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd)
OUT="${TMPDIR:-/tmp}/panel_test_build"
GEN="$OUT/gen"
CJSON="$ROOT/firmware/managed_components/espressif__cjson/cJSON"
rm -rf "$OUT"
mkdir -p "$OUT"

# 1) descriptor schema 驗證＋打包（同 firmware build 用同一支工具）
python3 "$ROOT/tools/panel_check.py" >/dev/null
python3 "$ROOT/tools/panel_pack.py" --dir "$ROOT/ports/_panels" --out "$GEN" >/dev/null

# 2) cJSON（第三方：關警告）
cc -std=c11 -w -I"$CJSON" -c "$CJSON/cJSON.c" -o "$OUT/cJSON.o"

# 3) parser＋pack 表＋測試
cc -std=c11 -Wall -Wextra -Werror \
   -D_POSIX_C_SOURCE=200809L \
   -I"$ROOT/firmware/components/display/display_renderer" \
   -I"$GEN" -I"$CJSON" \
   "$ROOT/tools/hosttest/panel_test/main.c" \
   "$ROOT/firmware/components/display/display_renderer/nc_renderer_panel.c" \
   "$GEN/nc_panels_gen.c" \
   "$OUT/cJSON.o" \
   -o "$OUT/panel_test"
"$OUT/panel_test"
