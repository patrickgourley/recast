#!/bin/sh
# Renders the pause menu with the native macOS build (from this checkout's game files) and cuts the
# touch-control icons out of it: build/ios/controls.rgba. Needs build/recomp/hp2native.
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
WORK="$ROOT/build/ios/controls-capture"
rm -rf "$WORK"; mkdir -p "$WORK/shots"
# Willow starts with a cutscene; by frame 1260 Harry is in control. Escape opens the menu and the
# cursor is parked over the objective text, away from the icons.
ALSOFT_DRIVERS=null HP2_DOCS="$WORK/docs" RECOMP_HEADLESS=1 REFLAUNCH_FIXEDSTEP=0.0333333 REFLAUNCH_MAXFRAMES=1282 \
  RECOMP_INPUT="1260:Escape:press,1262:Escape:release,1265:MouseX:500,1266:MouseY:700" \
  RECOMP_SHOT_DIR="$WORK/shots" RECOMP_SHOT_EVERY=1280 \
  "$ROOT/tools/runfor" 300 "$ROOT/tools/recomp/run.sh" Adv1Willow.unr > "$WORK/log.txt" 2>&1 || true
[ -f "$WORK/shots/d3d01280.bmp" ] || { echo "menu capture failed, see $WORK/log.txt" >&2; exit 1; }
sips -s format png "$WORK/shots/d3d01280.bmp" --out "$WORK/menu.png" >/dev/null
"$ROOT/build/recomp-venv/bin/python" "$ROOT/tools/ios/make_controls.py" "$WORK/menu.png" "$ROOT/build/ios/controls.rgba" "$ROOT/build/ios/controls-preview.png"
echo "built $ROOT/build/ios/controls.rgba"
