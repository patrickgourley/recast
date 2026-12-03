#!/bin/sh
# One command from a game disc to its Mac app and its iPhone/iPad app.
# Usage: ./build.sh <game> <disc image | mounted disc folder> [--mac-only]
#   games: hp1 (Philosopher's Stone), hp2 (Chamber of Secrets)
# The disc is only read the first time; after that the game files in gamedata/<game> are reused.
set -e
ROOT="$(cd "$(dirname "$0")" && pwd)"
cd "$ROOT"
DISC=""; MAC_ONLY=0; GAME=""
for a in "$@"; do
  case "$a" in
    --mac-only) MAC_ONLY=1 ;;
    *) if [ -z "$GAME" ]; then GAME="$a"; else DISC="$a"; fi ;;
  esac
done
. "$ROOT/games/common.sh" "$GAME"

missing=""
for p in llvm lld cmake ninja sdl3 libvorbis unshield; do
  [ -d "/opt/homebrew/opt/$p" ] || missing="$missing $p"
done
[ -z "$missing" ] || { echo "missing Homebrew packages, run: brew install$missing" >&2; exit 1; }
if [ "$MAC_ONLY" = 0 ] && ! xcrun --sdk iphoneos --show-sdk-path >/dev/null 2>&1; then
  echo "the iPhone/iPad build needs Xcode (the Command Line Tools alone aren't enough); use --mac-only without it" >&2; exit 1
fi

step() { printf '\n== %s\n' "$1"; }

if [ ! -f "$GAME_DATA/System/Core.dll" ]; then
  [ -n "$DISC" ] || { echo "usage: $0 $GAME_ID <disc image | mounted disc folder> [--mac-only]" >&2; exit 2; }
  step "Extracting the game from $DISC"
  "$ROOT/games/$GAME_ID/extract.sh" "$DISC" "$GAME_DATA"
fi

if [ ! -x "$PY" ]; then
  step "Python tools"
  python3 -m venv build/recomp-venv
  "$PY" -m pip install -q capstone pillow
fi

if [ ! -f "$OPENAL_MAC/libopenal.dylib" ]; then
  step "OpenAL Soft"
  tools/fetch_surrealengine.sh
  cmake -S third_party/SurrealEngine/Thirdparty/openal-soft -B "$OPENAL_MAC" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release -DALSOFT_UTILS=OFF -DALSOFT_EXAMPLES=OFF -DALSOFT_TESTS=OFF -DALSOFT_INSTALL=OFF
  cmake --build "$OPENAL_MAC"
fi

step "Launcher"
launcher/build.sh "$GAME_ID"
step "Recompiling the engine (a few minutes the first time)"
recomp/build.sh "$GAME_ID"
step "Mac app"
platform/mac/make_app.sh "$GAME_ID"

if [ "$MAC_ONLY" = 0 ]; then
  step "iPhone and iPad app"
  platform/ios/build_ios.sh "$GAME_ID" device
fi

step "Done"
echo "Mac:         $GAME_BUILD/$GAME_TITLE.app"
[ "$MAC_ONLY" = 1 ] || echo "iPhone/iPad: $GAME_BUILD/$GAME_ID.ipa (install with Sideloadly or AltStore)"
