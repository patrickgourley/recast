#!/bin/sh
# Prepares the sandboxed "My Documents" config for the native build.
# Usage: prepare_ini.sh <docs dir> <game dir>
#
# The game runs in its own fullscreen mode (relative mouse-look, the software menu cursor) at
# 1024x768, the largest mode its menus and fonts were made for: they assume 4:3, and subtitles shrink
# at higher resolutions. The host window scales that up. Texture precaching stays off: it uploads
# mesh skins before the game knows they are masked, which bakes their transparent colour in as
# solid boxes (Harry's glasses, the Privet Drive trees).
DOCS="$1"; GAME="$2"
INI="$DOCS/Harry Potter II/Game.ini"
mkdir -p "$DOCS/Harry Potter II/Save/cache"
SEED=0
if [ ! -f "$INI" ]; then
  cp "$GAME/System/Game.ini" "$GAME/System/User.ini" "$DOCS/Harry Potter II/"
  sed -i '' -e 's/^GameRenderDevice=.*/GameRenderDevice=D3DDrv.D3DRenderDevice/' "$INI"
  SEED=1
fi
# Earlier builds ran windowed or at the display's aspect ratio.
if [ "$SEED" = 1 ] || grep -q '^StartupFullscreen=False' "$INI" || grep -q '^FullscreenViewportX=1680' "$INI"; then
  sed -i '' -e 's/^StartupFullscreen=False/StartupFullscreen=True/' -e 's/^FullscreenViewportX=.*/FullscreenViewportX=1024/' \
    -e 's/^FullscreenViewportY=.*/FullscreenViewportY=768/' -e 's/^FullscreenColorBits=.*/FullscreenColorBits=32/' "$INI"
fi
sed -i '' -e 's/^UsePrecache=True/UsePrecache=False/' "$INI"
