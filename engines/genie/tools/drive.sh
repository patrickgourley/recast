#!/bin/sh
# Run the recompiled game with a scripted input sequence and convert screenshots to PNG.
# usage: engines/genie/tools/drive.sh OUT_DIR SECONDS "wait 5000; click 370 28; shot menu; quit"
# AOE_GAME picks the game (aoe2 by default; aoe1).
# AOE_ARGS is passed to the game (e.g. AOE_ARGS=NOSTARTUP skips the intro movies).
ROOT="$(cd "$(dirname "$0")/../../.." && pwd)"
out="${1:?output dir}"
secs="${2:?seconds}"
mkdir -p "$out"
rm -f "${out:?}"/*.bmp
AOE_SHOT_DIR="$out" AOE_INPUT="$3" RECOMP_GAME="$ROOT/gamedata/${AOE_GAME:-aoe2}" RECOMP_DOCS="$out/docs/" "$ROOT/build/${AOE_GAME:-aoe2}/recomp/${AOE_GAME:-aoe2}" ${AOE_ARGS} > "$out/run.log" 2>&1 &
pid=$!
( sleep "$secs"; kill "$pid" 2>/dev/null; sleep 2; kill -9 "$pid" 2>/dev/null ) &
wait "$pid"
for f in "$out"/*.bmp; do [ -e "$f" ] && sips -s format png "$f" --out "${f%.bmp}.png" >/dev/null; done
grep -E "TRAP|UNIMPLEMENTED|dispatch to|signal|MessageBox" "$out/run.log" | head -20
ls "$out"/*.png 2>/dev/null
