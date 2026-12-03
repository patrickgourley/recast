#!/bin/sh
# Lays out Age of Empires II: The Age of Kings for recast.
# Usage: games/aoe2/extract.sh <installed game folder> <output folder>
# Takes an installed copy's folder (EMPIRES2.EXE beside Data/, Sound/, ...) whose EMPIRES2.EXE has
# readable code: retail copies ship it SafeDisc-encrypted, and recast doesn't decrypt it. The intro
# movies need engines/aoe2/tools/convert_videos.sh afterwards.
set -e
SRC="$1"; OUT="$2"
[ -n "$SRC" ] && [ -n "$OUT" ] || { echo "usage: $0 <installed game folder> <output folder>" >&2; exit 2; }
[ -f "$SRC/EMPIRES2.EXE" ] || { echo "$SRC doesn't look like an installed Age of Kings (no EMPIRES2.EXE)" >&2; exit 1; }
python3 -I "$(dirname "$0")/check_exe.py" "$SRC/EMPIRES2.EXE"
mkdir -p "$OUT"
# What the game writes as it runs (profiles, settings, logs) stays behind; links into the disc's
# files (the movies and music) are copied as files.
tar -C "$SRC" -chf - --exclude ./GAME --exclude ./TEMP --exclude ./player.nfo --exclude ./registry.bin \
  --exclude ./crash.txt --exclude '*.log' --exclude './Learn/*.uh' . | tar -C "$OUT" -xf -
chmod -R u+w "$OUT"
echo "game files are in $OUT"
