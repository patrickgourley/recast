#!/bin/sh
# Packages native builds as a Mac app: one game's own app, or the combined app for several (which
# starts with a game picker). Run recomp/build.sh for each game first.
# Usage: make_app.sh <game>[,<game>...]
#   one game:  build/<game>/<title>.app, settings and saves in build/<game>/docs (as platform/mac/run.sh)
#   several:   build/recast/Recast.app, settings and saves in build/recast/docs
# The apps use this checkout's game data (gamedata/<game>).
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
GAMES="$(echo "$1" | tr ',' ' ')"
[ -n "$GAMES" ] || { echo "usage: $0 <game>[,<game>...]" >&2; exit 2; }
set -- $GAMES
if [ $# -eq 1 ]; then
  . "$ROOT/games/common.sh" "$1"
  NAME="$GAME_ID"; TITLE="$GAME_TITLE"; BUNDLE="$BUNDLE_ID"; OUTDIR="$GAME_BUILD"; DOCS="$GAME_DOCS"
else
  NAME=recast; TITLE=Recast; BUNDLE=local.recast.app; OUTDIR="$ROOT/build/recast"; DOCS="${RECAST_DOCS:-$OUTDIR/docs}"
  PY="$ROOT/build/recomp-venv/bin/python"; OPENAL_MAC="$ROOT/build/deps/openal-mac"
fi
APP="$OUTDIR/$TITLE.app"
C="$APP/Contents"
rm -rf "$APP"
mkdir -p "$C/MacOS" "$C/Frameworks" "$C/Resources/Games" "$DOCS"

# The binary: a game's own build, or every game's engine linked with one runtime.
if [ $# -eq 1 ]; then
  cp "$GAME_BUILD/recomp/$GAME_ID" "$C/MacOS/$NAME-native"
else
  RT="$ROOT/recomp/runtime"
  OBJ="$OUTDIR/obj"
  mkdir -p "$OBJ"
  for g in $GAMES; do
    [ -f "$ROOT/build/$g/recomp/engine_objs.txt" ] || { echo "run recomp/build.sh $g first" >&2; exit 1; }
  done
  set --
  for g in $GAMES; do
    while IFS= read -r o; do set -- "$@" "$o"; done < "$ROOT/build/$g/recomp/engine_objs.txt"
  done
  {
    printf '#include "game.h"\nextern "C" {\n'
    for g in $GAMES; do printf 'extern const GameInfo game_%s;\n' "$g"; done
    printf 'const GameInfo* const RecompGames[] = {'
    for g in $GAMES; do printf ' &game_%s,' "$g"; done
    printf ' };\nconst unsigned RecompGameCount = sizeof(RecompGames) / sizeof(RecompGames[0]);\n}\n'
  } > "$OBJ/game_list.cpp"
  clang++ -std=c++17 -O2 -w -I"$RT" -c "$OBJ/game_list.cpp" -o "$OBJ/game_list.o"
  clang++ -std=c++17 -O1 -g -I"$RT" -I/opt/homebrew/include -I"$ROOT/third_party/SurrealEngine/Thirdparty/openal-soft/include" \
    -c "$RT/runtime.cpp" -o "$OBJ/runtime.o"
  clang++ -o "$C/MacOS/$NAME-native" "$@" "$OBJ/game_list.o" "$OBJ/runtime.o" -L/opt/homebrew/lib -lSDL3 -lvorbisfile -lvorbis -logg \
    "$OPENAL_MAC/libopenal.dylib" -Wl,-rpath,"$OPENAL_MAC" -Wl,-stack_size,0x20000000 -lz \
    -framework CoreText -framework CoreGraphics -framework CoreFoundation -framework AudioToolbox \
    -framework AVFoundation -framework CoreMedia -framework CoreVideo -framework Foundation
fi

# Each game in Resources/Games/<id>/: a link to its data, the launcher, and (with several games) its
# card for the picker.
for g in $GAMES; do
  (
    . "$ROOT/games/common.sh" "$g"
    D="$C/Resources/Games/$g"
    mkdir -p "$D"
    ln -s "$GAME_DATA" "$D/Game"
    [ "$ENGINE" = genie ] || cp "$LAUNCHER_EXE" "$D/$GAME_EXE"
    "$ROOT/platform/icon.sh" "$g"
    if [ "$NAME" = recast ]; then "$PY" "$ROOT/platform/ios/picker_art.py" card "$GAME_BUILD/icon.png" "${SERIES:-}" "$GAME_SHORT" "$D/card.bmp"; fi
  )
done
ICON="$OUTDIR/icon.png"
if [ "$NAME" = recast ]; then
  "$PY" "$ROOT/platform/ios/picker_art.py" background "$C/Resources/picker.bmp"
  icons=""; for g in $GAMES; do icons="$icons $ROOT/build/$g/icon.png"; done
  "$PY" "$ROOT/platform/ios/picker_art.py" icon "$ICON" $icons
fi

# Bundle the native libraries and point every reference at Frameworks/.
libs="/opt/homebrew/opt/sdl3/lib/libSDL3.0.dylib
/opt/homebrew/opt/libvorbis/lib/libvorbisfile.3.dylib
/opt/homebrew/opt/libvorbis/lib/libvorbis.0.dylib
/opt/homebrew/opt/libogg/lib/libogg.0.dylib
$OPENAL_MAC/libopenal.1.dylib"
for lib in $libs; do cp -L "$lib" "$C/Frameworks/"; chmod u+w "$C/Frameworks/$(basename "$lib")"; done
fix() {
  for ref in $(otool -L "$1" | awk 'NR>1{print $1}'); do
    case "$ref" in
      /opt/homebrew/*|@rpath/*) install_name_tool -change "$ref" "@executable_path/../Frameworks/$(basename "$ref")" "$1" 2>/dev/null ;;
    esac
  done
}
for f in "$C/Frameworks"/*.dylib; do install_name_tool -id "@executable_path/../Frameworks/$(basename "$f")" "$f" 2>/dev/null; fix "$f"; done
fix "$C/MacOS/$NAME-native"
install_name_tool -delete_rpath "$OPENAL_MAC" "$C/MacOS/$NAME-native" 2>/dev/null || true

cat > "$C/MacOS/$NAME" <<LAUNCH
#!/bin/sh
DIR="\$(cd "\$(dirname "\$0")" && pwd)"
DOCS="\${RECAST_DOCS:-$DOCS}"
export RECOMP_GAMES_DIR="\$DIR/../Resources/Games" RECOMP_DOCS="\$DOCS/" REFLAUNCH_NO_WINDOW=1
exec "\$DIR/$NAME-native" "\$@" >> "\$DOCS/recast.log" 2>&1
LAUNCH
chmod +x "$C/MacOS/$NAME"

cat > "$C/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>CFBundleName</key><string>$TITLE</string>
	<key>CFBundleDisplayName</key><string>$TITLE</string>
	<key>CFBundleIdentifier</key><string>$BUNDLE</string>
	<key>CFBundleExecutable</key><string>$NAME</string>
	<key>CFBundleIconFile</key><string>$NAME</string>
	<key>CFBundlePackageType</key><string>APPL</string>
	<key>CFBundleShortVersionString</key><string>0.1</string>
	<key>LSMinimumSystemVersion</key><string>13.0</string>
	<key>NSHighResolutionCapable</key><true/>
	<key>LSApplicationCategoryType</key><string>public.app-category.games</string>
</dict>
</plist>
PLIST

ICONSET="$OUTDIR/icon.iconset"
rm -rf "$ICONSET"; mkdir -p "$ICONSET"
for s in 16 32 128 256 512; do
  sips -z $s $s "$ICON" --out "$ICONSET/icon_${s}x${s}.png" >/dev/null
  sips -z $((s * 2)) $((s * 2)) "$ICON" --out "$ICONSET/icon_${s}x${s}@2x.png" >/dev/null
done
iconutil -c icns "$ICONSET" -o "$C/Resources/$NAME.icns"

codesign --force --deep -s - "$APP" >/dev/null 2>&1
echo "built $APP"
