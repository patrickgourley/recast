#!/bin/sh
# One command from game discs to Mac, iPhone/iPad and Android apps.
# Usage: ./build.sh [--mac] [--ios] [--android] [--separate] <game> [disc] [<game> [disc] ...]
#   games:      hp1 (Philosopher's/Sorcerer's Stone), hp2 (Chamber of Secrets), hp3 (Prisoner of Azkaban),
#               aoe1 (Age of Empires), aoe1ror (The Rise of Rome), aoe2 (Age of Empires II: The Age of Kings),
#               all from the Age of Empires Collector's Edition DVD
#   disc:       a disc image (ISO, or a raw BIN/IMG) or mounted disc folder; only needed the first time,
#               after which the game files in gamedata/<game> are reused
#   --mac, --ios, --android: only those platforms' apps (any combination); without any, every platform
#               whose tools are installed. Android builds the Age of Empires games only, for now
#   --separate: with several games, an app for each instead of one app that starts with a game picker
# Examples:
#   ./build.sh hp1 ~/Downloads/hp1.img                  # HP1 for Mac and iPhone/iPad
#   ./build.sh --ios hp1 ~/hp1.img hp3 ~/hp3.iso         # one iPhone/iPad app with both
#   ./build.sh hp1 hp2 hp3                               # all three (already extracted) in one app each
set -e
ROOT="$(cd "$(dirname "$0")" && pwd)"
cd "$ROOT"
MAC=0; IOS=0; ANDROID=0; CHOSEN=0; SEPARATE=0; GAMES=""; DISCS=""
usage() { sed -n '2,15p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2; }
engine() { (. "$ROOT/games/$1/game.conf"; echo "${ENGINE:-unreal}"); }
for a in "$@"; do
  case "$a" in
    --mac|--mac-only) MAC=1; CHOSEN=1 ;;
    --ios) IOS=1; CHOSEN=1 ;;
    --android) ANDROID=1; CHOSEN=1 ;;
    --separate) SEPARATE=1 ;;
    -h|--help) usage ;;
    -*) echo "unknown option $a" >&2; usage ;;
    *)
      if [ -f "$ROOT/games/$a/game.conf" ]; then GAMES="$GAMES $a"
      elif [ -n "$GAMES" ]; then DISCS="$DISCS
${GAMES##* }=$a"
      else echo "unknown game '$a'; available: $(cd games && ls -d */ | tr -d / | tr '\n' ' ')" >&2; exit 2
      fi ;;
  esac
done
[ -n "$GAMES" ] || usage
android_sdk() { (. "$ROOT/platform/android/ndk.sh") >/dev/null 2>&1; }
if [ "$CHOSEN" = 0 ]; then
  MAC=1
  xcrun --sdk iphoneos --show-sdk-path >/dev/null 2>&1 && IOS=1
  android_sdk && ANDROID=1
fi
disc_for() { echo "$DISCS" | awk -F= -v g="$1" '$1 == g { sub(/^[^=]*=/, ""); print; exit }'; }

missing=""
for p in llvm lld cmake ninja sdl3 libvorbis unshield; do
  [ -d "/opt/homebrew/opt/$p" ] || missing="$missing $p"
done
[ -z "$missing" ] || { echo "missing Homebrew packages, run: brew install$missing" >&2; exit 1; }
if [ "$IOS" = 1 ] && ! xcrun --sdk iphoneos --show-sdk-path >/dev/null 2>&1; then
  echo "the iPhone/iPad build needs Xcode (the Command Line Tools alone aren't enough); use --mac without it" >&2; exit 1
fi
if [ "$ANDROID" = 1 ] && ! android_sdk; then
  echo "the Android build needs the Android SDK, NDK and a platform (see the README); leave out --android without them" >&2; exit 1
fi

step() { printf '\n== %s\n' "$1"; }
PY="$ROOT/build/recomp-venv/bin/python"
OPENAL_MAC="$ROOT/build/deps/openal-mac"

for g in $GAMES; do
  [ -n "$(ls -A "$ROOT/gamedata/$g" 2>/dev/null)" ] && continue
  disc="$(disc_for "$g")"
  [ -n "$disc" ] || { echo "$g hasn't been extracted yet: give its disc after it, e.g. ./build.sh $g /path/to/disc.iso" >&2; exit 2; }
  step "Extracting $g from $disc"
  "$ROOT/games/$g/extract.sh" "$disc" "$ROOT/gamedata/$g"
done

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

for g in $GAMES; do
  case "$(engine "$g")" in
    genie)
      # Its own engine; the iPhone/iPad build compiles it for iOS itself.
      if [ "$MAC" = 1 ]; then
        step "$g: recompiling the engine (a few minutes the first time)"
        engines/genie/build.sh "$g" mac
      fi ;;
    *)
      step "$g: launcher"
      launcher/build.sh "$g"
      step "$g: recompiling the engine (a few minutes the first time)"
      recomp/build.sh "$g" ;;
  esac
done

# One app per game, or one for all of them.
set -- $GAMES
if [ $# -eq 1 ] || [ "$SEPARATE" = 1 ]; then BUNDLES="$GAMES"; else BUNDLES="$(echo $GAMES | tr ' ' ',')"; fi
OUTPUTS=""
for b in $BUNDLES; do
  if [ "$MAC" = 1 ]; then
    step "Mac app ($b)"
    out="$(platform/mac/make_app.sh "$b")" || exit 1
    OUTPUTS="$OUTPUTS
Mac:         $(echo "$out" | tail -1 | sed 's/^built //')"
  fi
  if [ "$IOS" = 1 ]; then
    step "iPhone and iPad app ($b)"
    out="$(platform/ios/build_ios.sh "$b" device)" || exit 1
    OUTPUTS="$OUTPUTS
iPhone/iPad: $(echo "$out" | tail -1 | sed 's/^built //') (install with Sideloadly or AltStore)"
  fi
  if [ "$ANDROID" = 1 ]; then
    # Only the games Android builds yet (the Genie engine's); the rest are left out of its app.
    supported=""; skipped=""
    for g in $(echo "$b" | tr ',' ' '); do
      if [ "$(engine "$g")" = genie ]; then supported="$supported,$g"; else skipped="$skipped $g"; fi
    done
    [ -z "$skipped" ] || echo "Android: leaving out$skipped (their engine isn't on Android yet)" >&2
    if [ -n "$supported" ]; then
      supported="${supported#,}"
      step "Android app ($supported)"
      out="$(platform/android/build_android.sh "$supported")" || exit 1
      case "$supported" in
        *,*) app=local.recast.app ;;
        *) app="$(. "$ROOT/games/common.sh" "$supported"; echo "$BUNDLE_ID")" ;;
      esac
      OUTPUTS="$OUTPUTS
Android:     $(echo "$out" | tail -1 | sed 's/^built //') (copy each game over with platform/android/push_game.sh <game> $app)"
    fi
  fi
done

step "Done"
echo "$OUTPUTS" | sed '/^$/d'
