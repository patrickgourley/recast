#!/bin/sh
# Lays out Harry Potter and the Chamber of Secrets (PC) from the retail disc as an installed game.
# Usage: tools/extract_game.sh <disc.iso | mounted disc folder> <output folder>
# The disc keeps the game in InstallShield cabinets (setup/data1.cab), plus HGame.u loose in setup/.
set -e
SRC="$1"; OUT="$2"
[ -n "$SRC" ] && [ -n "$OUT" ] || { echo "usage: $0 <disc.iso | disc folder> <output folder>" >&2; exit 2; }
command -v unshield >/dev/null || { echo "unshield is missing: brew install unshield" >&2; exit 1; }

MNT=""
DISC="$SRC"
if [ -f "$SRC" ]; then
  MNT="$(hdiutil attach -readonly -nobrowse "$SRC" | awk -F'\t' '/\/Volumes\// { print $NF }' | tail -1)"
  [ -d "$MNT" ] || { echo "could not mount $SRC" >&2; exit 1; }
  DISC="$MNT"
fi
cleanup() {
  [ -n "$MNT" ] && hdiutil detach "$MNT" -quiet || true
  [ -n "$CAB" ] && rm -rf "${CAB:?}"
}
trap cleanup EXIT

DATA="$(find "$DISC" -maxdepth 2 -iname data1.cab | head -1)"
HGAME="$(find "$DISC" -maxdepth 2 -iname hgame.u | head -1)"
[ -f "$DATA" ] && [ -f "$HGAME" ] || { echo "$SRC doesn't look like the HP2 disc (no setup/data1.cab or hgame.u)" >&2; exit 1; }

CAB="$(mktemp -d)"
echo "extracting $DATA"
unshield -D 0 -d "$CAB" x "$DATA" >/dev/null

mkdir -p "$OUT/System" "$OUT/Maps" "$OUT/Music" "$OUT/Textures" "$OUT/Sounds"
rsync -a --exclude '*.scc' "$CAB/Component_5/" "$CAB/Component_6/" "$OUT/System/"
rsync -a --exclude '*.scc' "$CAB/Component_2/" "$OUT/Maps/"
rsync -a --exclude '*.scc' "$CAB/Component_3/" "$OUT/Music/"
# Component_4 also holds the other languages' menu art (MenuArt.<lang>_utx) and old textures, which
# the installer leaves out.
rsync -a --exclude '*.scc' --exclude '*_utx' --exclude Old_textures "$CAB/Component_4/" "$OUT/Textures/"
rsync -a "$CAB/Component_13/" "$OUT/Sounds/"
cp "$HGAME" "$OUT/System/HGame.u"
# The game creates these from its defaults on first launch.
[ -f "$OUT/System/Game.ini" ] || cp "$OUT/System/Default.ini" "$OUT/System/Game.ini"
[ -f "$OUT/System/User.ini" ] || cp "$OUT/System/DefUser.ini" "$OUT/System/User.ini"
echo "game files are in $OUT"
