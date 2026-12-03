#!/bin/sh
# Convert the CD's Indeo 5 AVIs to H.264/AAC MP4s, which AVFoundation decodes on
# macOS and iOS, and link the originals where the game looks for them.
# usage: engines/aoe2/tools/convert_videos.sh GAME_DIR   (gamedata/aoe2, holding the CD's files in GAME/)
set -e
game="${1:?game folder}"
src="$game/GAME/AVI"
[ -d "$src" ] || { echo "no $src (copy GAME/AVI from the CD first)" >&2; exit 1; }
mkdir -p "$game/avi"
for f in "$src"/*.AVI "$src"/*.avi; do
    [ -e "$f" ] || continue
    name=$(basename "$f" | sed 's/\.[Aa][Vv][Ii]$//' | tr 'A-Z' 'a-z')
    ln -sf "../GAME/AVI/$(basename "$f")" "$game/avi/$name.avi"
    [ -s "$game/avi/$name.mp4" ] && continue
    ffmpeg -hide_banner -loglevel error -y -i "$f" -c:v libx264 -preset slow -crf 16 -pix_fmt yuv420p \
        -c:a aac -b:a 192k -movflags +faststart "$game/avi/$name.mp4"
    echo "converted $name"
done
