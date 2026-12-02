#!/bin/sh
# Runs the reference launcher under the extracted CrossOver Wine engine.
# Usage: run.sh [launcher args...]   (e.g. maxframes=600 fixedstep=0.0333333)
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
WINE="$ROOT/build/wine/wswine.bundle"
export DYLD_FALLBACK_LIBRARY_PATH="$ROOT/build/openal-x86:$HOME/Library/Application Support/Kegworks/Wrapper/Wineskin-3.1.7_2.app/Contents/Frameworks:$WINE/lib64:$WINE/lib32on64"
export WINEPREFIX="$ROOT/build/wineprefix"
export WINEDLLOVERRIDES="${WINEDLLOVERRIDES:-openal32=b}"
export WINEDEBUG="${WINEDEBUG:--all}"
cd "$ROOT/build/refgame/System"
exec "$WINE/bin/wine" "$ROOT/build/refgame/System/Game.exe" "$@"
