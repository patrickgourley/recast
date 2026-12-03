#!/bin/sh
# Lays out Age of Empires: The Rise of Rome from the Age of Empires Collector's Edition DVD (2006): Age of
# Empires (games/aoe1/extract.sh), with the expansion's files over it, as its installer does. Microsoft
# shipped the expansion's EMPIRESX.EXE (version 1.0a) on that DVD without copy protection.
# Usage: games/aoe1ror/extract.sh <DVD image | mounted DVD folder> <output folder>
# AOE2_LANGUAGE picks the DVD's edition: UK (English, the default), DE, FR or SP.
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/games/disc.sh"
. "$ROOT/games/aoe1ror/game.conf"
SRC="$1"; OUT="$2"; LANG_DIR="${AOE2_LANGUAGE:-UK}"
[ -n "$SRC" ] && [ -n "$OUT" ] || { echo "usage: $0 <DVD image | DVD folder> <output folder>" >&2; exit 2; }
trap unmount_disc EXIT
mount_disc "$SRC"
GAME="$DISC/AOE1ROR/$LANG_DIR/GAME"
[ -f "$GAME/EMPIRESX.EXE" ] || {
  echo "$SRC doesn't look like the Age of Empires Collector's Edition DVD (no AOE1ROR/$LANG_DIR/GAME/EMPIRESX.EXE)." >&2
  exit 1
}
python3 -I "$ROOT/engines/genie/check_exe.py" "$GAME/EMPIRESX.EXE" "$EXE_BUILD" "$EXE_RELEASE"

"$ROOT/games/aoe1/extract.sh" "$DISC" "$OUT"
echo "adding The Rise of Rome from $GAME"
tar -C "$GAME" -cf - --exclude ./AVI . | tar -C "$OUT" -xf -
chmod -R u+w "$OUT"
# The DVD keeps the expansion's language DLL under its 8.3 name.
mv "$OUT/LANGUA_1.DLL" "$OUT/languagex.dll"

for f in "$GAME"/AVI/*.AVI; do
  name="$(basename "$f" .AVI | tr 'A-Z' 'a-z')"
  cmp -s "$f" "$OUT/game/avi/$name.avi" && continue
  cp "$f" "$OUT/game/avi/$name.avi"
  if command -v ffmpeg >/dev/null; then
    ffmpeg -hide_banner -loglevel error -y -i "$f" -c:v libx264 -preset slow -crf 16 -pix_fmt yuv420p \
      -c:a aac -b:a 192k -movflags +faststart "$OUT/game/avi/$name.mp4"
  fi
done
for f in "$OUT"/SOUND/X*.MID; do
  [ -e "$f" ] && "$ROOT/build/tools/midi_render" "$f" "${f%.*}.m4a"
done
echo "game files are in $OUT"
