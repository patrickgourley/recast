#!/bin/sh
# Lays out Age of Empires from the Age of Empires Collector's Edition DVD (2006), whose EMPIRES.EXE
# (version 1.0c) Microsoft shipped without copy protection.
# Usage: games/aoe1/extract.sh <DVD image | mounted DVD folder> <output folder>
# AOE2_LANGUAGE picks the DVD's edition: UK (English, the default), DE, FR or SP. The game plays its
# movies from the disc (<CDPath>game\avi), so they go in game/avi/, with H.264 copies from ffmpeg:
# they're Indeo, which nothing on macOS or iOS decodes. Its MIDI music is rendered to audio (Xcode's
# swiftc builds the renderer).
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/games/disc.sh"
. "$ROOT/games/aoe1/game.conf"
SRC="$1"; OUT="$2"; LANG_DIR="${AOE2_LANGUAGE:-UK}"
[ -n "$SRC" ] && [ -n "$OUT" ] || { echo "usage: $0 <DVD image | DVD folder> <output folder>" >&2; exit 2; }
trap unmount_disc EXIT
mount_disc "$SRC"
GAME="$DISC/AOE1/$LANG_DIR/GAME"
[ -f "$GAME/EMPIRES.EXE" ] || {
  echo "$SRC doesn't look like the Age of Empires Collector's Edition DVD (no AOE1/$LANG_DIR/GAME/EMPIRES.EXE)." >&2
  echo "recast supports that DVD's Age of Empires, the release Microsoft shipped without copy protection." >&2
  exit 1
}
python3 -I "$ROOT/engines/genie/check_exe.py" "$GAME/EMPIRES.EXE" "$EXE_BUILD" "$EXE_RELEASE"

echo "extracting the game from $GAME"
mkdir -p "$OUT"
tar -C "$GAME" -cf - --exclude ./AVI . | tar -C "$OUT" -xf -
chmod -R u+w "$OUT"

mkdir -p "$OUT/game/avi"
for f in "$GAME"/AVI/*.AVI; do
  [ -e "$f" ] || continue
  name="$(basename "$f" .AVI | tr 'A-Z' 'a-z')"
  cp "$f" "$OUT/game/avi/$name.avi"
  if command -v ffmpeg >/dev/null; then
    ffmpeg -hide_banner -loglevel error -y -i "$f" -c:v libx264 -preset slow -crf 16 -pix_fmt yuv420p \
      -c:a aac -b:a 192k -movflags +faststart "$OUT/game/avi/$name.mp4"
  fi
done
command -v ffmpeg >/dev/null || echo "ffmpeg isn't installed (brew install ffmpeg), so the movies won't play" >&2

# The music is MIDI, played through Windows' synthesizer; it's rendered once with macOS's own (iOS has
# none), and the runtime plays the renders (engines/genie/runtime/win32/mci.c).
echo "rendering the music"
RENDER="$ROOT/build/tools/midi_render"
if [ ! -x "$RENDER" ] || [ "$ROOT/engines/genie/tools/midi_render.swift" -nt "$RENDER" ]; then
  mkdir -p "$ROOT/build/tools"
  xcrun swiftc -O -o "$RENDER" "$ROOT/engines/genie/tools/midi_render.swift"
fi
for f in "$OUT"/SOUND/*.MID "$OUT"/SOUND/*.mid; do
  [ -e "$f" ] && "$RENDER" "$f" "${f%.*}.m4a"
done
echo "game files are in $OUT"
