#!/bin/sh
# Lays out Harry Potter and the Prisoner of Azkaban (PC) from the retail disc as an installed game.
# Usage: games/hp3/extract.sh <disc image | mounted disc folder> <output folder>
# The disc keeps the game in zip archives (compressed.zip, plus en-uk_compressed.zip for English
# speech and movies) with Windows paths, and System/kwGame.u loose.
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/games/disc.sh"
SRC="$1"; OUT="$2"
[ -n "$SRC" ] && [ -n "$OUT" ] || { echo "usage: $0 <disc image | disc folder> <output folder>" >&2; exit 2; }
trap unmount_disc EXIT
mount_disc "$SRC"
[ -f "$DISC/compressed.zip" ] && [ -f "$DISC/System/kwGame.u" ] || { echo "$SRC doesn't look like the HP3 disc (no compressed.zip)" >&2; exit 1; }

echo "extracting the game from $DISC"
mkdir -p "$OUT"
python3 - "$DISC" "$OUT" <<'PY'
import os, shutil, sys, zipfile
disc, out = sys.argv[1], sys.argv[2]
# The archives name top-level folders in lower case; the game and its ini use these spellings, and
# iOS file systems are case-sensitive.
TOP = {n.lower(): n for n in ["System", "Maps", "Music", "Sounds", "Textures", "Animations",
                              "StaticMeshes", "Movies", "Help"]}
for name in ["compressed.zip", "en-uk_compressed.zip"]:
    with zipfile.ZipFile(os.path.join(disc, name)) as zf:
        for info in zf.infolist():
            parts = [p for p in info.filename.replace("\\", "/").split("/") if p]
            if not parts or info.filename.endswith(("/", "\\")):
                continue
            parts[0] = TOP.get(parts[0].lower(), parts[0])
            if ".." in parts:
                sys.exit("unsafe path in %s: %s" % (name, info.filename))
            dest = os.path.join(out, *parts)
            os.makedirs(os.path.dirname(dest), exist_ok=True)
            with zf.open(info) as src, open(dest, "wb") as f:
                shutil.copyfileobj(src, f)
PY
cp "$DISC/System/kwGame.u" "$OUT/System/kwGame.u"
chmod -R u+w "$OUT"
echo "game files are in $OUT"
