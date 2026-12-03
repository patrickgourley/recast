#!/bin/sh
# Renders HP2's pause menu with the native macOS build and cuts the touch-control icons out of it:
# build/hp2/ios/controls.rgba. Needs build/hp2/recomp/hp2.
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/games/common.sh" hp2
WORK="$GAME_BUILD/ios/controls-capture"
rm -rf "$WORK"; mkdir -p "$WORK/shots"
# Willow starts with a cutscene; by frame 1260 Harry is in control. Escape opens the menu and the
# cursor is parked over the objective text, away from the icons.
ALSOFT_DRIVERS=null RECAST_DOCS="$WORK/docs" RECOMP_HEADLESS=1 REFLAUNCH_FIXEDSTEP=0.0333333 REFLAUNCH_MAXFRAMES=1282 \
  RECOMP_INPUT="1260:Escape:press,1262:Escape:release,1265:MouseX:500,1266:MouseY:700" \
  RECOMP_SHOT_DIR="$WORK/shots" RECOMP_SHOT_EVERY=1280 \
  "$ROOT/tools/runfor" 300 "$ROOT/platform/mac/run.sh" hp2 Adv1Willow.unr > "$WORK/log.txt" 2>&1 || true
[ -f "$WORK/shots/d3d01280.bmp" ] || { echo "menu capture failed, see $WORK/log.txt" >&2; exit 1; }
sips -s format png "$WORK/shots/d3d01280.bmp" --out "$WORK/menu.png" >/dev/null
"$PY" "$ROOT/games/hp2/make_controls.py" "$WORK/menu.png" "$GAME_BUILD/ios/controls.rgba" "$GAME_BUILD/ios/controls-preview.png"
echo "built $GAME_BUILD/ios/controls.rgba"
