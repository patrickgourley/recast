#!/bin/sh
# Lays out Harry Potter and the Philosopher's / Sorcerer's Stone (PC) from the retail disc as an
# installed game. Usage: games/hp1/extract.sh <disc image | mounted disc folder> <output folder>
# The game's folders sit on the disc as installed, except that System/0 (English) and System/1
# (Spanish) hold the per-language files, which the installer copies into System.
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/games/disc.sh"
SRC="$1"; OUT="$2"
[ -n "$SRC" ] && [ -n "$OUT" ] || { echo "usage: $0 <disc image | disc folder> <output folder>" >&2; exit 2; }
trap unmount_disc EXIT
mount_disc "$SRC"
[ -f "$DISC/System/HarryPotter.u" ] || { echo "$SRC doesn't look like the HP1 disc (no System/HarryPotter.u)" >&2; exit 1; }

echo "copying the game from $DISC"
mkdir -p "$OUT"
for d in System Maps Music Sounds Textures; do ditto "$DISC/$d" "$OUT/$d"; done
rm -rf "${OUT:?}/System/0" "${OUT:?}/System/1"
ditto "$DISC/System/0" "$OUT/System"
ditto "$DISC/save" "$OUT/Save"
chmod -R u+w "$OUT"
echo "game files are in $OUT"
