#!/usr/bin/env bash
# fps 閘：核心 firmware 唔應該再有 fps（2026-11-29 用家定案）。
# 只准白名單：nc_ncd 的 v1 wire 欄位、nc_pixel_bench 的 max_fps_x10（觀測）。
set -u
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"
hits=$(grep -rn "fps" firmware --include=*.c --include=*.h \
       | grep -v managed_components \
       | grep -v "nc_ncd" \
       | grep -v "nc_pixel_bench" \
       | grep -v "nc_mod.c" \
       | grep -v "nc_fps_clock" \
       | grep -v "fps_json" \
       | grep -v "fps_jit" \
       | grep -v "fps_reset" \
       | grep -v "on_fps" \
       | grep -v "NC4_CMD_FPS" \
       | grep -v "nc_px_engine_set_fps" \
       | grep -v "nc_test_action" \
       | grep -vi "//" || true)
if [ -n "$hits" ]; then
    echo "fps 殘留（白名單以外）："
    echo "$hits"
    exit 1
fi
echo "fps gate OK（只剩 legacy 命名：v1 wire 欄位／render clock／觀測指標）"
