#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../../.."
CC=${CC:-cc}
OUT=${OUT:-/tmp/hw_action_test.out}
"$CC" -std=c17 -Wall -Wextra -Werror -O2 \
    -I firmware/components/action/hw_action/include \
    tools/hosttest/hw_action_test/main.c \
    firmware/components/action/hw_action/src/nc_hw_ctl.c \
    -o "$OUT"
"$OUT"
rm -f "$OUT"
