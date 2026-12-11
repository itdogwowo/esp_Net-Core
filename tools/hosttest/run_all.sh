#!/usr/bin/env bash
# 一次跑完所有 host 測試（不需要板子、不需要 IDF）。
#
# 用法： bash tools/hosttest/run_all.sh
#
# 每支子測試都有自己的 run.sh（Linux / WSL）；部分另有 run.bat（Windows / MSVC）。
# 全部都用 -Wall -Wextra -Werror，所以「跑得過」同時等於「冇警告」。
set -u
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
# 先確認 state key header 同 schema/state-keys.json 同步（唔同步＝直接失敗）
if ! python3 "$ROOT/tools/gen_state_keys.py" --check; then
    echo "—— state key schema 唔同步"
    exit 1
fi
# 中央示範設定（ports/presets/）：JSON 結構、schema 範圍、四層四任務
if ! python3 "$ROOT/tools/preset_check.py" --quiet; then
    echo "—— ports/presets 檢查失敗"
    exit 1
fi
# STATUS.md 係生成物：preset／schema 改過就要 --write-status，否則呢個閘門會失敗
if ! python3 "$ROOT/tools/preset_check.py" --check-status --quiet; then
    echo "—— ports/presets/STATUS.md 過期（跑 python3 tools/preset_check.py --write-status）"
    exit 1
fi
# 狀態儲存預算文件：schema／value key 改過就要 --write
if ! python3 "$ROOT/tools/state_budget.py" --check >/dev/null; then
    echo "—— docs/03_notes/state-storage-budget.md 過期（跑 python3 tools/state_budget.py --write）"
    exit 1
fi
# 中央示範 preset ↔ 硬件＋project pair：防止 project 只更新一部分
if ! python3 "$ROOT/tools/sync_preset_pairs.py" --check >/dev/null 2>&1; then
    echo "—— preset pair drift（跑 python3 tools/sync_preset_pairs.py --check 睇詳情）"
    exit 1
fi
# 面板 descriptor（ports/_panels/）：schema／命令可解析／參數長度／腳位唔准出現
if ! python3 "$ROOT/tools/panel_check.py" >/dev/null; then
    echo "—— panel descriptor 檢查失敗（跑 python3 tools/panel_check.py 睇詳情）"
    exit 1
fi
# 板子＋project 設定：tasks.json 語意（display 專案一定要有 lvgl_task＋render_task，
# 而且要會跑）。2026-12-10 真板撞到缺席 render_task 被自動補 level=-1 → 螢幕黑。
if ! python3 "$ROOT/tools/board.py" check >/dev/null 2>&1; then
    echo "—— ports 板子／project 檢查失敗（跑 python3 tools/board.py check 睇詳情）"
    exit 1
fi
# UI 設計（ui_design/）：JSON 結構／幾何／token／字型覆蓋／action／binding
if ! python3 "$ROOT/tools/ui_spec.py" check >/dev/null; then
    echo "—— ui_design 檢查失敗（跑 python3 tools/ui_spec.py check 睇詳情）"
    exit 1
fi
# 設計基線：改過設計就要重跑 `python3 tools/ui_spec.py baseline`
if ! python3 "$ROOT/tools/ui_spec.py" check-baseline >/dev/null; then
    echo "—— ui_design baseline 漂移（確認改動後跑 python3 tools/ui_spec.py baseline）"
    exit 1
fi
TESTS="cfg_test cfgstruct_test panel_test tft_test i80_backend_test disp_stage_test enc_test ncd_test task_test router_test link_test mod_test pluginUnified_test nce_test status_test hub_test plan_test buf_test portgen_test ncm_test pixel_test pxEngine_test pxAsset_test nameDict_test pxProgram_test pxLayer_test pxShow_test pxScan_test catalog_test modecat_test pxLayout_test stateBlob_test stateFiles_test stateFile_test stateSchema_test stateStore_test ncStore_test ncManif_test fpsclock_test identify_test sched_test hw_action_test"
fail=0
for t in $TESTS; do
    printf '%-12s ' "$t"
    rm -rf "$ROOT/tools/hosttest/$t/build"   # 強制重建：避免舊 binary 遮住 header 改動
    log="${TMPDIR:-/tmp}/hosttest_$t.log"
    if bash "$ROOT/tools/hosttest/$t/run.sh" >"$log" 2>&1; then
        echo OK
    else
        echo "FAIL"
        tail -20 "$log"
        fail=$((fail + 1))
    fi
done
if [ "$fail" -ne 0 ]; then
    echo "—— $fail 支測試失敗"
    exit 1
fi
echo "—— 全部通過"
