#!/bin/sh
# Packages a game's native build as build/<game>/<title>.app. The app uses this checkout's game data
# and the same settings and saves as platform/mac/run.sh (build/<game>/docs).
# Usage: make_app.sh <game>
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/games/common.sh" "$1"
APP="$GAME_BUILD/$GAME_TITLE.app"
C="$APP/Contents"
rm -rf "$APP"
mkdir -p "$C/MacOS" "$C/Frameworks" "$C/Resources" "$GAME_DOCS"

cp "$GAME_BUILD/recomp/$GAME_ID" "$C/MacOS/$GAME_ID-native"
cp "$LAUNCHER_EXE" "$C/Resources/$GAME_EXE"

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
fix "$C/MacOS/$GAME_ID-native"
install_name_tool -delete_rpath "$OPENAL_MAC" "$C/MacOS/$GAME_ID-native" 2>/dev/null || true

cat > "$C/MacOS/$GAME_ID" <<LAUNCH
#!/bin/sh
DIR="\$(cd "\$(dirname "\$0")" && pwd)"
DOCS="\${RECAST_DOCS:-$GAME_DOCS}"
export RECOMP_GAME="\${RECAST_GAME:-$GAME_DATA}" RECOMP_DOCS="\$DOCS/" RECOMP_EXE="\$DIR/../Resources/$GAME_EXE" REFLAUNCH_NO_WINDOW=1
exec "\$DIR/$GAME_ID-native" "\$@" >> "\$DOCS/recast.log" 2>&1
LAUNCH
chmod +x "$C/MacOS/$GAME_ID"

cat > "$C/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>CFBundleName</key><string>$GAME_TITLE</string>
	<key>CFBundleDisplayName</key><string>$GAME_TITLE</string>
	<key>CFBundleIdentifier</key><string>$BUNDLE_ID</string>
	<key>CFBundleExecutable</key><string>$GAME_ID</string>
	<key>CFBundleIconFile</key><string>$GAME_ID</string>
	<key>CFBundlePackageType</key><string>APPL</string>
	<key>CFBundleShortVersionString</key><string>0.1</string>
	<key>LSMinimumSystemVersion</key><string>13.0</string>
	<key>NSHighResolutionCapable</key><true/>
	<key>LSApplicationCategoryType</key><string>public.app-category.games</string>
</dict>
</plist>
PLIST

"$ROOT/platform/icon.sh" "$GAME_ID"
ICONSET="$GAME_BUILD/icon.iconset"
rm -rf "$ICONSET"; mkdir -p "$ICONSET"
for s in 16 32 128 256 512; do
  sips -z $s $s "$GAME_BUILD/icon.png" --out "$ICONSET/icon_${s}x${s}.png" >/dev/null
  sips -z $((s * 2)) $((s * 2)) "$GAME_BUILD/icon.png" --out "$ICONSET/icon_${s}x${s}@2x.png" >/dev/null
done
iconutil -c icns "$ICONSET" -o "$C/Resources/$GAME_ID.icns"

codesign --force --deep -s - "$APP" >/dev/null 2>&1
echo "built $APP"
