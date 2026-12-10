#!/usr/bin/env bash
# Builds the programs delivered in packages as libraries (app/src/main/cpp/programs) for each processor.
# They never go into the APK: mkrootfs signs them and puts them into their packages (manifest "native=").
# Usage: build_native.sh <Android NDK> <Android SDK> <output>   (called by build_apps.sh)
set -euo pipefail
NDK="$1"; SDK="$2"; OUT="$3"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CMAKE="$(ls -d "$SDK"/cmake/*/bin/cmake | sort -V | tail -1)"
NINJA="$(dirname "$CMAKE")/ninja"
python3 "$ROOT/tools/gen_abi.py" --check
for a in arm64:arm64-v8a arm:armeabi-v7a x64:x86_64; do
  B="$ROOT/build/native/${a#*:}"
  "$CMAKE" -S "$ROOT/app/src/main/cpp/programs" -B "$B" -G Ninja -DCMAKE_MAKE_PROGRAM="$NINJA" \
    -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" -DANDROID_ABI="${a#*:}" \
    -DANDROID_PLATFORM=android-26 -DANDROID_STL=c++_static -DCMAKE_BUILD_TYPE=Release > /dev/null
  "$CMAKE" --build "$B" -j"$(nproc 2>/dev/null || echo 2)" > /dev/null
  mkdir -p "$OUT/native/${a%%:*}"
  for lib in "$B"/*.so; do
    gzip -9nc "$lib" > "$OUT/native/${a%%:*}/$(basename "$lib").gz"
    echo "native: ${a%%:*}/$(basename "$lib") ($(wc -c < "$lib") bytes, $(wc -c < "$OUT/native/${a%%:*}/$(basename "$lib").gz") packed)"
  done
done
