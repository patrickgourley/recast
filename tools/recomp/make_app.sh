#!/bin/sh
# Packages the native build as build/Harry Potter and the Chamber of Secrets.app.
# The app uses this checkout's game data (gamedata/hp2) and the same sandboxed
# "My Documents" (build/recomp-docs) as tools/recomp/run.sh, so saves and settings are shared.
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
APP="$ROOT/build/Harry Potter and the Chamber of Secrets.app"
C="$APP/Contents"
rm -rf "$APP"
mkdir -p "$C/MacOS" "$C/Frameworks" "$C/Resources"

cp "$ROOT/build/recomp/hp2native" "$C/MacOS/hp2native"
cp "$ROOT/build/reflaunch/Game.exe" "$C/Resources/Game.exe"
cp "$ROOT/tools/recomp/prepare_ini.sh" "$C/Resources/prepare_ini.sh"

# Bundle the native libraries and point every reference at Frameworks/.
libs="/opt/homebrew/opt/sdl3/lib/libSDL3.0.dylib
/opt/homebrew/opt/libvorbis/lib/libvorbisfile.3.dylib
/opt/homebrew/opt/libvorbis/lib/libvorbis.0.dylib
/opt/homebrew/opt/libogg/lib/libogg.0.dylib
$ROOT/build/macos/Thirdparty/openal-soft/libopenal.1.dylib"
for lib in $libs; do cp -L "$lib" "$C/Frameworks/"; chmod u+w "$C/Frameworks/$(basename "$lib")"; done
fix() {
  for ref in $(otool -L "$1" | awk 'NR>1{print $1}'); do
    case "$ref" in
      /opt/homebrew/*|@rpath/*) install_name_tool -change "$ref" "@executable_path/../Frameworks/$(basename "$ref")" "$1" 2>/dev/null ;;
    esac
  done
}
for f in "$C/Frameworks"/*.dylib; do install_name_tool -id "@executable_path/../Frameworks/$(basename "$f")" "$f"; fix "$f"; done
fix "$C/MacOS/hp2native"
install_name_tool -delete_rpath "$ROOT/build/macos/Thirdparty/openal-soft" "$C/MacOS/hp2native" 2>/dev/null || true

cat > "$C/MacOS/HP2" <<EOF
#!/bin/sh
DIR="\$(cd "\$(dirname "\$0")" && pwd)"
GAME="\${HP2_GAME:-$ROOT/gamedata/hp2}"
DOCS="\${HP2_DOCS:-$ROOT/build/recomp-docs}"
"\$DIR/../Resources/prepare_ini.sh" "\$DOCS" "\$GAME"
export RECOMP_GAME="\$GAME" RECOMP_DOCS="\$DOCS/" RECOMP_EXE="\$DIR/../Resources/Game.exe" REFLAUNCH_NO_WINDOW=1
export REFLAUNCH_SAVE0='C:\\users\\Player\\My Documents\\Harry Potter II\\Save\\Save0.usa'
exec "\$DIR/hp2native" "\$@" >> "\$DOCS/hp2native.log" 2>&1
EOF
chmod +x "$C/MacOS/HP2"

cat > "$C/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>CFBundleName</key><string>Harry Potter and the Chamber of Secrets</string>
	<key>CFBundleDisplayName</key><string>Harry Potter and the Chamber of Secrets</string>
	<key>CFBundleIdentifier</key><string>local.ue1pad.hp2</string>
	<key>CFBundleExecutable</key><string>HP2</string>
	<key>CFBundleIconFile</key><string>HP2</string>
	<key>CFBundlePackageType</key><string>APPL</string>
	<key>CFBundleShortVersionString</key><string>0.1</string>
	<key>LSMinimumSystemVersion</key><string>13.0</string>
	<key>NSHighResolutionCapable</key><true/>
	<key>LSApplicationCategoryType</key><string>public.app-category.games</string>
</dict>
</plist>
EOF

# The game's own icon from Game.exe.
if "$ROOT/build/recomp-venv/bin/python" "$ROOT/tools/recomp/exe_icon.py" "$ROOT/gamedata/hp2/System/Game.exe" "$ROOT/build/recomp/HP2.png" 2>/dev/null; then
  ICONSET="$ROOT/build/recomp/HP2.iconset"
  rm -rf "$ICONSET"; mkdir -p "$ICONSET"
  for s in 16 32 128 256 512; do
    sips -z $s $s "$ROOT/build/recomp/HP2.png" --out "$ICONSET/icon_${s}x${s}.png" >/dev/null
    sips -z $((s * 2)) $((s * 2)) "$ROOT/build/recomp/HP2.png" --out "$ICONSET/icon_${s}x${s}@2x.png" >/dev/null
  done
  iconutil -c icns "$ICONSET" -o "$C/Resources/HP2.icns"
fi

codesign --force --deep -s - "$APP" >/dev/null 2>&1
echo "built $APP"
