#!/bin/sh
# Builds a game's iPhone and iPad app from its recompiled engine (run recomp/build.sh first, which
# generates the C++), with the game data inside the bundle.
# Usage: platform/ios/build_ios.sh <game> [device|simulator]
#   device:    build/<game>/<game>.ipa (unsigned; sign and install with Sideloadly or AltStore)
#   simulator: build/<game>/ios/<game>-simulator.app (ad-hoc signed)
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/games/common.sh" "$1"
KIND="${2:-device}"
case "$KIND" in
  device) SDK=iphoneos; TARGET=arm64-apple-ios17.0 ;;
  simulator) SDK=iphonesimulator; TARGET=arm64-apple-ios17.0-simulator ;;
  *) echo "usage: $0 <game> [device|simulator]" >&2; exit 2 ;;
esac
SYSROOT="$(xcrun --sdk $SDK --show-sdk-path)"
DEPS="$ROOT/build/deps/ios-$SDK"
[ -f "$DEPS/lib/libSDL3.a" ] || "$ROOT/platform/ios/build_deps.sh" "$KIND"
GEN="$GAME_BUILD/recomp"
RT="$ROOT/recomp/runtime"
OBJ="$GAME_BUILD/ios/obj-$SDK"
APP="$GAME_BUILD/ios/$GAME_ID-$KIND.app"
mkdir -p "$OBJ"
CXX="xcrun --sdk $SDK clang++ -target $TARGET -isysroot $SYSROOT -std=c++17"

# The generated engine: compile whatever changed since the last build, in parallel.
export CXX OBJ RT
find "$GEN" -mindepth 2 -maxdepth 2 -name "*.cpp" | while read -r f; do
  o="$OBJ/$(basename "$f" .cpp).o"
  if [ ! -f "$o" ] || [ "$f" -nt "$o" ] || [ "$RT/x86rt.h" -nt "$o" ] || [ "$RT/x86gen.h" -nt "$o" ]; then echo "$f"; fi
done | xargs -P "$(sysctl -n hw.ncpu)" -n 1 sh -c '$CXX -O2 -w -I"$RT" -fno-strict-aliasing -c "$1" -o "$OBJ/$(basename "$1" .cpp).o"' sh
$CXX -O2 -w -I"$RT" -x c++ -c "$GEN/modules.c" -o "$OBJ/modules.o"
$CXX -O1 -g -w -I"$RT" -I"$GEN" -I"$DEPS/include" -c "$RT/runtime.cpp" -o "$OBJ/runtime.o"
$CXX -O1 -g -fobjc-arc -x objective-c++ -c "$RT/ios_pencil.mm" -o "$OBJ/ios_pencil.o"

rm -rf "$APP"; mkdir -p "$APP"
$CXX -o "$APP/$GAME_ID" "$OBJ"/*.o -L"$DEPS/lib" -lSDL3 -lopenal -lvorbisfile -lvorbis -logg \
  -framework UIKit -framework Foundation -framework CoreFoundation -framework CoreGraphics -framework QuartzCore \
  -framework Metal -framework GameController -framework CoreMotion -framework CoreHaptics -framework AVFoundation \
  -framework AudioToolbox -framework CoreAudio -framework CoreVideo -framework CoreBluetooth -framework CoreMedia -framework OpenGLES -framework UniformTypeIdentifiers

rsync -a --delete "$GAME_DATA/" "$APP/Game/"
cp "$LAUNCHER_EXE" "$APP/$GAME_EXE"
CONTROLS="$GAME_BUILD/ios/controls.rgba"
[ -f "$CONTROLS" ] || "$ROOT/games/$GAME_ID/make_controls.sh"
cp "$CONTROLS" "$APP/controls.rgba"
# The app icon, compiled into an asset catalog as Xcode does (one 1024x1024 image for every size).
"$ROOT/platform/icon.sh" "$GAME_ID"
ASSETS="$GAME_BUILD/ios/Assets.xcassets"
rm -rf "$ASSETS"; mkdir -p "$ASSETS/AppIcon.appiconset"
sips -z 1024 1024 -s format png "$GAME_BUILD/icon.png" --out "$ASSETS/AppIcon.appiconset/icon.png" >/dev/null
printf '{"info":{"version":1,"author":"xcode"}}\n' > "$ASSETS/Contents.json"
printf '{"images":[{"filename":"icon.png","idiom":"universal","platform":"ios","size":"1024x1024"}],"info":{"version":1,"author":"xcode"}}\n' \
  > "$ASSETS/AppIcon.appiconset/Contents.json"
xcrun actool "$ASSETS" --compile "$APP" --platform "$SDK" --minimum-deployment-target 17.0 --app-icon AppIcon \
  --target-device iphone --target-device ipad --output-partial-info-plist "$GAME_BUILD/ios/icon-info.plist" >/dev/null
PLATFORM=iPhoneOS; [ "$KIND" = simulator ] && PLATFORM=iPhoneSimulator
cat > "$APP/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>CFBundleName</key><string>$GAME_ID</string>
	<key>CFBundleDisplayName</key><string>$GAME_SHORT</string>
	<key>CFBundleIdentifier</key><string>$BUNDLE_ID</string>
	<key>CFBundleExecutable</key><string>$GAME_ID</string>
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
/usr/libexec/PlistBuddy -c "Merge $GAME_BUILD/ios/icon-info.plist" "$APP/Info.plist" >/dev/null

if [ "$KIND" = simulator ]; then
  codesign --force -s - "$APP"
  echo "built $APP"
else
  PAYLOAD="$GAME_BUILD/ios/Payload"
  rm -rf "$PAYLOAD"; mkdir -p "$PAYLOAD"
  cp -R "$APP" "$PAYLOAD/$GAME_ID.app"
  (cd "$GAME_BUILD/ios" && rm -f "$GAME_BUILD/$GAME_ID.ipa" && zip -qry "$GAME_BUILD/$GAME_ID.ipa" Payload)
  rm -rf "$PAYLOAD"
  echo "built $GAME_BUILD/$GAME_ID.ipa"
fi
