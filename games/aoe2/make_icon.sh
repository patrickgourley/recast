#!/bin/sh
# AoE2's app icon (build/aoe2/icon.png): the title banner and shield from its main menu, captured from
# the Mac build (in a window for a few seconds: the game can't draw without one). Without the Mac
# build, the 48-pixel icon in its executable.
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/games/common.sh" aoe2
mkdir -p "$GAME_BUILD"
WORK="$GAME_BUILD/icon-capture"
if [ -x "$GAME_BUILD/recomp/aoe2" ]; then
  rm -rf "$WORK"; mkdir -p "$WORK"
  AOE_ARGS=NOSTARTUP "$ROOT/engines/genie/tools/drive.sh" "$WORK" 30 "wait 12000; shot menu; quit" >/dev/null 2>&1 || true
fi
if [ -f "$WORK/menu.png" ]; then
  "$PY" -c 'import sys; from PIL import Image
Image.open(sys.argv[1]).convert("RGB").crop((60, 10, 460, 410)).resize((1024, 1024), Image.LANCZOS).save(sys.argv[2])' \
    "$WORK/menu.png" "$GAME_BUILD/icon.png"
else
  "$PY" "$ROOT/recomp/exe_icon.py" "$GAME_DATA/$GAME_EXE" "$GAME_BUILD/icon.png"
fi
echo "built $GAME_BUILD/icon.png"
