# The Android toolchain, for sourcing: the newest installed NDK, build tools and platform under
# $ANDROID_HOME (default ~/Library/Android/sdk), building for 64-bit ARM phones and tablets on
# Android 8 (API 26) and later.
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
NDK_CC="$NDK_BIN/clang --target=aarch64-linux-android$ANDROID_API -fPIC"
NDK_CXX="$NDK_BIN/clang++ --target=aarch64-linux-android$ANDROID_API -fPIC"
NDK_CMAKE="-DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=$ANDROID_API"
JAVA_HOME="${JAVA_HOME:-$(brew --prefix openjdk 2>/dev/null)}"
export JAVA_HOME
[ -x "$JAVA_HOME/bin/javac" ] || {
  echo "the Android build needs a JDK: brew install openjdk (or set JAVA_HOME)" >&2
  exit 1
}
