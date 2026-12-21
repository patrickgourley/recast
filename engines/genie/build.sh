#!/bin/sh
# Builds a Genie engine game (Age of Empires, Age of Empires II) for recast: the game's executable
# recompiled to C by engines/genie/recomp.py, with the engine's own runtime (engines/genie/runtime).
# Usage: engines/genie/build.sh <game> <mac | iphoneos | iphonesimulator | android> [object folder]
#   mac: also build/<game>/recomp/<game>, the game on its own with recast's runtime (platform/mac/run.sh)
# Each game's details come from games/<game>/: game.conf (GENIE_DIR, GENIE_REGISTRY, VIEW_PAN),
# overrides.txt (functions the runtime replaces, by address and name) and seeds.txt (extra entry
# points); check_exe.py checks the executable is the one game.conf names (EXE_BUILD). The engine is pre-linked into one object, <object folder>/genie.o, exporting only
# <game>_run, so several games' runtimes and recast's (all have a dispatch(), a guest memory, ...) can
# share one binary; next to it goes game_info.o, the game's entry in recast's list of games.
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/games/common.sh" "$1"
KIND="${2:-mac}"
ENG="$ROOT/engines/genie"
GDIR="$ROOT/games/$GAME_ID"
GEN="$GAME_BUILD/gen"
case "$KIND" in
  mac) OBJ="${3:-$GAME_BUILD/recomp/obj}"; CC="clang"; SDL_CFLAGS="$(pkg-config --cflags sdl3)"
    PLATFORM_SRCS="$ENG/runtime/apple/* $ENG/runtime/platform_macos.c" ;;
  iphoneos|iphonesimulator)
    TARGET=arm64-apple-ios17.0; [ "$KIND" = iphonesimulator ] && TARGET=arm64-apple-ios17.0-simulator
    OBJ="${3:?object folder}"; CC="xcrun --sdk $KIND clang -target $TARGET -isysroot $(xcrun --sdk $KIND --show-sdk-path)"
    SDL_CFLAGS="-I$ROOT/build/deps/ios-$KIND/include"; PLATFORM_SRCS="$ENG/runtime/apple/* $ENG/runtime/ios/platform_ios.m" ;;
  android)
    . "$ROOT/platform/android/ndk.sh"
    OBJ="${3:?object folder}"; CC="$NDK_CC"
    SDL_CFLAGS="-I$ROOT/build/deps/android$ABI_SUFFIX/include -I$ROOT/build/deps/stb"; PLATFORM_SRCS="$ENG/runtime/android/*" ;;
  *) echo "usage: $0 <game> <mac | iphoneos | iphonesimulator | android> [object folder]" >&2; exit 2 ;;
esac
EXE="$GAME_DATA/$GAME_EXE"
[ -f "$EXE" ] || { echo "no $EXE: set up gamedata/$GAME_ID first" >&2; exit 1; }
python3 -I "$ENG/check_exe.py" "$EXE" "$EXE_BUILD" "$EXE_RELEASE"

# The recompiled game: C generated from the executable, regenerated when any of its inputs change.
if [ ! -f "$GEN/table.c" ] || [ "$EXE" -nt "$GEN/table.c" ] || [ "$ENG/recomp.py" -nt "$GEN/table.c" ] \
   || [ "$GDIR/seeds.txt" -nt "$GEN/table.c" ] || [ "$GDIR/overrides.txt" -nt "$GEN/table.c" ]; then
  rm -rf "$GEN" "$OBJ/genie-parts"; mkdir -p "$GEN"
  "$PY" "$ENG/recomp.py" "$EXE" -o "$GEN" --seeds "$GDIR/seeds.txt" --overrides "$GDIR/overrides.txt"
fi

# The game's details for the runtime (runtime/runtime.h includes it).
c_str() { printf '"%s"' "$(printf '%s' "$1" | sed -e 's/\\/\\\\/g' -e 's/"/\\"/g')"; }
{
  printf '#pragma once\n'
  printf '#define GENIE_GAME_ID %s\n' "$(c_str "$GAME_ID")"
  printf '#define GENIE_ENTRY %s_run\n' "$GAME_ID"
  printf '#define GENIE_TAG %s\n' "$(c_str "[$GAME_ID] ")"
  printf '#define GENIE_TITLE %s\n' "$(c_str "$GAME_TITLE")"
  printf '#define GENIE_EXE %s\n' "$(c_str "$GAME_EXE")"
  printf '#define GENIE_DIR %s\n' "$(c_str "$GENIE_DIR")"
  printf '#define GENIE_REGISTRY %s\n' "$(c_str "$GENIE_REGISTRY")"
  sed 's/#.*//' "$GDIR/overrides.txt" | while read -r addr name; do
    [ -n "$name" ] && printf '#define GENIE_HLE_%s f_%08x\n' "$name" "0x$addr"
  done
  if [ -n "${VIEW_PAN:-}" ]; then
    set -- $VIEW_PAN
    printf '#define GAME_OBJECT %su\n#define GET_PLAYER %su\n#define SET_VIEW_LOC %su\n#define VIEW_X %su\n#define VIEW_Y %su\n' "$1" "$2" "$3" "$4" "$5"
  fi
} > "$GEN/game_config.h.tmp"
cmp -s "$GEN/game_config.h.tmp" "$GEN/game_config.h" || mv "$GEN/game_config.h.tmp" "$GEN/game_config.h"
rm -f "$GEN/game_config.h.tmp"

