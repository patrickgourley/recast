#!/bin/sh
# Builds the Android app for one game, or the combined app for several (which starts with a game
# picker), for 64-bit ARM phones and tablets, or with RECAST_ANDROID_ABI=x86_64 for Android emulators
# on Windows PCs. The games' files aren't in the app (they'd make it gigabytes); copy each one to the
# device with platform/android/push_game.sh.
# Usage: platform/android/build_android.sh <game>[,<game>...]
#   one game:  build/<game>/<game>.apk      several: build/recast/recast.apk
#   (x86_64: <game>-x86_64.apk, recast-x86_64.apk)
# The Unreal games need recomp/build.sh <game> run first (it generates their C++). APKs are signed
# with a local debug key (build/android/debug.keystore).
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/platform/android/ndk.sh"
GAMES="$(echo "$1" | tr ',' ' ')"
[ -n "$GAMES" ] || { echo "usage: $0 <game>[,<game>...]" >&2; exit 2; }
set -- $GAMES
if [ $# -eq 1 ]; then
  . "$ROOT/games/common.sh" "$1"
  NAME="$GAME_ID"; SHOWN="$GAME_SHORT"; PACKAGE="$BUNDLE_ID"; OUTDIR="$GAME_BUILD"
else
  NAME=recast; SHOWN=Recast; PACKAGE=local.recast.app; OUTDIR="$ROOT/build/recast"
fi
PY="$ROOT/build/recomp-venv/bin/python"
DEPS="$ROOT/build/deps/android$ABI_SUFFIX"
[ -f "$DEPS/lib/libSDL3.so" ] || "$ROOT/platform/android/build_deps.sh"
RT="$ROOT/recomp/runtime"
WORK="$OUTDIR/android$ABI_SUFFIX"
OBJ="$WORK/obj"
rm -rf "$WORK/apk"
mkdir -p "$OBJ" "$WORK/apk/lib/$ANDROID_ABI" "$WORK/assets/Games" "$WORK/res/mipmap-xxxhdpi" "$WORK/classes"

# Each game's engine, then the list of games and recast's runtime, linked into libmain.so, which SDL's
# Java launcher loads after libSDL3.so.
ENGINE_OBJS="$WORK/engine-objs.txt"
: > "$ENGINE_OBJS"
export NDK_CXX RT
for g in $GAMES; do
  GOBJ="$ROOT/build/$g/android$ABI_SUFFIX/engine"
  mkdir -p "$GOBJ"
  if [ "$(. "$ROOT/games/$g/game.conf"; echo "${ENGINE:-unreal}")" = genie ]; then
    "$ROOT/engines/genie/build.sh" "$g" android "$GOBJ"
    printf '%s\n%s\n' "$GOBJ/genie.o" "$GOBJ/game_info.o" >> "$ENGINE_OBJS"
    continue
  fi
  GEN="$ROOT/build/$g/recomp"
  [ -f "$GEN/game_info.cpp" ] || { echo "run recomp/build.sh $g first" >&2; exit 1; }
  export GOBJ
  for name in $(. "$ROOT/games/$g/game.conf"; echo "$MODULES" | awk 'NF{print $1}'); do ls "$GEN/$name"/*.cpp; done | while read -r f; do
    o="$GOBJ/$(basename "$f" .cpp).o"
    echo "$o" >> "$ENGINE_OBJS"
    if [ ! -f "$o" ] || [ "$f" -nt "$o" ] || [ "$RT/x86rt.h" -nt "$o" ] || [ "$RT/x86gen.h" -nt "$o" ]; then printf '%s\0' "$f"; fi
  done | xargs -0 -P "$(sysctl -n hw.ncpu)" -n 1 sh -c '$NDK_CXX -std=c++17 -O2 -w -I"$RT" -fno-strict-aliasing -c "$1" -o "$GOBJ/$(basename "$1" .cpp).o"' sh
  $NDK_CXX -std=c++17 -O2 -w -I"$RT" -c "$GEN/game_info.cpp" -o "$GOBJ/game_info.o"
  echo "$GOBJ/game_info.o" >> "$ENGINE_OBJS"
done

# The renderer's shaders, compiled to SPIR-V for Vulkan and embedded in the runtime (spirv_shaders.h).
{
  for f in "$RT"/shaders/*.vert "$RT"/shaders/*.frag; do
    name="$(basename "$f" | tr . _)"
    "$GLSLC" --target-env=vulkan1.0 -O "$f" -o "$OBJ/$name.spv"
    # Vulkan reads SPIR-V as 32-bit words, so the bytes must be 4-byte aligned.
    printf 'alignas(4) static const Uint8 spirv_%s[] = {' "$name"
    od -An -v -tu1 "$OBJ/$name.spv" | tr -s ' \n' ',' | sed 's/^,//; s/,$//'
    printf '};\n'
  done
} > "$OBJ/spirv_shaders.h"
{
  printf '#include "game.h"\nextern "C" {\n'
  for g in $GAMES; do printf 'extern const GameInfo game_%s;\n' "$g"; done
  printf 'const GameInfo* const RecompGames[] = {'
  for g in $GAMES; do printf ' &game_%s,' "$g"; done
  printf ' };\nconst unsigned RecompGameCount = sizeof(RecompGames) / sizeof(RecompGames[0]);\n}\n'
} > "$OBJ/game_list.cpp"
$NDK_CXX -std=c++17 -O2 -w -I"$RT" -c "$OBJ/game_list.cpp" -o "$OBJ/game_list.o"
$NDK_CXX -std=c++17 -O2 -g -w -I"$RT" -I"$OBJ" -I"$DEPS/include" -c "$RT/runtime.cpp" -o "$OBJ/runtime.o"
set -- "$OBJ/game_list.o" "$OBJ/runtime.o"
while IFS= read -r o; do set -- "$@" "$o"; done < "$ENGINE_OBJS"
$NDK_CXX -shared -o "$WORK/apk/lib/$ANDROID_ABI/libmain.so" "$@" -L"$DEPS/lib" -lSDL3 -lopenal -lvorbisfile -lvorbis -logg \
  -lz -lmediandk -landroid -llog -lOpenSLES -static-libstdc++ -Wl,-z,max-page-size=16384 -Wl,--no-undefined
cp "$DEPS/lib/libSDL3.so" "$WORK/apk/lib/$ANDROID_ABI/"

# Assets: the fonts; each Unreal game's launcher and touch-control art (in Games/<id>/, unpacked at
# start-up beside the game's files); and with several games the picker's background and cards.
rm -rf "$WORK/assets"; mkdir -p "$WORK/assets/fonts"
cp "$DEPS"/fonts/Liberation*-Regular.ttf "$DEPS"/fonts/Liberation*-Bold.ttf "$WORK/assets/fonts/"
cp "$DEPS/fonts/LICENSE" "$WORK/assets/fonts/LICENSE-Liberation"
for g in $GAMES; do
  "$ROOT/platform/icon.sh" "$g"
  (
    . "$ROOT/games/common.sh" "$g"
    [ "$ENGINE" = genie ] && exit 0
    mkdir -p "$WORK/assets/Games/$g"
    cp "$LAUNCHER_EXE" "$WORK/assets/Games/$g/$GAME_EXE"
    CONTROLS="$GAME_BUILD/ios/controls.rgba"
    [ -f "$CONTROLS" ] || "$ROOT/games/$g/make_controls.sh"
    cp "$CONTROLS" "$WORK/assets/Games/$g/controls.rgba"
  )
  if [ "$NAME" = recast ]; then
    mkdir -p "$WORK/assets/Games/$g"
    "$PY" "$ROOT/platform/ios/picker_art.py" card "$ROOT/build/$g/icon.png" "$(. "$ROOT/games/$g/game.conf"; echo "${SERIES:-}")" \
      "$(. "$ROOT/games/$g/game.conf"; echo "$GAME_SHORT")" "$WORK/assets/Games/$g/card.bmp"
  fi
done
ICON="$OUTDIR/icon.png"
if [ "$NAME" = recast ]; then
  "$PY" "$ROOT/platform/ios/picker_art.py" background "$WORK/assets/picker.bmp"
  icons=""; for g in $GAMES; do icons="$icons $ROOT/build/$g/icon.png"; done
  "$PY" "$ROOT/platform/ios/picker_art.py" icon "$ICON" $icons
fi
sips -z 192 192 -s format png "$ICON" --out "$WORK/res/mipmap-xxxhdpi/ic_launcher.png" >/dev/null

# The Unreal games draw with Vulkan, so an app with any of them is only offered to devices that have it.
VULKAN_FEATURE=""
for g in $GAMES; do
  [ "$(. "$ROOT/games/$g/game.conf"; echo "${ENGINE:-unreal}")" = genie ] && continue
  VULKAN_FEATURE='<uses-feature android:name="android.hardware.vulkan.version" android:version="0x400000" android:required="true" />'
done
cat > "$WORK/AndroidManifest.xml" <<EOF
<?xml version="1.0" encoding="utf-8"?>
<manifest xmlns:android="http://schemas.android.com/apk/res/android" package="$PACKAGE"
    android:versionCode="1" android:versionName="0.1">
    <uses-feature android:glEsVersion="0x00020000" />
    <uses-feature android:name="android.hardware.touchscreen" android:required="false" />
    <uses-feature android:name="android.hardware.gamepad" android:required="false" />
    $VULKAN_FEATURE
    <application android:label="$SHOWN" android:icon="@mipmap/ic_launcher" android:allowBackup="false"
        android:theme="@android:style/Theme.NoTitleBar.Fullscreen" android:hardwareAccelerated="true"
        android:extractNativeLibs="false">
        <!-- Lets simpleperf profile the app from adb shell (Android 10 and later). -->
        <profileable android:shell="true" />
        <activity android:name="org.libsdl.app.SDLActivity" android:label="$SHOWN"
            android:screenOrientation="sensorLandscape" android:launchMode="singleInstance"
            android:windowSoftInputMode="adjustPan"
            android:alwaysRetainTaskState="true" android:preferMinimalPostProcessing="true" android:exported="true"
            android:configChanges="layoutDirection|locale|orientation|uiMode|screenLayout|screenSize|smallestScreenSize|keyboard|keyboardHidden|navigation">
            <intent-filter>
                <action android:name="android.intent.action.MAIN" />
                <category android:name="android.intent.category.LAUNCHER" />
            </intent-filter>
        </activity>
    </application>
</manifest>
EOF

# SDL's Java launcher, compiled to Dalvik bytecode.
rm -rf "$WORK/classes"; mkdir -p "$WORK/classes"
find "$DEPS/java" -name '*.java' > "$WORK/java-sources.txt"
if ! "$JAVA_HOME/bin/javac" -nowarn -Xlint:none --release 17 -cp "$ANDROID_JAR" -d "$WORK/classes" @"$WORK/java-sources.txt" \
  > "$WORK/javac.log" 2>&1; then
  cat "$WORK/javac.log" >&2
  exit 1
fi
find "$WORK/classes" -name '*.class' > "$WORK/classes.txt"
"$BUILD_TOOLS/d8" --release --min-api "$ANDROID_API" --lib "$ANDROID_JAR" --output "$WORK/apk" @"$WORK/classes.txt"

"$BUILD_TOOLS/aapt2" compile -o "$WORK/res.zip" --dir "$WORK/res"
"$BUILD_TOOLS/aapt2" link -o "$WORK/unaligned.apk" -I "$ANDROID_JAR" --manifest "$WORK/AndroidManifest.xml" \
  --min-sdk-version "$ANDROID_API" --target-sdk-version "$(basename "$(dirname "$ANDROID_JAR")" | sed 's/android-//')" \
  -A "$WORK/assets" "$WORK/res.zip"
# Native libraries are stored uncompressed (extractNativeLibs is off), and everything 16 KB aligned.
(cd "$WORK/apk" && zip -q "$WORK/unaligned.apk" classes.dex && zip -q -0 "$WORK/unaligned.apk" lib/$ANDROID_ABI/*.so)
"$BUILD_TOOLS/zipalign" -f -P 16 4 "$WORK/unaligned.apk" "$WORK/aligned.apk"
KEY="$ROOT/build/android/debug.keystore"
if [ ! -f "$KEY" ]; then
  mkdir -p "$(dirname "$KEY")"
  "$JAVA_HOME/bin/keytool" -genkeypair -keystore "$KEY" -storepass android -keypass android -alias debug \
    -keyalg RSA -keysize 2048 -validity 10000 -dname "CN=recast debug" >/dev/null 2>&1
fi
"$BUILD_TOOLS/apksigner" sign --ks "$KEY" --ks-pass pass:android --key-pass pass:android \
  --out "$OUTDIR/$NAME$ABI_SUFFIX.apk" "$WORK/aligned.apk"
echo "built $OUTDIR/$NAME$ABI_SUFFIX.apk"
