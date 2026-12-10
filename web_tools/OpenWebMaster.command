#!/bin/bash
# ESP WebMaster — 一鍵開啟（macOS 雙擊即用，唔使批准）
#
# 位置：web_tools/OpenWebMaster.command
# 同 WebMaster.command 嘅分別：本檔**唔經 web.sh／launch.py**，直接用 repo 內
# 已經裝好 deps 嘅 .venv，所以唔會 pip install、唔會問網絡／寫檔權限，秒開。
#
#   - 伺服器已經跑住（127.0.0.1:8011）→ 只係開頁
#   - 未跑 → 起 server（--no-open，log 去 /tmp/espwm.log）再開頁
set -u

ROOT="$(cd "$(dirname "$0")/.." && pwd)"   # 本檔喺 web_tools/ → 上一層就係 repo 根
PY="$ROOT/web_tools/webmaster/.venv/bin/python"
RUN="$ROOT/web_tools/webmaster/run.py"
URL="http://127.0.0.1:8011/"
LOG="/tmp/espwm.log"

if curl -sf -o /dev/null --max-time 1 "$URL"; then
    echo "WebMaster 已經喺 $URL 跑住，直接開頁。"
    open "$URL"
    exit 0
fi

echo "起 WebMaster（log: $LOG）…"
nohup "$PY" "$RUN" --no-open >"$LOG" 2>&1 &

for _ in $(seq 1 60); do
    sleep 0.25
    curl -sf -o /dev/null --max-time 1 "$URL" && break
done

if curl -sf -o /dev/null --max-time 1 "$URL"; then
    open "$URL"
    echo "已開 $URL"
else
    echo "⚠ $URL 未起返（port 可能被佔用，settings.json 嘅 auto_port 會跳下一個）。log 尾："
    tail -5 "$LOG"
    exit 1
fi
