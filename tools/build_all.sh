#!/bin/sh
# One command from your Harry Potter and the Chamber of Secrets disc to the Mac app and the iPhone/iPad app.
# Usage: tools/build_all.sh <disc.iso | mounted disc folder> [--mac-only]
# The disc is only read the first time; after that the game files in gamedata/hp2 are reused.
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
DISC=""; MAC_ONLY=0
for a in "$@"; do
  case "$a" in
    --mac-only) MAC_ONLY=1 ;;
    *) DISC="$a" ;;
  esac
done

missing=""
for p in llvm lld cmake ninja sdl3 libvorbis unshield; do
  [ -d "/opt/homebrew/opt/$p" ] || missing="$missing $p"
done
[ -z "$missing" ] || { echo "missing Homebrew packages, run: brew install$missing" >&2; exit 1; }
if [ "$MAC_ONLY" = 0 ] && ! xcrun --sdk iphoneos --show-sdk-path >/dev/null 2>&1; then
  echo "the iPhone/iPad build needs Xcode (the Command Line Tools alone aren't enough); use --mac-only without it" >&2; exit 1
fi

step() { printf '\n== %s\n' "$1"; }

if [ ! -f gamedata/hp2/System/Core.dll ]; then
  [ -n "$DISC" ] || { echo "usage: $0 <disc.iso | mounted disc folder> [--mac-only]" >&2; exit 2; }
  step "Extracting the game from $DISC"
  tools/extract_game.sh "$DISC" gamedata/hp2
fi

if [ ! -x build/recomp-venv/bin/python ]; then
  step "Python tools"
  python3 -m venv build/recomp-venv
  build/recomp-venv/bin/pip install -q capstone pillow
fi

if [ ! -f build/macos/Thirdparty/openal-soft/libopenal.dylib ]; then
  step "OpenAL Soft"
  tools/fetch_surrealengine.sh
  if [ -f build/macos/CMakeCache.txt ]; then
    cmake --build build/macos --target OpenAL
  else
    cmake -S third_party/SurrealEngine/Thirdparty/openal-soft -B build/macos/Thirdparty/openal-soft -G Ninja \
      -DCMAKE_BUILD_TYPE=Release -DALSOFT_UTILS=OFF -DALSOFT_EXAMPLES=OFF -DALSOFT_TESTS=OFF -DALSOFT_INSTALL=OFF
    cmake --build build/macos/Thirdparty/openal-soft
  fi
fi

step "Launcher"
tools/reflaunch/build.sh
step "Recompiling the engine (a few minutes the first time)"
tools/recomp/build.sh
step "Mac app"
tools/recomp/make_app.sh

if [ "$MAC_ONLY" = 0 ]; then
  step "iPhone and iPad app"
  tools/ios/build_ios.sh device
fi

step "Done"
echo "Mac:  $ROOT/build/Harry Potter and the Chamber of Secrets.app"
[ "$MAC_ONLY" = 1 ] || echo "iPhone/iPad: $ROOT/build/ios/HP2-unsigned.ipa (install with Sideloadly or AltStore)"
