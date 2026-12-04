#!/usr/bin/env bash
# Cross-compile the runtime for Android. Usage: tools/build-android.sh [abi] [api]
# Needs ANDROID_NDK_HOME (e.g. ~/Library/Android/sdk/ndk/<version>) and cmake.
set -euo pipefail
ABI="${1:-arm64-v8a}"
API="${2:-29}"
: "${ANDROID_NDK_HOME:?set ANDROID_NDK_HOME to your NDK directory}"
OUT="build/android-${ABI}"
cmake -S . -B "$OUT" \
  -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI="$ABI" -DANDROID_PLATFORM="android-${API}" -DCMAKE_BUILD_TYPE=Release
cmake --build "$OUT" -j
echo "Built: $OUT/runtime/inferno-hello"
