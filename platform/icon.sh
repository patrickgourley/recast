#!/bin/sh
# Makes build/<game>/icon.png: from the game's own games/<id>/make_icon.sh when it has one, else the
# icon in its retail executable. Usage: platform/icon.sh <game>
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
. "$ROOT/games/common.sh" "$1"
[ -f "$GAME_BUILD/icon.png" ] && exit 0
mkdir -p "$GAME_BUILD"
if [ -x "$ROOT/games/$GAME_ID/make_icon.sh" ]; then
  "$ROOT/games/$GAME_ID/make_icon.sh"
else
  "$PY" "$ROOT/recomp/exe_icon.py" "$GAME_DATA/System/$GAME_EXE" "$GAME_BUILD/icon.png"
fi
