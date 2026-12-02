#!/bin/sh
# Recompiles the HP2 engine modules to C and builds the native runner (build/recomp/hp2native).
# A module is regenerated when its DLL or the recompiler is newer than its generated C.
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
PY="$ROOT/build/recomp-venv/bin/python"
OUT="$ROOT/build/recomp"
SYS="$ROOT/gamedata/hp2/System"
RECOMP="$ROOT/tools/recomp/x86recomp.py"
RT="$ROOT/tools/recomp/runtime"
mkdir -p "$OUT/obj"

# name  file  load-base (0 = the DLL's preferred base)
MODULES="
Game $ROOT/build/reflaunch/Game.exe 0
Core $SYS/Core.dll 0
Engine $SYS/Engine.dll 0
Render $SYS/Render.dll 0
SoftDrv $SYS/SoftDrv.dll 0
Window $SYS/Window.dll 0
WinDrv $SYS/WinDrv.dll 0
Fire $SYS/Fire.dll 0x11200000
Editor $SYS/Editor.dll 0x11800000
ALAudio $SYS/ALAudio.dll 0x11300000
D3DDrv $SYS/D3DDrv.dll 0
"

echo "$MODULES" | while read -r name file base; do
  [ -n "$name" ] || continue
  dir="$OUT/$name"
  if [ ! -f "$dir/${name}_table.cpp" ] || [ "$file" -nt "$dir/${name}_table.cpp" ] || [ "$RECOMP" -nt "$dir/${name}_table.cpp" ]; then
    rm -rf "$dir"
    if [ "$base" = 0 ]; then "$PY" "$RECOMP" "$file" "$dir" --prefix "$name"; else "$PY" "$RECOMP" "$file" "$dir" --prefix "$name" --base "$base"; fi
  fi
done

registry="$OUT/modules.c"
{
  echo '#include "x86rt.h"'
  echo 'extern "C" {'
  echo 'typedef struct { const char* file; const GuestFunction* functions; const unsigned* count; uint32_t base; } RecompModule;'
  echo "$MODULES" | awk 'NF{printf "extern const GuestFunction %s_functions[]; extern const unsigned %s_function_count;\n", $1, $1}'
  echo "extern const RecompModule RecompModules[] = {"
  echo "$MODULES" | awk 'NF{n=split($2,p,"/"); printf "{\"%s\", %s_functions, &%s_function_count, %s},\n", p[n], $1, $1, $3}'
  echo "};"
  echo "extern const unsigned RecompModuleCount = sizeof(RecompModules) / sizeof(RecompModules[0]);"
  echo "}"
} > "$registry.tmp"
cmp -s "$registry.tmp" "$registry" || mv "$registry.tmp" "$registry"
rm -f "$registry.tmp"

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
clang++ -std=c++17 -O1 -g -I"$RT" -I/opt/homebrew/include -I"$ROOT/third_party/SurrealEngine/Thirdparty/openal-soft/include" -c "$RT/runtime.cpp" -o "$OUT/obj/runtime.o"
clang++ -o "$OUT/hp2native" $objs "$OUT/obj/modules.o" "$OUT/obj/runtime.o" -L/opt/homebrew/lib -lSDL3 -lvorbisfile -lvorbis -logg "$ROOT/build/macos/Thirdparty/openal-soft/libopenal.dylib" -Wl,-rpath,"$ROOT/build/macos/Thirdparty/openal-soft" -Wl,-stack_size,0x20000000
echo "built $OUT/hp2native"
