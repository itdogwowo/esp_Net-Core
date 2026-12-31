#!/usr/bin/env bash
# modeMedia_test — nc_mode_media orchestration + generated example assets host test
set -euo pipefail
cd "$(dirname "$0")/../../.."

CC=${CC:-cc}
T=tools/hosttest/modeMedia_test
OUT="$T/build"
SHIM=tools/hosttest/pxLayer_test/include
PXF=firmware/components/sw/pixel
mkdir -p "$OUT"

"$CC" -std=c17 -Wall -Wextra -Werror -O1 \
    -DCONFIG_NETCORE_CONTENT=1 \
    -I"firmware/components/tasks/render_task/include" \
    -I"firmware/components/sw/pixel/include" \
    -I"$SHIM" \
    "$T/sched_test.c" \
    "firmware/components/tasks/render_task/nc_mode_media.c" \
    -o "$OUT/modeMedia_test"
"$OUT/modeMedia_test"

"$CC" -std=c17 -Wall -Wextra -Werror -O1 -D_POSIX_C_SOURCE=200809L \
    -I"$PXF/include" -I"firmware/components/sw/player/include" -I"$SHIM" \
    -I"firmware/components/sys/cache/include" \
    "$PXF/asset/nc_px_json.c" \
    "$PXF/asset/nc_px_layer.c" \
    "$PXF/asset/nc_px_asset.c" \
    "$PXF/asset/nc_px_name_dict.c" \
    "$PXF/asset/nc_px_asset_scan.c" \
    "$PXF/asset/nc_px_layer_scan.c" \
    "firmware/components/sw/player/nc_media.c" \
    "firmware/components/sys/cache/nc_cache_tbl.c" \
    "$T/assets_test.c" \
    -o "$OUT/modeMedia_assets_test"
"$OUT/modeMedia_assets_test"
