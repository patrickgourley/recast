#!/bin/sh
# Headless benchmark: frames/second of a game's native build over a fixed run.
# Usage: bench.sh <game> <map> [frames]
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/games/common.sh" "$1"
MAP="${2:-$NEW_GAME_MAP}"
FRAMES="${3:-2400}"
LOG="$GAME_BUILD/bench.log"
start=$(perl -MTime::HiRes=time -e 'printf "%.3f", time')
RECOMP_HEADLESS=1 RECOMP_FPS=1 REFLAUNCH_FIXEDSTEP=0.0333333 REFLAUNCH_MAXFRAMES="$FRAMES" \
  "$ROOT/tools/runfor" 600 "$ROOT/platform/mac/run.sh" "$GAME_ID" "$MAP" > "$LOG" 2>&1
end=$(perl -MTime::HiRes=time -e 'printf "%.3f", time')
grep -a "fps" "$LOG" | awk '{gsub("recomp: ",""); s+=$1; n++} END{ if (n) printf "average %.1f fps over %d samples\n", s/n, n}'
echo "wall $(echo "$end - $start" | bc) s for $FRAMES frames"
