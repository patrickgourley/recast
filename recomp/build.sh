#!/bin/sh
# Recompiles a game's engine modules to C++ and builds its native runner for macOS.
# Usage: recomp/build.sh <game>   (output: build/<game>/recomp/<game>)
# A module is regenerated when its DLL or the recompiler is newer than its generated code.
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
. "$ROOT/games/common.sh" "$1"
OUT="$GAME_BUILD/recomp"
RECOMP="$ROOT/recomp/x86recomp.py"
RT="$ROOT/recomp/runtime"
mkdir -p "$OUT/obj"

module_file() {
  if [ "$1" = Game ]; then echo "$LAUNCHER_EXE"; else echo "$GAME_DATA/System/$2"; fi
}

echo "$MODULES" | while read -r name file base; do
  [ -n "$name" ] || continue
  file="$(module_file "$name" "$file")"
  dir="$OUT/$name"
  set -- --prefix "$name"
  [ "$base" = 0 ] || set -- "$@" --base "$base"
  for spec in $(echo "$COPIED_CODE" | awk -v m="$name" '$1 == m { print $2 }'); do set -- "$@" --copied-code "$spec"; done
  if [ ! -f "$dir/${name}_table.cpp" ] || [ "$file" -nt "$dir/${name}_table.cpp" ] || [ "$RECOMP" -nt "$dir/${name}_table.cpp" ] \
     || [ "$*" != "$(cat "$dir/args.txt" 2>/dev/null)" ]; then
    rm -rf "$dir"
    "$PY" "$RECOMP" "$file" "$dir" "$@"
    echo "$*" > "$dir/args.txt"
  fi
done

registry="$OUT/modules.c"
{
  echo '#include "x86rt.h"'
  echo 'extern "C" {'
  echo 'typedef struct { const char* file; const GuestFunction* functions; const unsigned* count; uint32_t base; const CopiedCode* copies; const unsigned* copyCount; } RecompModule;'
  echo "$MODULES" | awk 'NF{printf "extern const GuestFunction %s_functions[]; extern const unsigned %s_function_count; extern const CopiedCode %s_copies[]; extern const unsigned %s_copy_count;\n", $1, $1, $1, $1}'
  echo "extern const RecompModule RecompModules[] = {"
  echo "$MODULES" | awk 'NF{printf "{\"%s\", %s_functions, &%s_function_count, %s, %s_copies, &%s_copy_count},\n", $2, $1, $1, $3, $1, $1}'
  echo "};"
  echo "extern const unsigned RecompModuleCount = sizeof(RecompModules) / sizeof(RecompModules[0]);"
  echo "}"
} > "$registry.tmp"
cmp -s "$registry.tmp" "$registry" || mv "$registry.tmp" "$registry"
rm -f "$registry.tmp"

# The game's settings for the runtime (recomp/runtime/config.inc).
c_str() { printf '"%s"' "$(printf '%s' "$1" | sed -e 's/\\/\\\\/g' -e 's/"/\\"/g')"; }
ini_pairs() { echo "$1" | while IFS= read -r kv; do [ -n "$kv" ] && printf '{ %s, %s }, ' "$(c_str "${kv%%=*}")" "$(c_str "${kv#*=}")"; done; }
{
  printf '#define GAME_TITLE %s\n' "$(c_str "$GAME_TITLE")"
  printf '#define GAME_EXE %s\n' "$(c_str "$GAME_EXE")"
  printf '#define GAME_CONFIG_DIR %s\n' "$(c_str "$CONFIG_DIR")"
  printf '#define GAME_INI %s\n' "$(c_str "$INI")"
  printf '#define GAME_INI_FIRST_RUN %s\n' "$(ini_pairs "$INI_FIRST_RUN")"
  printf '#define GAME_INI_ALWAYS %s\n' "$(ini_pairs "$INI_ALWAYS")"
  for kv in $KEYS; do
    case "${kv#*=}" in
      None) vk=0 ;; LeftMouse) vk=1 ;; RightMouse) vk=2 ;; Tab) vk=9 ;; Enter) vk=13 ;; Shift) vk=16 ;; Ctrl) vk=17 ;; Alt) vk=18 ;;
      Escape) vk=27 ;; Space) vk=32 ;; Left) vk=37 ;; Up) vk=38 ;; Right) vk=39 ;; Down) vk=40 ;;
      ?) vk=$(printf '%d' "'${kv#*=}") ;;
      *) echo "unknown key ${kv#*=} in KEYS" >&2; exit 1 ;;
    esac
    printf '#define GAME_KEY_%s %d\n' "$(echo "${kv%%=*}" | tr a-z A-Z)" "$vk"
  done
} > "$OUT/game_config.h.tmp"
cmp -s "$OUT/game_config.h.tmp" "$OUT/game_config.h" || mv "$OUT/game_config.h.tmp" "$OUT/game_config.h"
rm -f "$OUT/game_config.h.tmp"

CFLAGS="-O2 -w -I$RT -fno-strict-aliasing"
objs=""
for name in $(echo "$MODULES" | awk 'NF{print $1}'); do
  for f in "$OUT/$name"/*.cpp; do
    o="$OUT/obj/$(basename "$f" .cpp).o"
    if [ ! -f "$o" ] || [ "$f" -nt "$o" ] || [ "$RT/x86rt.h" -nt "$o" ] || [ "$RT/x86gen.h" -nt "$o" ]; then
      clang++ -std=c++17 $CFLAGS -c "$f" -o "$o" &
    fi
    objs="$objs $o"
  done
done
clang++ -std=c++17 $CFLAGS -x c++ -c "$registry" -o "$OUT/obj/modules.o"
wait
clang++ -std=c++17 -O1 -g -I"$RT" -I"$OUT" -I/opt/homebrew/include -I"$ROOT/third_party/SurrealEngine/Thirdparty/openal-soft/include" \
  -c "$RT/runtime.cpp" -o "$OUT/obj/runtime.o"
clang++ -o "$OUT/$GAME_ID" $objs "$OUT/obj/modules.o" "$OUT/obj/runtime.o" -L/opt/homebrew/lib -lSDL3 -lvorbisfile -lvorbis -logg \
  "$OPENAL_MAC/libopenal.dylib" -Wl,-rpath,"$OPENAL_MAC" -Wl,-stack_size,0x20000000
echo "built $OUT/$GAME_ID"
