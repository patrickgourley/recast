#!/bin/sh
# Builds what the Android builds link and bundle into build/deps/android: SDL3 (a shared library, which
# SDL's Java launcher loads by name), and static OpenAL Soft, libogg and libvorbis; plus stb_truetype and
# the Liberation fonts for the Age of Empires games' text (metric-compatible with Arial, Times New Roman
# and Courier New, which Windows drew it with). Usage: platform/android/build_deps.sh
# With RECAST_ANDROID_ABI=x86_64 (platform/android/ndk.sh), into build/deps/android-x86_64.
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
. "$ROOT/platform/android/ndk.sh"
SRC="$ROOT/build/deps/src"
PREFIX="$ROOT/build/deps/android$ABI_SUFFIX"
B="$ROOT/build/deps/android-build$ABI_SUFFIX"
SDL_VERSION=3.4.20 OGG_VERSION=1.3.5 VORBIS_VERSION=1.3.7 FONTS_VERSION=2.1.5
mkdir -p "$SRC" "$PREFIX/lib" "$PREFIX/fonts" "$ROOT/build/deps/stb"
fetch() {
  [ -d "$SRC/$2" ] && return
  curl -fsSL "$1" -o "$SRC/$2.tar.gz"
  tar xzf "$SRC/$2.tar.gz" -C "$SRC"
}
fetch "https://github.com/libsdl-org/SDL/releases/download/release-$SDL_VERSION/SDL3-$SDL_VERSION.tar.gz" "SDL3-$SDL_VERSION"
fetch "https://downloads.xiph.org/releases/ogg/libogg-$OGG_VERSION.tar.gz" "libogg-$OGG_VERSION"
fetch "https://downloads.xiph.org/releases/vorbis/libvorbis-$VORBIS_VERSION.tar.gz" "libvorbis-$VORBIS_VERSION"
fetch "https://github.com/liberationfonts/liberation-fonts/files/7261482/liberation-fonts-ttf-$FONTS_VERSION.tar.gz" \
  "liberation-fonts-ttf-$FONTS_VERSION"
[ -f "$ROOT/build/deps/stb/stb_truetype.h" ] ||
  curl -fsSL https://raw.githubusercontent.com/nothings/stb/master/stb_truetype.h -o "$ROOT/build/deps/stb/stb_truetype.h"
cp "$SRC/liberation-fonts-ttf-$FONTS_VERSION"/Liberation*.ttf "$SRC/liberation-fonts-ttf-$FONTS_VERSION/LICENSE" "$PREFIX/fonts/"

common="-G Ninja $NDK_CMAKE -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=$PREFIX -DCMAKE_PREFIX_PATH=$PREFIX
  -DCMAKE_FIND_ROOT_PATH=$PREFIX -DCMAKE_POLICY_VERSION_MINIMUM=3.5"
cmake -S "$SRC/SDL3-$SDL_VERSION" -B "$B/sdl" $common -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TEST_LIBRARY=OFF -DSDL_EXAMPLES=OFF
cmake --build "$B/sdl" && cmake --install "$B/sdl"
cmake -S "$SRC/libogg-$OGG_VERSION" -B "$B/ogg" $common -DBUILD_SHARED_LIBS=OFF -DINSTALL_DOCS=OFF
cmake --build "$B/ogg" && cmake --install "$B/ogg"
cmake -S "$SRC/libvorbis-$VORBIS_VERSION" -B "$B/vorbis" $common -DBUILD_SHARED_LIBS=OFF \
  -DOGG_INCLUDE_DIR="$PREFIX/include" -DOGG_LIBRARY="$PREFIX/lib/libogg.a"
cmake --build "$B/vorbis" && cmake --install "$B/vorbis"
"$ROOT/tools/fetch_surrealengine.sh" >/dev/null
cmake -S "$ROOT/third_party/SurrealEngine/Thirdparty/openal-soft" -B "$B/openal" $common -DLIBTYPE=STATIC \
  -DALSOFT_UTILS=OFF -DALSOFT_EXAMPLES=OFF -DALSOFT_TESTS=OFF -DALSOFT_INSTALL=ON
cmake --build "$B/openal" && cmake --install "$B/openal"
# SDL's Java side (SDLActivity and friends), compiled into each app. Its thread, which runs the game,
# gets a 256 MB stack: guest recursion runs on the host stack (as on iOS, recomp/runtime/large_stack.inc),
# and Android's runtime won't call Java from a stack it didn't make, so it can't be swapped later.
rm -rf "$PREFIX/java" && cp -R "$SRC/SDL3-$SDL_VERSION/android-project/app/src/main/java" "$PREFIX/java"
python3 - "$PREFIX/java/org/libsdl/app/SDLActivity.java" <<'PY'
import sys
p = sys.argv[1]; s = open(p).read()
old = 'mSDLThread = new Thread(new SDLMain(), "SDLThread");'
assert old in s
open(p, "w").write(s.replace(old, 'mSDLThread = new Thread(null, new SDLMain(), "SDLThread", 256L << 20);'))
PY
echo "built $PREFIX"
