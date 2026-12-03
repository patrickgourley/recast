#!/bin/sh
# Record a map on the port (and on the original unless its trace exists) and diff the two.
# Usage: tools/compare.sh <Map> [frames] [--ref]   (--ref re-records the original)
# Extra environment (UE1PAD_INPUT etc.) passes through to the port run.
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
MAP="$1"; FRAMES="${2:-3000}"; NAME=$(echo "$MAP" | tr 'A-Z' 'a-z')
TRACES="$ROOT/build/traces"; mkdir -p "$TRACES"
if [ ! -f "$TRACES/ref_$NAME.txt" ] || [ "$3" = "--ref" ]; then
  REFLAUNCH_MAXFRAMES="$FRAMES" REFLAUNCH_FIXEDSTEP=0.0333333 \
  REFLAUNCH_INPUT="$UE1PAD_INPUT" REFLAUNCH_TRACE="Z:$(echo "$TRACES/ref_$NAME.txt" | tr '/' '\\')" \
    "$ROOT/launcher/run_wine.sh" hp2 "$MAP.unr" > "$ROOT/build/ref_$NAME.log" 2>&1 &
  REFPID=$!
fi
SECS=$(( FRAMES / 45 + 15 ))
UE1PAD_HEADLESS=1 UE1PAD_FIXEDSTEP=0.0333333 UE1PAD_STATE_TRACE="$TRACES/port_$NAME.txt" \
  "$ROOT/tools/runfor" "$SECS" "$ROOT/build/macos/SurrealEngine.app/Contents/MacOS/SurrealEngine" \
  --direct --url="$MAP.unr" "$ROOT/gamedata/hp2" > "$ROOT/build/port_$NAME.log" 2>&1 || true
[ -n "$REFPID" ] && wait "$REFPID"
python3 "$ROOT/tools/statediff.py" "$TRACES/ref_$NAME.txt" "$TRACES/port_$NAME.txt" --anims --max 400 > "$ROOT/build/diff_$NAME.txt"
echo "diff: $ROOT/build/diff_$NAME.txt ($(grep -c '' "$ROOT/build/diff_$NAME.txt") lines)"
