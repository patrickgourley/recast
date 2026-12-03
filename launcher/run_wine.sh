#!/bin/sh
# Runs a game's launcher and original engine under the extracted CrossOver Wine engine, as a
# reference for the recompiled build. Usage: run_wine.sh <game> [launcher args...]
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
. "$ROOT/games/common.sh" "$1"
shift
WINE="$ROOT/build/wine/wswine.bundle"
export DYLD_FALLBACK_LIBRARY_PATH="$ROOT/build/openal-x86:$HOME/Library/Application Support/Kegworks/Wrapper/Wineskin-3.1.7_2.app/Contents/Frameworks:$WINE/lib64:$WINE/lib32on64"
export WINEPREFIX="$ROOT/build/wineprefix"
export WINEDLLOVERRIDES="${WINEDLLOVERRIDES:-openal32=b}"
export WINEDEBUG="${WINEDEBUG:--all}"
cd "$GAME_BUILD/refgame/System"
exec "$WINE/bin/wine" "$GAME_BUILD/refgame/System/$GAME_EXE" "$@"
