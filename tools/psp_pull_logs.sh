#!/bin/bash
# Pull on-device logs from the PSP memory stick into an archive folder
# hw-logs/<stamp>/ and print a parsed perf summary.
# Logs stay on the stick (append-only on device); the PC archive is the
# record. Archive name carries date+time - analysis always checks build=.
set -euo pipefail
HERE="$(cd "$(dirname "$0")/.." && pwd)"
cd "$HERE"
. tools/psp_env.sh

STAMP="$(date +%Y%m%d-%H%M%S)"
OUT="hw-logs/$STAMP"
mkdir -p "$OUT"
found=0
GAME_DIR="${PSP_GAME_DIR:-$PSP_MS_ROOT/PSP/GAME/SUPERCOW}"
for f in "$PSP_MS_ROOT"/supercow_*.log "$PSP_MS_ROOT"/supercow_*.rgba "$GAME_DIR"/supercow_*.log; do
  [ -e "$f" ] || continue
  cp -p "$f" "$OUT/"; found=1
  echo "  $f"
done
[ "$found" = 1 ] || { echo "psp_pull_logs: логов supercow_* на карте нет" >&2; exit 1; }
SAVE="$GAME_DIR/supercow_save.bin"
[ -f "$SAVE" ] && cp -p "$SAVE" "$OUT/" || true
echo "Архив: $OUT"
python3 tools/psp_perf_summary.py "$OUT"
