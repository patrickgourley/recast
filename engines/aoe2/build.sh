#!/bin/sh
# Builds Age of Empires II's engine (its own recompiler and runtime, in engines/aoe2/) for recast.
# Usage: engines/aoe2/build.sh <game> <mac | iphoneos | iphonesimulator> [object folder]
#   mac: also build/<game>/recomp/<game>, the game on its own with recast's runtime (platform/mac/run.sh)
# The engine is pre-linked into one object, <object folder>/aoe2.o, exporting only aoe2_run, so its
# runtime and recast's (both have a dispatch(), a guest memory, ...) can share one binary; next to it
# goes game_info.o, the game's entry in recast's list of games.
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/games/common.sh" "$1"
KIND="${2:-mac}"
ENG="$ROOT/engines/aoe2"
GEN="$GAME_BUILD/gen"
case "$KIND" in
  mac) OBJ="${3:-$GAME_BUILD/recomp/obj}"; CC="clang"; SDL_CFLAGS="$(pkg-config --cflags sdl3)"; PLATFORM_SRC="$ENG/runtime/platform_macos.c" ;;
  iphoneos|iphonesimulator)
    TARGET=arm64-apple-ios17.0; [ "$KIND" = iphonesimulator ] && TARGET=arm64-apple-ios17.0-simulator
    OBJ="${3:?object folder}"; CC="xcrun --sdk $KIND clang -target $TARGET -isysroot $(xcrun --sdk $KIND --show-sdk-path)"
    SDL_CFLAGS="-I$ROOT/build/deps/ios-$KIND/include"; PLATFORM_SRC="$ENG/runtime/ios/platform_ios.m" ;;
  *) echo "usage: $0 <game> <mac | iphoneos | iphonesimulator> [object folder]" >&2; exit 2 ;;
esac
EXE="$GAME_DATA/$GAME_EXE"
[ -f "$EXE" ] || { echo "no $EXE: set up gamedata/$GAME_ID first" >&2; exit 1; }
python3 -I "$ROOT/games/aoe2/check_exe.py" "$EXE"

# The recompiled game: C generated from the executable, regenerated when either changes.
if [ ! -f "$GEN/table.c" ] || [ "$EXE" -nt "$GEN/table.c" ] || [ "$ENG/recomp.py" -nt "$GEN/table.c" ] \
   || [ "$ENG/seeds.txt" -nt "$GEN/table.c" ] || [ "$ENG/overrides.txt" -nt "$GEN/table.c" ]; then
  rm -rf "$GEN" "$OBJ/aoe2-parts"; mkdir -p "$GEN"
  "$PY" "$ENG/recomp.py" "$EXE" -o "$GEN" --seeds "$ENG/seeds.txt" --overrides "$ENG/overrides.txt"
fi

# Compile what changed, in parallel: the generated code, then the runtime.
PARTS="$OBJ/aoe2-parts"
mkdir -p "$PARTS"
GEN_CFLAGS="-O2 -fno-strict-aliasing -fwrapv -w -I$ENG/runtime -I$GEN"
RT_CFLAGS="-O2 -g -fno-strict-aliasing -Wall -Wextra -Wno-unused-parameter -I$ENG/runtime -I$GEN $SDL_CFLAGS"
export CC GEN_CFLAGS RT_CFLAGS PARTS ENG
for f in "$GEN"/code_*.c "$GEN/table.c"; do
  o="$PARTS/gen_$(basename "$f" .c).o"
  if [ ! -f "$o" ] || [ "$f" -nt "$o" ] || [ "$ENG/runtime/cpu.h" -nt "$o" ]; then printf '%s\0' "$f"; fi
done | xargs -0 -P "$(sysctl -n hw.ncpu)" -n 1 sh -c '$CC $GEN_CFLAGS -c "$1" -o "$PARTS/gen_$(basename "$1" .c).o"' sh
rm -f "$PARTS"/rt_*.o
for f in "$ENG"/runtime/*.c "$ENG"/runtime/win32/*.c "$ENG"/runtime/win32/*.m "$PLATFORM_SRC"; do
  case "$(basename "$f")" in platform_*.c) [ "$f" = "$PLATFORM_SRC" ] || continue ;; esac
  printf '%s\0' "$f"
done | xargs -0 -P "$(sysctl -n hw.ncpu)" -n 1 sh -c '
  name="rt_$(echo "${1#$ENG/runtime/}" | tr "/" "_")"
  case "$1" in *.m) flags="-fobjc-arc -Wno-deprecated-declarations" ;; *) flags="" ;; esac
  $CC $RT_CFLAGS $flags -c "$1" -o "$PARTS/${name%.*}.o"' sh
$CC -r -nostdlib -Wl,-exported_symbol,_aoe2_run -o "$OBJ/aoe2.o" "$PARTS"/*.o

# The game's entry in recast's list of games: it brings its own runtime (GameInfo::run).
cat > "$GAME_BUILD/game_info.cpp" <<EOF
#include "game.h"
extern "C" int aoe2_run(const char* gameDir, const char* userDir, int argc, char** argv);
static const IniSetting none[] = { { nullptr, nullptr } };
extern "C" const GameInfo game_$GAME_ID = {
  "$GAME_ID", "$GAME_TITLE", "$GAME_SHORT", "$GAME_EXE", "$CONFIG_DIR", "",
  none, none, {}, 640.0f, 480.0f, 1.0f, false, nullptr, 0, aoe2_run,
};
EOF
CXX="$(echo "$CC" | sed 's/clang$/clang++/; s/clang /clang++ /')"
$CXX -std=c++17 -O2 -w -I"$ROOT/recomp/runtime" -c "$GAME_BUILD/game_info.cpp" -o "$OBJ/game_info.o"

if [ "$KIND" = mac ]; then
  OUT="$GAME_BUILD/recomp"
  printf '%s\n%s\n' "$OBJ/aoe2.o" "$OBJ/game_info.o" > "$OUT/engine_objs.txt"
  printf '#include "game.h"\nextern "C" {\nextern const GameInfo game_%s;\nconst GameInfo* const RecompGames[] = { &game_%s };\nconst unsigned RecompGameCount = 1;\n}\n' \
    "$GAME_ID" "$GAME_ID" > "$OUT/game_list.cpp"
  clang++ -std=c++17 -O2 -w -I"$ROOT/recomp/runtime" -c "$OUT/game_list.cpp" -o "$OBJ/game_list.o"
  clang++ -std=c++17 -O1 -g -I"$ROOT/recomp/runtime" -I/opt/homebrew/include -I"$ROOT/third_party/SurrealEngine/Thirdparty/openal-soft/include" \
    -c "$ROOT/recomp/runtime/runtime.cpp" -o "$OBJ/runtime.o"
  clang++ -o "$OUT/$GAME_ID" "$OBJ/aoe2.o" "$OBJ/game_info.o" "$OBJ/game_list.o" "$OBJ/runtime.o" -L/opt/homebrew/lib -lSDL3 -lvorbisfile -lvorbis -logg \
    "$OPENAL_MAC/libopenal.dylib" -Wl,-rpath,"$OPENAL_MAC" -Wl,-stack_size,0x20000000 -lz \
    -framework CoreText -framework CoreGraphics -framework CoreFoundation -framework AudioToolbox \
    -framework AVFoundation -framework CoreMedia -framework CoreVideo -framework Foundation
  echo "built $OUT/$GAME_ID"
fi
