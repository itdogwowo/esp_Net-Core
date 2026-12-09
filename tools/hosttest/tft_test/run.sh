#!/bin/sh
# tft host test：mock bus＋mock HAL 驗 init／window／draw／交叉核對。
set -e
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/../../.." && pwd)
OUT="${TMPDIR:-/tmp}/tft_test_build"
GEN="$OUT/gen"
CJSON="$ROOT/firmware/managed_components/espressif__cjson/cJSON"
rm -rf "$OUT"
mkdir -p "$OUT"

python3 "$ROOT/tools/panel_check.py" >/dev/null
python3 "$ROOT/tools/panel_pack.py" --dir "$ROOT/ports/_panels" --out "$GEN" >/dev/null
cc -std=c11 -w -I"$CJSON" -c "$CJSON/cJSON.c" -o "$OUT/cJSON.o"

cc -std=c11 -Wall -Wextra -Werror \
   -D_POSIX_C_SOURCE=200809L \
   -I"$ROOT/tools/hosttest/tft_test/stubs" \
   -I"$ROOT/firmware/components/sw/tft" \
   -I"$ROOT/firmware/components/sw/tft/include" \
   -I"$GEN" -I"$CJSON" \
   "$ROOT/tools/hosttest/tft_test/main.c" \
   "$ROOT/tools/hosttest/tft_test/stubs/hals.c" \
   "$ROOT/firmware/components/sw/tft/tft.c" \
   "$ROOT/firmware/components/sw/tft/tft_class.c" \
   "$ROOT/firmware/components/sw/tft/st7789.c" \
   "$ROOT/firmware/components/sw/tft/st7796.c" \
   "$ROOT/firmware/components/sw/tft/tft_panel.c" \
   "$ROOT/firmware/components/sw/tft/tft_ctrl_gpio.c" \
   "$GEN/nc_panels_gen.c" \
   "$OUT/cJSON.o" \
   -o "$OUT/tft_test"
"$OUT/tft_test"
