# Sourced by the build scripts after they set ROOT: loads games/<id>/game.conf and sets the paths
# for that game. Usage: . "$ROOT/games/common.sh" <game id>
GAME_ID="$1"
if [ -z "$GAME_ID" ] || [ ! -f "$ROOT/games/$GAME_ID/game.conf" ]; then
  echo "unknown game '$GAME_ID'; available: $(cd "$ROOT/games" && ls -d */ | tr -d / | tr '\n' ' ')" >&2
  exit 2
fi
. "$ROOT/games/$GAME_ID/game.conf"
GAME_DATA="$ROOT/gamedata/$GAME_ID"
GAME_BUILD="$ROOT/build/$GAME_ID"
GAME_DOCS="${RECAST_DOCS:-$GAME_BUILD/docs}"
LAUNCHER_EXE="$GAME_BUILD/launcher/$GAME_EXE"
PY="$ROOT/build/recomp-venv/bin/python"
OPENAL_MAC="$ROOT/build/deps/openal-mac"