# Compile what changed, in parallel: the generated code, then the runtime (always: it's small).
PARTS="$OBJ/genie-parts"
mkdir -p "$PARTS"
GEN_CFLAGS="-O2 -fno-strict-aliasing -fwrapv -w -I$ENG/runtime -I$GEN"
RT_CFLAGS="-O2 -g -fno-strict-aliasing -Wall -Wextra -Wno-unused-parameter -I$ENG/runtime -I$GEN $SDL_CFLAGS"
export CC GEN_CFLAGS RT_CFLAGS PARTS ENG
for f in "$GEN"/code_*.c "$GEN/table.c"; do
  o="$PARTS/gen_$(basename "$f" .c).o"
  if [ ! -f "$o" ] || [ "$f" -nt "$o" ] || [ "$ENG/runtime/cpu.h" -nt "$o" ]; then printf '%s\0' "$f"; fi
done | xargs -0 -P "$(sysctl -n hw.ncpu)" -n 1 sh -c '$CC $GEN_CFLAGS -c "$1" -o "$PARTS/gen_$(basename "$1" .c).o"' sh
rm -f "$PARTS"/rt_*.o
for f in "$ENG"/runtime/*.c "$ENG"/runtime/win32/*.c $PLATFORM_SRCS; do
  case "$f" in "$ENG"/runtime/platform_*.c) case " $PLATFORM_SRCS " in *" $f "*) ;; *) continue ;; esac ;; esac
  printf '%s\0' "$f"
done | xargs -0 -P "$(sysctl -n hw.ncpu)" -n 1 sh -c '
  name="rt_$(echo "${1#$ENG/runtime/}" | tr "/" "_")"
  case "$1" in *.m) flags="-fobjc-arc -Wno-deprecated-declarations" ;; *) flags="" ;; esac
  $CC $RT_CFLAGS $flags -c "$1" -o "$PARTS/${name%.*}.o"' sh
if [ "$KIND" = android ]; then
  $CC -r -nostdlib -o "$OBJ/genie.o" "$PARTS"/*.o
  "$NDK_BIN/llvm-objcopy" --keep-global-symbol=${GAME_ID}_run "$OBJ/genie.o"
else
  $CC -r -nostdlib -Wl,-exported_symbol,_${GAME_ID}_run -o "$OBJ/genie.o" "$PARTS"/*.o
fi

# The game's entry in recast's list of games: it brings its own runtime (GameInfo::run).
cat > "$GAME_BUILD/game_info.cpp" <<EOF
#include "game.h"
extern "C" int ${GAME_ID}_run(const char* gameDir, const char* userDir, int argc, char** argv);
static const IniSetting none[] = { { nullptr, nullptr } };
extern "C" const GameInfo game_$GAME_ID = {
  "$GAME_ID", "$GAME_TITLE", "$GAME_SHORT", "$GAME_EXE", "$CONFIG_DIR", "",
  none, none, {}, 640.0f, 480.0f, 1.0f, false, nullptr, 0, ${GAME_ID}_run,
};
EOF
CXX="$(echo "$CC" | sed 's/clang$/clang++/; s/clang /clang++ /')"
$CXX -std=c++17 -O2 -w -I"$ROOT/recomp/runtime" -c "$GAME_BUILD/game_info.cpp" -o "$OBJ/game_info.o"

if [ "$KIND" = mac ]; then
  OUT="$GAME_BUILD/recomp"
  printf '%s\n%s\n' "$OBJ/genie.o" "$OBJ/game_info.o" > "$OUT/engine_objs.txt"
  printf '#include "game.h"\nextern "C" {\nextern const GameInfo game_%s;\nconst GameInfo* const RecompGames[] = { &game_%s };\nconst unsigned RecompGameCount = 1;\n}\n' \
    "$GAME_ID" "$GAME_ID" > "$OUT/game_list.cpp"
  clang++ -std=c++17 -O2 -w -I"$ROOT/recomp/runtime" -c "$OUT/game_list.cpp" -o "$OBJ/game_list.o"
  clang++ -std=c++17 -O2 -g -I"$ROOT/recomp/runtime" -I/opt/homebrew/include -I"$ROOT/third_party/SurrealEngine/Thirdparty/openal-soft/include" \
    -c "$ROOT/recomp/runtime/runtime.cpp" -o "$OBJ/runtime.o"
  clang++ -o "$OUT/$GAME_ID" "$OBJ/genie.o" "$OBJ/game_info.o" "$OBJ/game_list.o" "$OBJ/runtime.o" -L/opt/homebrew/lib -lSDL3 -lvorbisfile -lvorbis -logg \
    "$OPENAL_MAC/libopenal.dylib" -Wl,-rpath,"$OPENAL_MAC" -Wl,-stack_size,0x20000000 -lz \
    -framework CoreText -framework CoreGraphics -framework CoreFoundation -framework AudioToolbox \
    -framework AVFoundation -framework CoreMedia -framework CoreVideo -framework Foundation
  echo "built $OUT/$GAME_ID"
fi
