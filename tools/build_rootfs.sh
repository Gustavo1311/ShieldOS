#!/usr/bin/env bash
# Shield OS - gera o shieldos.zip (sistema pre-instalado) que vai dentro do APK.
# Uso: tools/build_rootfs.sh [saida.zip]
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="${1:-$ROOT/app/src/main/assets/shieldos.zip}"
BUILD="$ROOT/build/tools"

cmake -S "$ROOT/tools" -B "$BUILD" -DCMAKE_BUILD_TYPE=Release > /dev/null
cmake --build "$BUILD" -j"$(nproc 2>/dev/null || echo 2)" > /dev/null
mkdir -p "$(dirname "$OUT")" "$ROOT/build/keys"
"$BUILD/mkrootfs" "$ROOT/rootfs" "$ROOT/packages" "$OUT" "$ROOT/build/keys"
