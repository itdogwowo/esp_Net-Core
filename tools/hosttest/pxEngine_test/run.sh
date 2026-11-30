#!/usr/bin/env bash
# pxEngine_test — 效果引擎 host 測試（不需要 ESP-IDF、不需要燈板）
#
#   bash tools/hosttest/pxEngine_test/run.sh            建置、跑、對 golden.txt
#   bash tools/hosttest/pxEngine_test/run.sh --update   重影 golden（行為真的變了才用）
#   CC=clang bash tools/hosttest/pxEngine_test/run.sh
#
# golden.txt = 同一支測試在「重構前」影低的 payload hash。
# 改引擎／效果之後如果 hash 變了，先問「這個改動應該改變畫面嗎？」再決定是修 code 還是 --update。
set -euo pipefail
cd "$(dirname "$0")/../../.."

CC=${CC:-cc}
PXF=firmware/components/sw/pixel
FXT=tools/hosttest/pxEngine_test
OUT="$FXT/build"
mkdir -p "$OUT"

FXE=firmware/components/effects/pixel_effects
SRCS=("$PXF/engine/nc_px_engine_core.c" "$PXF/engine/nc_px_engine_tables.c"
      "$FXE/nc_effect_wave.c"
      "$FXE/nc_effect_solid.c" "$FXE/nc_effect_ramp.c" "$FXE/nc_effect_table.c"
      "modules/lab/native_effects_lab/nc_effect_breath.c"
      "modules/lab/native_effects_lab/nc_effect_zone1.c")
INCS=(-I"$PXF/include" -I"$FXE/include")

"$CC" -std=c17 -D_DEFAULT_SOURCE -Wall -Wextra -Wno-unused-parameter \
    "${INCS[@]}" -I"$FXT/include" -I"$FXT" \
    -o "$OUT/pxEngine_test" "${SRCS[@]}" "$FXT/pxEngine_test.c" -lm

"$OUT/pxEngine_test" | tee "$OUT/out.txt"

if [ "${1:-}" = "--update" ] || [ ! -f "$FXT/golden.txt" ]; then
    cp "$OUT/out.txt" "$FXT/golden.txt"
    echo "（golden.txt 已更新）"
    exit 0
fi

# golden 對比：Windows 的 git checkout 會把 golden.txt 轉成 CRLF（core.autocrlf），
# 但測試輸出係 LF → 逐行「睇落一樣但 diff 全紅」。先正規化換行再比。
GOLDEN_NORM="$OUT/golden.norm.txt"
tr -d '\r' < "$FXT/golden.txt" > "$GOLDEN_NORM"
if diff -u "$GOLDEN_NORM" "$OUT/out.txt" > "$OUT/golden.diff"; then
    echo "pxEngine_test OK（golden 一致）"
else
    echo "✘ pxEngine_test：畫面同 golden 唔一樣"
    cat "$OUT/golden.diff"
    exit 1
fi
