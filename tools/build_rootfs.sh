#!/usr/bin/env bash
# Shield OS - gera o shieldos.zip (sistema que o app baixa no primeiro uso).
# Uso: tools/build_rootfs.sh [saida.zip] [arquivo_info] [url_de_download]
#  arquivo_info: recebe "url=", "sha256=" e "size=" e vai dentro do APK,
#  para o app baixar o zip e conferir que e exatamente este.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="${1:-$ROOT/build/shieldos.zip}"
INFO="${2:-}"
URL="${3:-}"
BUILD="$ROOT/build/tools"

cmake -S "$ROOT/tools" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release > /dev/null
cmake --build "$BUILD" -j"$(nproc 2>/dev/null || echo 2)" > /dev/null
mkdir -p "$(dirname "$OUT")" "$ROOT/build/keys"
"$BUILD/mkrootfs" "$ROOT/rootfs" "$ROOT/packages" "$OUT" "$ROOT/build/keys"

if [ -n "$INFO" ]; then
  mkdir -p "$(dirname "$INFO")"
  SHA="$(sha256sum "$OUT" | cut -d' ' -f1)"
  SIZE="$(wc -c < "$OUT" | tr -d ' ')"
  printf 'url=%s\nsha256=%s\nsize=%s\n' "$URL" "$SHA" "$SIZE" > "$INFO"
  echo "rootfs: $OUT ($SIZE bytes, sha256 $SHA)"
fi
