#!/bin/sh
# Builds a game's launcher: a 32-bit Windows (MSVC ABI) stand-in for the retail executable, which is
# recompiled with the engine. Also lays out build/<game>/refgame, a mirror game tree with this
# launcher in System/, for running the original engine under Wine (launcher/run_wine.sh).
# Usage: launcher/build.sh <game>
set -e
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
. "$ROOT/games/common.sh" "$1"
LLVM=/opt/homebrew/opt/llvm/bin
LLD=/opt/homebrew/opt/lld/bin
OUT="$GAME_BUILD/launcher"
mkdir -p "$OUT"
cd "$(dirname "$0")"

wide() { printf 'L"%s"' "$(printf '%s' "$1" | sed -e 's/\\/\\\\/g' -e 's/"/\\"/g')"; }
{
  printf '#define GAME_ID_%s 1\n' "$(echo "$GAME_ID" | tr a-z A-Z)"
  DOCS_DIR="C:\\users\\Player\\My Documents\\$CONFIG_DIR"
  [ -z "$NEW_GAME_MAP" ] || printf '#define GAME_NEW_MAP %s\n' "$(wide "$NEW_GAME_MAP")"
  [ -z "$CONTINUE_SAVE" ] || printf '#define GAME_CONTINUE_SAVE %s\n' "$(wide "$DOCS_DIR\\$CONTINUE_SAVE")"
  [ -z "$LAZY_LOAD" ] || printf '#define GAME_LAZY_LOAD 1\n'
  [ "$ENGINE" != ue2 ] || printf '#define GAME_UE2 1\n'
  if [ -n "$GESTURE" ]; then
    printf '#define GAME_GESTURE_CLASS %s\n' "$(wide "${GESTURE%% *}")"
    printf '#define GAME_GESTURE_STATE %s\n' "$(wide "${GESTURE#* }")"
  fi
  [ -z "$INI_ON_COMMAND_LINE" ] || printf '#define GAME_INI_ARGS %s\n' "$(wide " -INI=\"$DOCS_DIR\\$INI\" -USERINI=\"$DOCS_DIR\\User.ini\"")"
} > "$OUT/game.h"

for lib in kernel32 user32; do
  "$LLVM/llvm-dlltool" -m i386 -k -d "$lib.def" -l "$OUT/$lib.lib"
done
"$LLVM/clang" --target=i686-pc-windows-msvc -O1 -std=c++17 -fno-exceptions -fno-rtti -ffreestanding \
  -fno-builtin -mno-stack-arg-probe -march=pentiumpro -mno-sse -mno-sse2 -mno-mmx -fms-extensions -Wno-microsoft-anon-tag \
  -I"$OUT" -c reflaunch.cpp -o "$OUT/reflaunch.obj"
"$LLD/lld-link" /nologo /subsystem:console /entry:start /nodefaultlib /machine:x86 /largeaddressaware \
  /out:"$LAUNCHER_EXE" "$OUT/reflaunch.obj" "$OUT/kernel32.lib" "$OUT/user32.lib"
echo "built $LAUNCHER_EXE"

REF="$GAME_BUILD/refgame"
mkdir -p "$REF/System"
for d in "$GAME_DATA"/*; do
  name="$(basename "$d")"
  [ "$name" = System ] && continue
  ln -sfn "$d" "$REF/$name"
done
for f in "$GAME_DATA"/System/*; do
  name="$(basename "$f")"
  [ "$name" = "$GAME_EXE" ] && continue
  ln -sfn "$f" "$REF/System/$name"
done
cp "$LAUNCHER_EXE" "$REF/System/$GAME_EXE"

# The game's config folder inside the Wine prefix's "My Documents". Wine links the profile folders
# to the real macOS home by default; those links are replaced with plain folders so nothing escapes
# the prefix.
PROFILE="$ROOT/build/wineprefix/drive_c/users/$(whoami)"
if [ -d "$PROFILE" ]; then
  for l in Desktop Downloads "My Documents" "My Music" "My Pictures" "My Videos" Templates; do
    if [ -L "$PROFILE/$l" ]; then rm "$PROFILE/$l"; mkdir "$PROFILE/$l"; fi
  done
  DOCS="$PROFILE/My Documents/$CONFIG_DIR"
  mkdir -p "$DOCS/Save"
  cp "$GAME_DATA/System/Default.ini" "$DOCS/$INI"
  cp "$GAME_DATA/System/DefUser.ini" "$DOCS/User.ini"
  # Windowed, and no audio until the 32-on-64 OpenAL bridge works.
  sed -i '' -e 's/^StartupFullscreen=True/StartupFullscreen=False/' -e 's/^UseSound=True/UseSound=False/' "$DOCS/$INI"
fi
