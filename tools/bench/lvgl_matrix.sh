#!/bin/bash
# LVGL 顯示方案矩陣量測：改 tune header／sdkconfig → build → OTA → 量測 → 記錄
set -u
cd "$(dirname "$0")/../.." || exit 1
TUNE=firmware/components/tasks/lvgl_task/include/nc_lvgl_tune.h
DEF=ports/project/S3/ESP32-S3-Control-Panel-F-ModeTest/sdkconfig.defaults
BIN=artifacts/ESP32-S3-Control-Panel-F__ESP32-S3-Control-Panel-F-ModeTest.bin
OUT=/tmp/lvgl_bench_results.jsonl
: > $OUT

kill_wm() { lsof -ti :8011 2>/dev/null | xargs -r kill 2>/dev/null; sleep 1; }
build() {
  IDF_PATH=$HOME/esp/esp-idf python3 make.py build ESP32-S3-Control-Panel-F \
      --project ESP32-S3-Control-Panel-F-ModeTest --no-doctor >/tmp/bench_build.log 2>&1 || { echo "BUILD FAIL $1"; tail -5 /tmp/bench_build.log; return 1; }
}
flash() {
  kill_wm
  python3 tools/ota.py --port /dev/cu.usbmodem1401 --addr 0x9830 "$BIN" >/tmp/bench_ota.log 2>&1 || { echo "OTA FAIL"; tail -3 /tmp/bench_ota.log; return 1; }
  sleep 9
}
run_case() {
  local name="$1"
  echo "=== $name ==="
  build "$name" || return 1
  flash || return 1
  local r
  r=$(python3 /tmp/lvgl_bench.py 3.0)
  echo "$r"
  python3 - "$name" "$r" <<'PY'
import json,sys
name, raw = sys.argv[1], sys.argv[2]
try: d=json.loads(raw)
except Exception: d={'err':'parse','raw':raw[:120]}
d['case']=name
open('/tmp/lvgl_bench_results.jsonl','a').write(json.dumps(d,ensure_ascii=False)+'\n')
PY
}
set_tune() { # $1=full $2=lines
  python3 - <<PY
import re
p='$TUNE'; s=open(p,encoding='utf-8').read()
s=re.sub(r'#define NC_LVGL_FULL_MODE \d+', '#define NC_LVGL_FULL_MODE $1', s)
s=re.sub(r'#define NC_LVGL_SCRATCH_LINES \d+', '#define NC_LVGL_SCRATCH_LINES $2', s)
open(p,'w',encoding='utf-8').write(s)
PY
}
set_units() { # $1=1|2
  python3 - <<PY
import re
p='$DEF'; s=open(p,encoding='utf-8').read()
s=re.sub(r'CONFIG_LV_DRAW_SW_DRAW_UNIT_CNT=\d+', 'CONFIG_LV_DRAW_SW_DRAW_UNIT_CNT=$1', s)
open(p,'w',encoding='utf-8').write(s)
PY
  rm -f artifacts/build/S3_ESP32-S3-Control-Panel-F__ESP32-S3-Control-Panel-F-ModeTest/sdkconfig
}

set_units 2
set_tune 0 24;  run_case "partial_scratch24_u2"
set_tune 0 60;  run_case "partial_scratch60_u2"
set_tune 0 240; run_case "partial_scratch240_u2"
set_tune 1 24;  run_case "full_wholepage_u2"
set_units 1
set_tune 0 24;  run_case "partial_scratch24_u1"
set_tune 1 24;  run_case "full_wholepage_u1"

# 還原量產設定（partial scratch24、2 draw units）
set_units 2
set_tune 0 24
build restore && flash
kill_wm
echo "=== RESULTS ==="
cat $OUT
