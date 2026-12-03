#!/usr/bin/env bash
# Compila os aplicativos com janela (packages/app-*/src) em arquivos .dex.
# Uso: build_apps.sh <classpath do Shield App> <Android SDK> <saida>   (chamado pelo Gradle)
set -euo pipefail
CP="$1"; SDK="$2"; OUT="$3"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
JAR="$SDK/platforms/android-35/android.jar"
D8="$(ls -d "$SDK"/build-tools/*/d8 | sort -V | tail -1)"
JAVAC="${JAVA_HOME:+$JAVA_HOME/bin/}javac"
CLASSPATH_ARGS=()
IFS=: read -ra PARTS <<< "$CP"
for p in "${PARTS[@]}"; do [ -e "$p" ] && CLASSPATH_ARGS+=(--classpath "$p"); done
rm -rf "$OUT"; mkdir -p "$OUT"
for dir in "$ROOT"/packages/*/src; do
  name="$(basename "$(dirname "$dir")")"
  tmp="$(mktemp -d)"
  "$JAVAC" -encoding UTF-8 --release 17 -nowarn -cp "$JAR:$CP" -d "$tmp/c" "$dir"/*.java
  find "$tmp/c" -name '*.class' -print0 | xargs -0 "$D8" --release --min-api 26 --lib "$JAR" "${CLASSPATH_ARGS[@]}" --output "$tmp"
  mv "$tmp/classes.dex" "$OUT/$name.dex"
  rm -rf "$tmp"
  echo "app: $name ($(wc -c < "$OUT/$name.dex") bytes)"
done
