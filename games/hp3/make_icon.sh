#!/bin/sh
# HP3's app icon (build/hp3/icon.png), made from its main menu, rendered by the native macOS build.
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/games/common.sh" hp3
WORK="$GAME_BUILD/icon-capture"
rm -rf "$WORK"; mkdir -p "$WORK/shots"
# With a fixed time step the intro is over and the main menu is up by frame 600.
ALSOFT_DRIVERS=null RECAST_DOCS="$WORK/docs" RECOMP_HEADLESS=1 REFLAUNCH_FIXEDSTEP=0.0333333 REFLAUNCH_MAXFRAMES=602 \
  RECOMP_SHOT_DIR="$WORK/shots" RECOMP_SHOT_EVERY=600 \
  "$ROOT/tools/runfor" 400 "$ROOT/platform/mac/run.sh" hp3 > "$WORK/log.txt" 2>&1 || true
[ -f "$WORK/shots/d3d00600.bmp" ] || { echo "main menu capture failed, see $WORK/log.txt" >&2; exit 1; }
sips -s format png "$WORK/shots/d3d00600.bmp" --out "$WORK/menu.png" >/dev/null
"$PY" "$ROOT/games/hp3/make_icon.py" "$WORK/menu.png" "$GAME_BUILD/icon.png"
echo "built $GAME_BUILD/icon.png"
