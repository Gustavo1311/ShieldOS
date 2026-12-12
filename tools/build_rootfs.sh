#!/usr/bin/env bash
# Shield OS - creates shieldos.zip (the system the app downloads on first use).
# Usage: tools/build_rootfs.sh [output.zip] [info_file] [download_url] [dex_dir] [build]
#  info_file: receives "url=", "sha256=" and "size=" and goes inside the APK,
#  so the app can download the zip and check it is exactly this one.
#  SHIELD_PREV_INDEX: the packages.idx published last; packages whose content did not change keep their version,
#  so an update only brings what changed (without it, every package gets this build).
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="${1:-$ROOT/build/shieldos.zip}"
INFO="${2:-}"
URL="${3:-}"
DEX="${4:-}"
NUM="${5:-0}"
BUILD="$ROOT/build/tools"

cmake -S "$ROOT/tools" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release > /dev/null
cmake --build "$BUILD" -j"$(nproc 2>/dev/null || echo 2)" > /dev/null
mkdir -p "$(dirname "$OUT")" "$ROOT/build/keys"
PREV=()
if [ -n "${SHIELD_PREV_INDEX:-}" ] && [ -f "$SHIELD_PREV_INDEX" ]; then PREV=("$SHIELD_PREV_INDEX"); fi
"$BUILD/mkrootfs" "$ROOT/rootfs" "$ROOT/packages" "$OUT" "$ROOT/build/keys" "$DEX" "$NUM" ${PREV[@]+"${PREV[@]}"}

if [ -n "$INFO" ]; then
  mkdir -p "$(dirname "$INFO")"
  SHA="$(sha256sum "$OUT" | cut -d' ' -f1)"
  SIZE="$(wc -c < "$OUT" | tr -d ' ')"
  # appkey: the only key accepted for apps with a window
  printf 'url=%s\nsha256=%s\nsize=%s\nappkey=%s\n' "$URL" "$SHA" "$SIZE" "$(cut -c1-64 "$ROOT/build/keys/shield-official.pub")" > "$INFO"
  echo "rootfs: $OUT ($SIZE bytes, sha256 $SHA)"
fi
