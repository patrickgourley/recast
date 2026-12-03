#!/bin/sh
# HP1's touch-control art: the gold-ring icon set from platform/ios/controls_art.py.
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/games/common.sh" hp1
mkdir -p "$GAME_BUILD/ios"
"$PY" "$ROOT/platform/ios/controls_art.py" glyphs "$GAME_BUILD/ios/controls.rgba" "$GAME_BUILD/ios/controls-preview.png"
echo "built $GAME_BUILD/ios/controls.rgba"
