#!/bin/sh
# Builds the iPhone and iPad app for one game, or the combined app for several (which starts with a
# game picker), from their recompiled engines (run recomp/build.sh for each first, which generates
# the C++), with the game data inside the bundle.
# Usage: platform/ios/build_ios.sh <game>[,<game>...] [device|simulator]
#   one game:  build/<game>/<game>.ipa, or build/<game>/ios/<game>-simulator.app
#   several:   build/recast/recast.ipa, or build/recast/ios/recast-simulator.app
# Device builds are unsigned; sign and install them with Sideloadly or AltStore.
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
GAMES="$(echo "$1" | tr ',' ' ')"
KIND="${2:-device}"
[ -n "$GAMES" ] || { echo "usage: $0 <game>[,<game>...] [device|simulator]" >&2; exit 2; }
case "$KIND" in
  device) SDK=iphoneos; TARGET=arm64-apple-ios17.0 ;;
  simulator) SDK=iphonesimulator; TARGET=arm64-apple-ios17.0-simulator ;;
  *) echo "usage: $0 <game>[,<game>...] [device|simulator]" >&2; exit 2 ;;
esac
set -- $GAMES
if [ $# -eq 1 ]; then
  . "$ROOT/games/common.sh" "$1"
  NAME="$GAME_ID"; SHOWN="$GAME_SHORT"; BUNDLE="$BUNDLE_ID"; OUTDIR="$GAME_BUILD"
else
  NAME=recast; SHOWN=Recast; BUNDLE=local.recast.app; OUTDIR="$ROOT/build/recast"
  PY="$ROOT/build/recomp-venv/bin/python"
fi
SYSROOT="$(xcrun --sdk $SDK --show-sdk-path)"
DEPS="$ROOT/build/deps/ios-$SDK"
[ -f "$DEPS/lib/libSDL3.a" ] || "$ROOT/platform/ios/build_deps.sh" "$KIND"
RT="$ROOT/recomp/runtime"
OBJ="$OUTDIR/ios/app-$SDK"
APP="$OUTDIR/ios/$NAME-$KIND.app"
mkdir -p "$OBJ"
CXX="xcrun --sdk $SDK clang++ -target $TARGET -isysroot $SYSROOT -std=c++17"
export CXX RT

# Each game's generated engine, in its own object folder (every game has a Core_00.cpp): compile
# whatever changed since the last build, in parallel.
for g in $GAMES; do
  GOBJ="$ROOT/build/$g/ios/engine-$SDK"
  mkdir -p "$GOBJ"
  if [ "$(. "$ROOT/games/$g/game.conf"; echo "$ENGINE")" = genie ]; then
    [ -f "$DEPS/lib/libSDL3.a" ] || "$ROOT/platform/ios/build_deps.sh" "$KIND"
    "$ROOT/engines/genie/build.sh" "$g" "$SDK" "$GOBJ"
    continue
  fi
  GEN="$ROOT/build/$g/recomp"
  [ -f "$GEN/game_info.cpp" ] || { echo "run recomp/build.sh $g first" >&2; exit 1; }
  export GOBJ
  find "$GEN" -mindepth 2 -maxdepth 2 -name "*.cpp" | while read -r f; do
    o="$GOBJ/$(basename "$f" .cpp).o"
    if [ ! -f "$o" ] || [ "$f" -nt "$o" ] || [ "$RT/x86rt.h" -nt "$o" ] || [ "$RT/x86gen.h" -nt "$o" ]; then printf '%s\0' "$f"; fi
  done | xargs -0 -P "$(sysctl -n hw.ncpu)" -n 1 sh -c '$CXX -O2 -w -I"$RT" -fno-strict-aliasing -c "$1" -o "$GOBJ/$(basename "$1" .cpp).o"' sh
  $CXX -O2 -w -I"$RT" -c "$GEN/game_info.cpp" -o "$GOBJ/game_info.o"
done

# The games in this app, and the runtime.
LIST="$OUTDIR/ios/game_list.cpp"
{
  printf '#include "game.h"\nextern "C" {\n'
  for g in $GAMES; do printf 'extern const GameInfo game_%s;\n' "$g"; done
  printf 'const GameInfo* const RecompGames[] = {'
  for g in $GAMES; do printf ' &game_%s,' "$g"; done
  printf ' };\nconst unsigned RecompGameCount = sizeof(RecompGames) / sizeof(RecompGames[0]);\n}\n'
} > "$LIST"
$CXX -O2 -w -I"$RT" -c "$LIST" -o "$OBJ/game_list.o"
$CXX -O1 -g -w -I"$RT" -I"$DEPS/include" -c "$RT/runtime.cpp" -o "$OBJ/runtime.o"
$CXX -O1 -g -fobjc-arc -x objective-c++ -c "$RT/ios_pencil.mm" -o "$OBJ/ios_pencil.o"

rm -rf "$APP"; mkdir -p "$APP/Games"
set -- "$OBJ"/*.o
for g in $GAMES; do set -- "$@" "$ROOT/build/$g/ios/engine-$SDK"/*.o; done
$CXX -o "$APP/$NAME" "$@" -L"$DEPS/lib" -lSDL3 -lopenal -lvorbisfile -lvorbis -logg -lz -framework CoreText \
  -framework UIKit -framework Foundation -framework CoreFoundation -framework CoreGraphics -framework QuartzCore \
  -framework Metal -framework GameController -framework CoreMotion -framework CoreHaptics -framework AVFoundation \
  -framework AudioToolbox -framework CoreAudio -framework CoreVideo -framework CoreBluetooth -framework CoreMedia -framework OpenGLES -framework UniformTypeIdentifiers

# Each game in Games/<id>/: its data, the launcher, the touch-control art, and (with several games)
# its card for the picker.
for g in $GAMES; do
  (
    . "$ROOT/games/common.sh" "$g"
    D="$APP/Games/$g"
    mkdir -p "$D"
    ditto "$GAME_DATA" "$D/Game"
    if [ "$ENGINE" = genie ]; then
      # Its movies are Indeo 5 AVIs, which nothing on iOS decodes: the H.264 copies beside them
      # play, and empty files keep the game's checks for the originals happy.
      find "$D/Game" -iname '*.avi' | while read -r f; do [ -e "${f%.*}.mp4" ] && : > "$f"; done
    else
      cp "$LAUNCHER_EXE" "$D/$GAME_EXE"
      CONTROLS="$GAME_BUILD/ios/controls.rgba"
      [ -f "$CONTROLS" ] || "$ROOT/games/$g/make_controls.sh"
      cp "$CONTROLS" "$D/controls.rgba"
    fi
    "$ROOT/platform/icon.sh" "$g"
    if [ "$NAME" = recast ]; then "$PY" "$ROOT/platform/ios/picker_art.py" card "$GAME_BUILD/icon.png" "${SERIES:-}" "$GAME_SHORT" "$D/card.bmp"; fi
  )
done

# The app icon, compiled into an asset catalog as Xcode does (one 1024x1024 image for every size).
ICON="$OUTDIR/icon.png"
if [ "$NAME" = recast ]; then
  "$PY" "$ROOT/platform/ios/picker_art.py" background "$APP/picker.bmp"
  icons=""; for g in $GAMES; do icons="$icons $ROOT/build/$g/icon.png"; done
  "$PY" "$ROOT/platform/ios/picker_art.py" icon "$ICON" $icons
fi
ASSETS="$OUTDIR/ios/Assets.xcassets"
rm -rf "$ASSETS"; mkdir -p "$ASSETS/AppIcon.appiconset"
sips -z 1024 1024 -s format png "$ICON" --out "$ASSETS/AppIcon.appiconset/icon.png" >/dev/null
printf '{"info":{"version":1,"author":"xcode"}}\n' > "$ASSETS/Contents.json"
printf '{"images":[{"filename":"icon.png","idiom":"universal","platform":"ios","size":"1024x1024"}],"info":{"version":1,"author":"xcode"}}\n' \
  > "$ASSETS/AppIcon.appiconset/Contents.json"
xcrun actool "$ASSETS" --compile "$APP" --platform "$SDK" --minimum-deployment-target 17.0 --app-icon AppIcon \
  --target-device iphone --target-device ipad --output-partial-info-plist "$OUTDIR/ios/icon-info.plist" >/dev/null
PLATFORM=iPhoneOS; [ "$KIND" = simulator ] && PLATFORM=iPhoneSimulator
cat > "$APP/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>CFBundleName</key><string>$NAME</string>
	<key>CFBundleDisplayName</key><string>$SHOWN</string>
	<key>CFBundleIdentifier</key><string>$BUNDLE</string>
	<key>CFBundleExecutable</key><string>$NAME</string>
	<key>CFBundlePackageType</key><string>APPL</string>
	<key>CFBundleShortVersionString</key><string>0.1</string>
	<key>CFBundleVersion</key><string>1</string>
	<key>CFBundleSupportedPlatforms</key><array><string>$PLATFORM</string></array>
	<key>MinimumOSVersion</key><string>17.0</string>
	<key>UIDeviceFamily</key><array><integer>1</integer><integer>2</integer></array>
	<key>UIRequiresFullScreen</key><true/>
	<key>UISupportedInterfaceOrientations</key><array><string>UIInterfaceOrientationLandscapeLeft</string><string>UIInterfaceOrientationLandscapeRight</string></array>
	<key>UISupportedInterfaceOrientations~ipad</key><array><string>UIInterfaceOrientationLandscapeLeft</string><string>UIInterfaceOrientationLandscapeRight</string></array>
	<key>UIStatusBarHidden</key><true/>
	<key>UIViewControllerBasedStatusBarAppearance</key><false/>
	<key>UILaunchScreen</key><dict/>
	<key>UIFileSharingEnabled</key><true/>
	<key>LSSupportsOpeningDocumentsInPlace</key><true/>
	<key>UIApplicationSupportsIndirectInputEvents</key><true/>
	<key>GCSupportsControllerUserInteraction</key><true/>
	<key>GCSupportsGameMode</key><true/>
	<key>LSApplicationCategoryType</key><string>public.app-category.games</string>
</dict>
</plist>
EOF
/usr/libexec/PlistBuddy -c "Merge $OUTDIR/ios/icon-info.plist" "$APP/Info.plist" >/dev/null

if [ "$KIND" = simulator ]; then
  codesign --force -s - "$APP"
  echo "built $APP"
else
  PAYLOAD="$OUTDIR/ios/Payload"
  rm -rf "$PAYLOAD"; mkdir -p "$PAYLOAD"
  cp -R "$APP" "$PAYLOAD/$NAME.app"
  (cd "$OUTDIR/ios" && rm -f "$OUTDIR/$NAME.ipa" && zip -qry "$OUTDIR/$NAME.ipa" Payload)
  rm -rf "$PAYLOAD"
  echo "built $OUTDIR/$NAME.ipa"
fi
