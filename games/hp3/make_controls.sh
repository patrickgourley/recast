#!/bin/sh
# HP3's touch-control art: the gold-ring icon set from platform/ios/controls_art.py, with the hand
# for its "use" key (Enter, which also skips cutscenes).
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/games/common.sh" hp3
mkdir -p "$GAME_BUILD/ios"
"$PY" "$ROOT/platform/ios/controls_art.py" glyphs+use "$GAME_BUILD/ios/controls.rgba" "$GAME_BUILD/ios/controls-preview.png"
echo "built $GAME_BUILD/ios/controls.rgba"
