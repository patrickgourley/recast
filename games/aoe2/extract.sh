#!/bin/sh
# Lays out Age of Empires II: The Age of Kings from the Age of Empires Collector's Edition DVD (2006),
# whose EMPIRES2.EXE (version 2.0a) Microsoft shipped without SafeDisc copy protection.
# Usage: games/aoe2/extract.sh <DVD image | mounted DVD folder> <output folder>
# AOE2_LANGUAGE picks the DVD's edition: UK (English, the default), DE, FR or SP. AOE2_MUSIC_CD can name
# a raw image of an original Age of Kings CD, whose soundtrack is then used. The intro movies are
# Indeo 5, which nothing on macOS or iOS decodes, so ffmpeg converts them to H.264 beside them.
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/games/disc.sh"
SRC="$1"; OUT="$2"; LANG_DIR="${AOE2_LANGUAGE:-UK}"
[ -n "$SRC" ] && [ -n "$OUT" ] || { echo "usage: $0 <DVD image | DVD folder> <output folder>" >&2; exit 2; }
trap unmount_disc EXIT
mount_disc "$SRC"
GAME="$DISC/AOE2/$LANG_DIR/GAME"
[ -f "$GAME/EMPIRES2.CAB" ] || {
  echo "$SRC doesn't look like the Age of Empires Collector's Edition DVD (no AOE2/$LANG_DIR/GAME/EMPIRES2.CAB)." >&2
  echo "recast supports that DVD's Age of Kings, the release Microsoft shipped without copy protection." >&2
  exit 1
}
. "$ROOT/games/aoe2/game.conf"
python3 -I "$ROOT/engines/genie/check_exe.py" "$GAME/EMPIRES2.EXE" "$EXE_BUILD" "$EXE_RELEASE"

echo "extracting the game from $GAME"
mkdir -p "$OUT"
bsdtar -xf "$GAME/EMPIRES2.CAB" -C "$OUT"
cp "$GAME/EMPIRES2.EXE" "$GAME/LANGUAGE.DLL" "$OUT/"
tar -C "$GAME" -cf - DATA CAMPAIGN SOUND | tar -C "$OUT" -xf -
chmod -R u+w "$OUT"

mkdir -p "$OUT/avi"
for f in "$GAME"/AVI/*.AVI; do
  [ -e "$f" ] || continue
  name="$(basename "$f" .AVI | tr 'A-Z' 'a-z')"
  cp "$f" "$OUT/avi/$name.avi"
  if command -v ffmpeg >/dev/null; then
    ffmpeg -hide_banner -loglevel error -y -i "$f" -c:v libx264 -preset slow -crf 16 -pix_fmt yuv420p \
      -c:a aac -b:a 192k -movflags +faststart "$OUT/avi/$name.mp4"
  fi
done
command -v ffmpeg >/dev/null || echo "ffmpeg isn't installed (brew install ffmpeg), so the intro movies won't play" >&2

# In-game music: the game plays the CD's audio tracks in order, and the DVD has none (its version plays
# no music on a PC). The DVD's soundtrack folder, 20 tracks from across the series, stands in as
# tracks 2-21; an original Age of Kings CD image in AOE2_MUSIC_CD gives the game's own soundtrack.
rm -rf "$OUT/music"; mkdir -p "$OUT/music"
if [ -n "${AOE2_MUSIC_CD:-}" ]; then
  echo "copying the soundtrack from $AOE2_MUSIC_CD"
  python3 -I "$ROOT/games/aoe2/cd_audio.py" "$AOE2_MUSIC_CD" "$OUT/music/cd.wav"
  afconvert -f m4af -d aac -b 192000 "$OUT/music/cd.wav" "$OUT/music/track02.m4a"
  rm "$OUT/music/cd.wav"
else
  echo "converting the DVD's soundtrack"
  n=2
  for f in "$DISC"/Music/*.wav; do
    [ -e "$f" ] || continue
    afconvert -f m4af -d aac -b 192000 "$f" "$OUT/music/track$(printf %02d $n).m4a"
    n=$((n + 1))
  done
fi
echo "game files are in $OUT"
