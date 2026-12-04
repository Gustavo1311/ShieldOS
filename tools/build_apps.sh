#!/usr/bin/env bash
# Compiles the apps with a window and the tools (packages/*/src) into .dex files.
# Usage: build_apps.sh <Shield App classpath> <Android SDK> <output>   (called by Gradle)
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

# Fingerprint of what the packages use from the app. "spi upgrade" only installs code built for the same one.
JAVAP="${JAVA_HOME:+$JAVA_HOME/bin/}javap"
{
  (cd "${PARTS[0]}" && find . -name '*.class' ! -name 'BuildConfig.class' | sort | xargs "$JAVAP" -protected -constants)
  "$JAVAP" -protected -constants -cp "$CP" 'com.shield.app.R$drawable'
  cat "$ROOT/app/src/main/cpp/userland/session.cpp" "$ROOT/app/src/main/cpp/userland/appvm.cpp"
} | sha256sum | cut -c1-64 > "$OUT/api"
for dir in "$ROOT"/packages/*/src; do
  name="$(basename "$(dirname "$dir")")"
  tmp="$(mktemp -d)"
  "$JAVAC" -encoding UTF-8 --release 17 -nowarn -cp "$JAR:$CP" -d "$tmp/c" "$dir"/*.java
  find "$tmp/c" -name '*.class' -print0 | xargs -0 "$D8" --release --min-api 26 --lib "$JAR" "${CLASSPATH_ARGS[@]}" --output "$tmp"
  mv "$tmp/classes.dex" "$OUT/$name.dex"
  rm -rf "$tmp"
  echo "app: $name ($(wc -c < "$OUT/$name.dex") bytes)"
done
