#!/bin/sh
# Runs a game's native build from the checkout. Usage: run.sh <game> [game arguments, e.g. a map]
# Settings and saves go to build/<game>/docs (RECAST_DOCS overrides it).
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/games/common.sh" "$1"
shift
mkdir -p "$GAME_DOCS"
export RECOMP_GAME="$GAME_DATA" RECOMP_DOCS="$GAME_DOCS/" RECOMP_EXE="$LAUNCHER_EXE" REFLAUNCH_NO_WINDOW=1
exec "$GAME_BUILD/recomp/$GAME_ID" "$@"
