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
  # Symbols carry the game's id, so several games can be linked into one app.
  set -- --prefix "${GAME_ID}_$name"
  [ "$base" = 0 ] || set -- "$@" --base "$base"
  for spec in $(echo "$COPIED_CODE" | awk -v m="$name" '$1 == m { print $2 }'); do set -- "$@" --copied-code "$spec"; done
  for spec in $(echo "$STUBS" | awk -v m="$name" '$1 == m { print $2 }'); do set -- "$@" --stub "$spec"; done
  if [ ! -f "$dir/${name}_table.cpp" ] || [ "$file" -nt "$dir/${name}_table.cpp" ] || [ "$RECOMP" -nt "$dir/${name}_table.cpp" ] \
     || [ "$*" != "$(cat "$dir/args.txt" 2>/dev/null)" ]; then
    rm -rf "$dir"
    "$PY" "$RECOMP" "$file" "$dir" "$@"
    echo "$*" > "$dir/args.txt"
  fi
done

# The game's settings and modules for the runtime (recomp/runtime/game.h), and the list of games in
# this build (just this one; the combined app writes its own).
c_str() { printf '"%s"' "$(printf '%s' "$1" | sed -e 's/\\/\\\\/g' -e 's/"/\\"/g')"; }
ini_pairs() { echo "$1" | while IFS= read -r kv; do [ -n "$kv" ] && printf '{ %s, %s }, ' "$(c_str "${kv%%=*}")" "$(c_str "${kv#*=}")"; done; }
key_vk() {
  case "$1" in
    None|"") echo 0 ;; LeftMouse) echo 1 ;; RightMouse) echo 2 ;; Tab) echo 9 ;; Enter) echo 13 ;; Shift) echo 16 ;; Ctrl) echo 17 ;; Alt) echo 18 ;;
    Escape) echo 27 ;; Space) echo 32 ;; Left) echo 37 ;; Up) echo 38 ;; Right) echo 39 ;; Down) echo 40 ;;
    ?) printf '%d\n' "'$1" ;;
    *) echo "unknown key $1 in KEYS" >&2; exit 1 ;;
  esac
}
key() { for kv in $KEYS; do [ "${kv%%=*}" = "$1" ] && { key_vk "${kv#*=}"; return; }; done; echo 0; }
for kv in $KEYS; do
  case "${kv%%=*}" in
    forward|back|left|right|jump|cast|potion|map|menu|skip) key_vk "${kv#*=}" >/dev/null || exit 1 ;;
    *) echo "unknown action ${kv%%=*} in KEYS (forward back left right jump cast potion map menu skip)" >&2; exit 1 ;;
  esac
