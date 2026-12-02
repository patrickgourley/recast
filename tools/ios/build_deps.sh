#!/bin/sh
# Builds the native libraries the iPad build links (SDL3, OpenAL Soft, libogg, libvorbis) as static
# arm64 libraries for the device and the Simulator.
# Usage: tools/ios/build_deps.sh [device|simulator|all]
set -e
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
SRC="$ROOT/build/ios/src"
SDL_VERSION=3.4.20 OGG_VERSION=1.3.5 VORBIS_VERSION=1.3.7
mkdir -p "$SRC"
fetch() {
  [ -d "$SRC/$2" ] && return
  curl -fsSL "$1" -o "$SRC/$2.tar.gz"
  tar xzf "$SRC/$2.tar.gz" -C "$SRC"
}
fetch "https://github.com/libsdl-org/SDL/releases/download/release-$SDL_VERSION/SDL3-$SDL_VERSION.tar.gz" "SDL3-$SDL_VERSION"
fetch "https://downloads.xiph.org/releases/ogg/libogg-$OGG_VERSION.tar.gz" "libogg-$OGG_VERSION"
fetch "https://downloads.xiph.org/releases/vorbis/libvorbis-$VORBIS_VERSION.tar.gz" "libvorbis-$VORBIS_VERSION"

# The Simulator's virtual GPU doesn't report Apple GPU family 3, which SDL_GPU requires on iOS; the
# features the game uses work there, so accept it for Simulator builds (devices are unaffected).
METAL="$SRC/SDL3-$SDL_VERSION/src/gpu/metal/SDL_gpu_metal.m"
if ! grep -q "TARGET_OS_SIMULATOR" "$METAL"; then
  python3 - "$METAL" <<'PY'
import sys
p = sys.argv[1]; s = open(p).read()
old = "            hasHardwareSupport = [device supportsFamily:MTLGPUFamilyApple3];\n"
assert old in s
s = s.replace(old, "#if TARGET_OS_SIMULATOR\n            hasHardwareSupport = true;\n#else\n" + old + "#endif\n", 1)
open(p, "w").write(s)
PY
fi

build() {
  sdk="$1"
  PREFIX="$ROOT/build/ios/deps-$sdk"
  B="$ROOT/build/ios/build-$sdk"
  common="-G Ninja -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT=$sdk -DCMAKE_OSX_ARCHITECTURES=arm64
    -DCMAKE_OSX_DEPLOYMENT_TARGET=17.0 -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF
    -DCMAKE_INSTALL_PREFIX=$PREFIX -DCMAKE_PREFIX_PATH=$PREFIX -DCMAKE_FIND_ROOT_PATH=$PREFIX -DCMAKE_POLICY_VERSION_MINIMUM=3.5"
  cmake -S "$SRC/SDL3-$SDL_VERSION" -B "$B/sdl" $common -DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_TEST_LIBRARY=OFF -DSDL_EXAMPLES=OFF
  cmake --build "$B/sdl" && cmake --install "$B/sdl"
  cmake -S "$SRC/libogg-$OGG_VERSION" -B "$B/ogg" $common -DINSTALL_DOCS=OFF
  cmake --build "$B/ogg" && cmake --install "$B/ogg"
  cmake -S "$SRC/libvorbis-$VORBIS_VERSION" -B "$B/vorbis" $common -DOGG_INCLUDE_DIR="$PREFIX/include" -DOGG_LIBRARY="$PREFIX/lib/libogg.a"
  cmake --build "$B/vorbis" && cmake --install "$B/vorbis"
  cmake -S "$ROOT/third_party/SurrealEngine/Thirdparty/openal-soft" -B "$B/openal" $common -DLIBTYPE=STATIC \
    -DALSOFT_UTILS=OFF -DALSOFT_EXAMPLES=OFF -DALSOFT_TESTS=OFF -DALSOFT_INSTALL=ON -DALSOFT_REQUIRE_COREAUDIO=ON
  cmake --build "$B/openal" && cmake --install "$B/openal"
}

case "${1:-all}" in
  device) build iphoneos ;;
  simulator) build iphonesimulator ;;
  all) build iphoneos; build iphonesimulator ;;
esac
