#!/bin/sh
# Builds the iPad app from the recompiled engine (run tools/recomp/build.sh first, which generates the
# C++), with the game data inside the bundle.
# Usage: tools/ios/build_ios.sh [device|simulator]
#   device:    build/ios/HP2-device.app and build/ios/HP2-unsigned.ipa (sign/install with Sideloadly)
#   simulator: build/ios/HP2-simulator.app (ad-hoc signed)
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
KIND="${1:-device}"
case "$KIND" in
  device) SDK=iphoneos; TARGET=arm64-apple-ios17.0 ;;
  simulator) SDK=iphonesimulator; TARGET=arm64-apple-ios17.0-simulator ;;
  *) echo "usage: $0 [device|simulator]" >&2; exit 2 ;;
esac
SYSROOT="$(xcrun --sdk $SDK --show-sdk-path)"
DEPS="$ROOT/build/ios/deps-$SDK"
[ -f "$DEPS/lib/libSDL3.a" ] || "$ROOT/tools/ios/build_deps.sh" "$KIND"
GEN="$ROOT/build/recomp"
RT="$ROOT/tools/recomp/runtime"
OBJ="$ROOT/build/ios/obj-$SDK"
APP="$ROOT/build/ios/HP2-$KIND.app"
mkdir -p "$OBJ"
CXX="xcrun --sdk $SDK clang++ -target $TARGET -isysroot $SYSROOT -std=c++17"

# The generated engine: compile whatever changed since the last build, in parallel.
export CXX OBJ RT
find "$GEN" -mindepth 2 -maxdepth 2 -name "*.cpp" | while read -r f; do
  o="$OBJ/$(basename "$f" .cpp).o"
  if [ ! -f "$o" ] || [ "$f" -nt "$o" ] || [ "$RT/x86rt.h" -nt "$o" ] || [ "$RT/x86gen.h" -nt "$o" ]; then echo "$f"; fi
done | xargs -P "$(sysctl -n hw.ncpu)" -n 1 sh -c '$CXX -O2 -w -I"$RT" -fno-strict-aliasing -c "$1" -o "$OBJ/$(basename "$1" .cpp).o"' sh
$CXX -O2 -w -I"$RT" -x c++ -c "$GEN/modules.c" -o "$OBJ/modules.o"
$CXX -O1 -g -w -I"$RT" -I"$DEPS/include" -c "$RT/runtime.cpp" -o "$OBJ/runtime.o"
$CXX -O1 -g -fobjc-arc -x objective-c++ -c "$RT/ios_pencil.mm" -o "$OBJ/ios_pencil.o"

rm -rf "$APP"; mkdir -p "$APP"
$CXX -o "$APP/HP2" "$OBJ"/*.o -L"$DEPS/lib" -lSDL3 -lopenal -lvorbisfile -lvorbis -logg \
  -framework UIKit -framework Foundation -framework CoreFoundation -framework CoreGraphics -framework QuartzCore \
  -framework Metal -framework GameController -framework CoreMotion -framework CoreHaptics -framework AVFoundation \
  -framework AudioToolbox -framework CoreAudio -framework CoreVideo -framework CoreBluetooth -framework CoreMedia -framework OpenGLES -framework UniformTypeIdentifiers

rsync -a --delete "$ROOT/gamedata/hp2/" "$APP/Game/"
cp "$ROOT/build/reflaunch/Game.exe" "$APP/Game.exe"
[ -f "$ROOT/build/ios/controls.rgba" ] || "$ROOT/tools/ios/make_controls.sh"
cp "$ROOT/build/ios/controls.rgba" "$APP/controls.rgba"
if [ -f "$ROOT/build/recomp/HP2.png" ]; then
  for s in 120 152 167 180 1024; do sips -z $s $s "$ROOT/build/recomp/HP2.png" --out "$APP/AppIcon$s.png" >/dev/null; done
fi
PLATFORM=iPhoneOS; [ "$KIND" = simulator ] && PLATFORM=iPhoneSimulator
cat > "$APP/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>CFBundleName</key><string>HP2</string>
	<key>CFBundleDisplayName</key><string>Chamber of Secrets</string>
	<key>CFBundleIdentifier</key><string>local.ue1pad.hp2</string>
	<key>CFBundleExecutable</key><string>HP2</string>
	<key>CFBundlePackageType</key><string>APPL</string>
	<key>CFBundleShortVersionString</key><string>0.1</string>
	<key>CFBundleVersion</key><string>1</string>
	<key>CFBundleSupportedPlatforms</key><array><string>$PLATFORM</string></array>
	<key>CFBundleIcons</key><dict><key>CFBundlePrimaryIcon</key><dict><key>CFBundleIconFiles</key>
		<array><string>AppIcon120</string><string>AppIcon180</string></array></dict></dict>
	<key>CFBundleIcons~ipad</key><dict><key>CFBundlePrimaryIcon</key><dict><key>CFBundleIconFiles</key>
		<array><string>AppIcon120</string><string>AppIcon152</string><string>AppIcon167</string></array></dict></dict>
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

if [ "$KIND" = simulator ]; then
  codesign --force -s - "$APP"
  echo "built $APP"
else
  rm -rf "$ROOT/build/ios/Payload"; mkdir -p "$ROOT/build/ios/Payload"
  cp -R "$APP" "$ROOT/build/ios/Payload/HP2.app"
  (cd "$ROOT/build/ios" && rm -f HP2-unsigned.ipa && zip -qry HP2-unsigned.ipa Payload)
  rm -rf "$ROOT/build/ios/Payload"
  echo "built $ROOT/build/ios/HP2-unsigned.ipa"
fi