done
set -- ${MENU_CURSOR:-640 480 0.6}
[ $# -eq 3 ] && awk -v w="$1" -v h="$2" -v s="$3" 'BEGIN { exit !(w + 0 > 0 && h + 0 > 0 && s + 0 > 0) }' \
  || { echo "MENU_CURSOR should be \"<width> <height> <scale>\", e.g. \"640 480 0.6\"" >&2; exit 1; }
table="$OUT/game_info.cpp"
{
  echo '#include "game.h"'
  echo 'extern "C" {'
  echo "$MODULES" | awk -v g="$GAME_ID" 'NF{printf "extern const GuestFunction %s_%s_functions[]; extern const unsigned %s_%s_function_count; extern const CopiedCode %s_%s_copies[]; extern const unsigned %s_%s_copy_count;\n", g, $1, g, $1, g, $1, g, $1}'
  echo "static const RecompModule modules[] = {"
  echo "$MODULES" | awk -v g="$GAME_ID" 'NF{printf "{\"%s\", %s_%s_functions, &%s_%s_function_count, %s, %s_%s_copies, &%s_%s_copy_count},\n", $2, g, $1, g, $1, $3, g, $1, g, $1}'
  echo "};"
  printf 'static const IniSetting iniFirstRun[] = { %s{ nullptr, nullptr } };\n' "$(ini_pairs "$INI_FIRST_RUN")"
  printf 'static const IniSetting iniAlways[] = { %s{ nullptr, nullptr } };\n' "$(ini_pairs "$INI_ALWAYS")"
  printf 'extern const GameInfo game_%s = {\n' "$GAME_ID"
  printf '  %s, %s, %s, %s, %s, %s,\n' "$(c_str "$GAME_ID")" "$(c_str "$GAME_TITLE")" "$(c_str "$GAME_SHORT")" "$(c_str "$GAME_EXE")" "$(c_str "$CONFIG_DIR")" "$(c_str "$INI")"
  printf '  iniFirstRun, iniAlways,\n'
  printf '  { %s, %s, %s, %s, %s, %s, %s, %s, %s, %s },\n' "$(key forward)" "$(key back)" "$(key left)" "$(key right)" "$(key jump)" \
    "$(key cast)" "$(key potion)" "$(key map)" "$(key menu)" "$(key skip)"
  printf '  %s, %s,\n' "$(awk -v w="$1" -v h="$2" -v s="$3" 'function f(x,  t) { t = sprintf("%g", x); return (t ~ /[.e]/ ? t : t ".0") "f" }
    BEGIN { printf "%s, %s, %s", f(w), f(h), f(s) }')" "$([ "${SKIP_IN_PLAY:-0}" = 1 ] && echo true || echo false)"
  printf '  modules, sizeof(modules) / sizeof(modules[0]),\n};\n}\n'
} > "$table.tmp"
cmp -s "$table.tmp" "$table" || mv "$table.tmp" "$table"
rm -f "$table.tmp"
list="$OUT/game_list.cpp"
printf '#include "game.h"\nextern "C" {\nextern const GameInfo game_%s;\nconst GameInfo* const RecompGames[] = { &game_%s };\nconst unsigned RecompGameCount = 1;\n}\n' "$GAME_ID" "$GAME_ID" > "$list.tmp"
cmp -s "$list.tmp" "$list" || mv "$list.tmp" "$list"
rm -f "$list.tmp"
rm -f "$OUT/modules.c" "$OUT/game_config.h"

CFLAGS="-O2 -w -I$RT -fno-strict-aliasing"
export CFLAGS
OBJS="$OUT/engine_objs.txt"
: > "$OBJS"
for name in $(echo "$MODULES" | awk 'NF{print $1}'); do
  for f in "$OUT/$name"/*.cpp; do
    o="$OUT/obj/$(basename "$f" .cpp).o"
    echo "$o" >> "$OBJS"
    if [ ! -f "$o" ] || [ "$f" -nt "$o" ] || [ "$RT/x86rt.h" -nt "$o" ] || [ "$RT/x86gen.h" -nt "$o" ]; then printf '%s\0' "$f"; fi
  done
done | xargs -0 -P "$(sysctl -n hw.ncpu)" -n 1 sh -c 'clang++ -std=c++17 $CFLAGS -c "$1" -o "$(dirname "$1")/../obj/$(basename "$1" .cpp).o"' sh
clang++ -std=c++17 $CFLAGS -c "$table" -o "$OUT/obj/game_info.o"
# One object per line, for apps that combine several games (platform/mac/make_app.sh).
echo "$OUT/obj/game_info.o" >> "$OBJS"
clang++ -std=c++17 $CFLAGS -c "$list" -o "$OUT/obj/game_list.o"
clang++ -std=c++17 -O1 -g -I"$RT" -I"$OUT" -I/opt/homebrew/include -I"$ROOT/third_party/SurrealEngine/Thirdparty/openal-soft/include" \
  -c "$RT/runtime.cpp" -o "$OUT/obj/runtime.o"
set --
while IFS= read -r o; do set -- "$@" "$o"; done < "$OBJS"
clang++ -o "$OUT/$GAME_ID" "$@" "$OUT/obj/game_list.o" "$OUT/obj/runtime.o" -L/opt/homebrew/lib -lSDL3 -lvorbisfile -lvorbis -logg \
  "$OPENAL_MAC/libopenal.dylib" -Wl,-rpath,"$OPENAL_MAC" -Wl,-stack_size,0x20000000
echo "built $OUT/$GAME_ID"
