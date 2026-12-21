# The Android toolchain, for sourcing: the newest installed NDK, build tools and platform under
# $ANDROID_HOME (default ~/Library/Android/sdk), building for 64-bit ARM phones and tablets on
# Android 8 (API 26) and later. RECAST_ANDROID_ABI=x86_64 builds for x86_64 instead, for Android
# emulators on Windows PCs, which run ARM apps only through a translator too slow for these games.
ANDROID_ABI="${RECAST_ANDROID_ABI:-arm64-v8a}"
case "$ANDROID_ABI" in
  arm64-v8a) ANDROID_TRIPLE=aarch64-linux-android; ABI_SUFFIX="" ;;
  x86_64) ANDROID_TRIPLE=x86_64-linux-android; ABI_SUFFIX=-x86_64 ;;
  *) echo "RECAST_ANDROID_ABI should be arm64-v8a (the default) or x86_64" >&2; exit 1 ;;
esac
ANDROID_HOME="${ANDROID_HOME:-$HOME/Library/Android/sdk}"
ANDROID_API=26
NDK="$(ls -d "$ANDROID_HOME"/ndk/* 2>/dev/null | sort -V | tail -1)"
BUILD_TOOLS="$(ls -d "$ANDROID_HOME"/build-tools/* 2>/dev/null | sort -V | tail -1)"
ANDROID_JAR="$(ls -d "$ANDROID_HOME"/platforms/android-*/android.jar 2>/dev/null | sort -V | tail -1)"
[ -n "$NDK" ] && [ -n "$BUILD_TOOLS" ] && [ -n "$ANDROID_JAR" ] || {
  echo "the Android build needs the SDK's NDK, build tools and a platform in $ANDROID_HOME (see README)" >&2
  exit 1
}
NDK_BIN="$NDK/toolchains/llvm/prebuilt/darwin-x86_64/bin"
GLSLC="$(ls "$NDK"/shader-tools/*/glslc 2>/dev/null | head -1)"
[ -x "$GLSLC" ] || {
  echo "the Android build needs the NDK's shader compiler ($NDK/shader-tools/*/glslc), missing from this NDK" >&2
  exit 1
}
NDK_CC="$NDK_BIN/clang --target=$ANDROID_TRIPLE$ANDROID_API -fPIC"
NDK_CXX="$NDK_BIN/clang++ --target=$ANDROID_TRIPLE$ANDROID_API -fPIC"
NDK_CMAKE="-DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake -DANDROID_ABI=$ANDROID_ABI -DANDROID_PLATFORM=$ANDROID_API"
JAVA_HOME="${JAVA_HOME:-$(brew --prefix openjdk 2>/dev/null)}"
export JAVA_HOME
[ -x "$JAVA_HOME/bin/javac" ] || {
  echo "the Android build needs a JDK: brew install openjdk (or set JAVA_HOME)" >&2
  exit 1
}
