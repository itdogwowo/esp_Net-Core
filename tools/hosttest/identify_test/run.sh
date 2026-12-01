# 節點發現 payload（nc4_discovery.c）＋延後發射（nc4_defer.c）host 測試
#
# 唔需要板子、唔需要 IDF：
#   · 0x100D/0x100E/0x1002 編解碼 round-trip、壞長度／壞版本拒絕
#   · 抖動延遲：窗內、k 次獨立、timeout_ms=0 → 全部 0
#   · deferred ring：到期才送、用排程當下的 send 出口、depth／core 過濾
set -e
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
OUT="${TMPDIR:-/tmp}/identify_test"
cc -std=c11 -Wall -Wextra -Werror \
   -DNC4_DEFER_HOST \
   -I "$ROOT/firmware/components/sys/nc4/include" \
   -I "$ROOT/firmware/components/sys/mem/include" \
   -I "$ROOT/tools/hosttest/identify_test/stub" \
   "$ROOT/firmware/components/sys/nc4/nc4_discovery.c" \
   "$ROOT/firmware/components/sys/nc4/nc4_defer.c" \
   "$ROOT/tools/hosttest/identify_test/main.c" \
   -o "$OUT"
"$OUT"
