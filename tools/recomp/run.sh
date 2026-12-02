#!/bin/sh
# Runs the natively recompiled HP2 engine. Arguments go to the game (e.g. a map URL).
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
DOCS="${HP2_DOCS:-$ROOT/build/recomp-docs}"
"$ROOT/tools/recomp/prepare_ini.sh" "$DOCS" "$ROOT/gamedata/hp2"
export RECOMP_GAME="$ROOT/gamedata/hp2" RECOMP_DOCS="$DOCS/" RECOMP_EXE="$ROOT/build/reflaunch/Game.exe" REFLAUNCH_NO_WINDOW=1 REFLAUNCH_SAVE0="C:\\users\\Player\\My Documents\\Harry Potter II\\Save\\Save0.usa"
exec "$ROOT/build/recomp/hp2native" "$@"
