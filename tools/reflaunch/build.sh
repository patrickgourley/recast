#!/bin/sh
# Builds the reference launcher (32-bit Windows, MSVC ABI) and lays out the mirror game tree
# build/refgame, whose System/Game.exe is this launcher and everything else links to gamedata/hp2.
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
LLVM=/opt/homebrew/opt/llvm/bin
LLD=/opt/homebrew/opt/lld/bin
OUT="$ROOT/build/reflaunch"
mkdir -p "$OUT"
cd "$(dirname "$0")"
for lib in kernel32 user32; do
  "$LLVM/llvm-dlltool" -m i386 -k -d "$lib.def" -l "$OUT/$lib.lib"
done
"$LLVM/clang" --target=i686-pc-windows-msvc -O1 -std=c++17 -fno-exceptions -fno-rtti -ffreestanding \
  -fno-builtin -mno-stack-arg-probe -march=pentiumpro -mno-sse -mno-sse2 -mno-mmx -fms-extensions -Wno-microsoft-anon-tag -c reflaunch.cpp -o "$OUT/reflaunch.obj"
"$LLD/lld-link" /nologo /subsystem:console /entry:start /nodefaultlib /machine:x86 /largeaddressaware \
  /out:"$OUT/Game.exe" "$OUT/reflaunch.obj" "$OUT/kernel32.lib" "$OUT/user32.lib"

GAME="$ROOT/gamedata/hp2"
REF="$ROOT/build/refgame"
mkdir -p "$REF/System"
for d in "$GAME"/*; do
  name="$(basename "$d")"
  [ "$name" = System ] && continue
  ln -sfn "$d" "$REF/$name"
done
for f in "$GAME"/System/*; do
  name="$(basename "$f")"
  [ "$name" = Game.exe ] && continue
  ln -sfn "$f" "$REF/System/$name"
done
cp "$OUT/Game.exe" "$REF/System/Game.exe"
echo "built $REF/System/Game.exe"

# Sandboxed "My Documents\Harry Potter II" inside the Wine prefix (HP2 keeps its live ini there).
# Wine links the profile folders to the real macOS home by default; replace those links with
# plain folders so nothing escapes the prefix.
PROFILE="$ROOT/build/wineprefix/drive_c/users/$(whoami)"
if [ -d "$PROFILE" ]; then
  for l in Desktop Downloads "My Documents" "My Music" "My Pictures" "My Videos" Templates; do
    if [ -L "$PROFILE/$l" ]; then rm "$PROFILE/$l"; mkdir "$PROFILE/$l"; fi
  done
  DOCS="$PROFILE/My Documents/Harry Potter II"
  mkdir -p "$DOCS/Save"
  cp "$GAME/System/Game.ini" "$GAME/System/User.ini" "$DOCS/"
  # Windowed, and no audio until the 32-on-64 OpenAL bridge works.
  sed -i '' -e 's/^StartupFullscreen=True/StartupFullscreen=False/' -e 's/^UseSound=True/UseSound=False/' "$DOCS/Game.ini"
fi
