#!/usr/bin/env bash
# playerComp_test — player compositor 核心（nc_player_comp.c）host test
set -euo pipefail
cd "$(dirname "$0")/../../.."

CC=${CC:-cc}
T=tools/hosttest/playerComp_test
OUT="$T/build"
mkdir -p "$OUT"

"$CC" -std=c17 -Wall -Wextra -Werror -O1 \
    -I"firmware/components/tasks/player_mix_task/include" \
    "$T/comp_test.c" \
    "firmware/components/tasks/player_mix_task/nc_player_comp.c" \
    -o "$OUT/playerComp_test"
"$OUT/playerComp_test"
