#!/bin/sh
# Rise of Rome's app icon (build/aoe1ror/icon.png): the logo from its main menu over a blurred copy of the menu,
# captured from the Mac build (in a window for a few seconds: the game can't draw without one).
# Without the Mac build, the icon in its executable.
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/games/common.sh" aoe1ror
mkdir -p "$GAME_BUILD"
WORK="$GAME_BUILD/icon-capture"
if [ -x "$GAME_BUILD/recomp/aoe1ror" ]; then
  rm -rf "$WORK"; mkdir -p "$WORK"
  AOE_GAME=aoe1ror AOE_ARGS=NOSTARTUP "$ROOT/engines/genie/tools/drive.sh" "$WORK" 30 "wait 6000; shot menu; quit" >/dev/null 2>&1 || true
fi
if [ -f "$WORK/menu.png" ]; then
  "$PY" - "$WORK/menu.png" "$GAME_BUILD/icon.png" <<'PY'
import sys
from PIL import Image, ImageDraw, ImageEnhance, ImageFilter
menu = Image.open(sys.argv[1]).convert("RGB")
icon = menu.crop((0, 0, 600, 600)).resize((1024, 1024), Image.LANCZOS).filter(ImageFilter.GaussianBlur(18))
icon = ImageEnhance.Brightness(icon).enhance(0.55)
logo = menu.crop((226, 0, 566, 205))
width = 940
logo = logo.resize((width, width * logo.height // logo.width), Image.LANCZOS)
mask = Image.new("L", logo.size, 0)
ImageDraw.Draw(mask).rectangle((40, 30, logo.width - 40, logo.height - 30), fill=255)
icon.paste(logo, ((1024 - width) // 2, (1024 - logo.height) // 2), mask.filter(ImageFilter.GaussianBlur(28)))
icon.save(sys.argv[2])
PY
else
  "$PY" "$ROOT/recomp/exe_icon.py" "$GAME_DATA/$GAME_EXE" "$GAME_BUILD/icon.png"
fi
echo "built $GAME_BUILD/icon.png"
