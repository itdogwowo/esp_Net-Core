set -e
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
OUT="${TMPDIR:-/tmp}/uiWatch_test"
cc -std=c11 -Wall -Wextra -Werror \
   -I "$ROOT/firmware/components/tasks/lvgl_task/include" \
   "$ROOT/tools/hosttest/uiWatch_test/main.c" \
   -o "$OUT"
"$OUT"
