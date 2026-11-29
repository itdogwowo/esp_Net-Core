#!/usr/bin/env bash
# lab gate：firmware 只放產品；測試／實驗一律住 modules/lab。
# 用法：bash tools/lab_gate.sh   （CI／pre-commit 可叫）
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
bad=0
while IFS= read -r d; do
    echo "lab gate：firmware 內有測試組件 → $d（應搬去 modules/lab/components/）"
    bad=1
done < <(find "$ROOT/firmware/components" -maxdepth 2 -type d -name 'test_*' 2>/dev/null)
if [ -d "$ROOT/firmware/components/bench" ]; then
    echo "lab gate：firmware/components/bench 仍然存在（應搬去 modules/lab/components/）"
    bad=1
fi
if [ "$bad" -ne 0 ]; then
    echo "lab gate FAIL"
    exit 1
fi
echo "lab gate OK（firmware 冇測試／實驗組件）"
