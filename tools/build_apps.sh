#!/usr/bin/env bash
# Compiles the apps with a window and the tools (packages/*/src) into .dex files.
# Usage: build_apps.sh <Shield App classpath> <Android SDK> <output> [Android NDK]   (called by Gradle)
set -euo pipefail
CP="$1"; SDK="$2"; OUT="$3"; NDK="${4:-}"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
JAR="$SDK/platforms/android-35/android.jar"
D8="$(ls -d "$SDK"/build-tools/*/d8 | sort -V | tail -1)"
JAVAC="${JAVA_HOME:+$JAVA_HOME/bin/}javac"
CLASSPATH_ARGS=()
IFS=: read -ra PARTS <<< "$CP"
for p in "${PARTS[@]}"; do [ -e "$p" ] && CLASSPATH_ARGS+=(--classpath "$p"); done
rm -rf "$OUT"; mkdir -p "$OUT"

# Fingerprint of what the packages use from the app. "spi upgrade" only installs code built for the same one.
# The session (userland/session.cpp) and the Java programs (javavm.cpp) are not part of it: they come in the
# package shield-kernel, updated together with the apps, not with the APK.
JAVAP="${JAVA_HOME:+$JAVA_HOME/bin/}javap"
{
  # only what stays in the APK: the interface (com.shield.app.ui, but T, Session, Media and Theme) comes in the
  # package shield-shell, updated together with the apps
  (cd "${PARTS[0]}" && find . -name '*.class' ! -name 'BuildConfig.class' | grep -Ev '^\./com/shield/app/ui/' | sort | xargs "$JAVAP" -protected -constants)
  (cd "${PARTS[0]}" && find ./com/shield/app/ui -maxdepth 1 -name '*.class' | grep -E '/(T|Session|Media|Theme)(\$[^/]*)?\.class$' | sort | xargs "$JAVAP" -protected -constants)
  "$JAVAP" -protected -constants -cp "$CP" 'com.shield.app.R$drawable'
} | sha256sum | cut -c1-64 > "$OUT/api"
for dir in "$ROOT"/packages/*/src; do
  name="$(basename "$(dirname "$dir")")"
  tmp="$(mktemp -d)"
  srcs=("$dir"/*.java)
  if [ "$name" = shield-shell ]; then
    # the interface carries the copies of Settings and Installer for when their packages cannot be used
    mkdir -p "$tmp/reserve"
    for f in "$ROOT/packages/app-settings/src/SettingsApp.java" "$ROOT/packages/app-installer/src/InstallerApp.java"; do
      sed 's/^package com.shield.app.ui.apps;$/package com.shield.app.ui.apps.reserve;/' "$f" > "$tmp/reserve/$(basename "$f")"
    done
    srcs+=("$tmp"/reserve/*.java)
  fi
  "$JAVAC" -encoding UTF-8 --release 17 -nowarn -cp "$JAR:$CP" -d "$tmp/c" "${srcs[@]}"
  find "$tmp/c" -name '*.class' -print0 | xargs -0 "$D8" --release --min-api 26 --lib "$JAR" "${CLASSPATH_ARGS[@]}" --output "$tmp"
  mv "$tmp/classes.dex" "$OUT/$name.dex"
  rm -rf "$tmp"
  echo "app: $name ($(wc -c < "$OUT/$name.dex") bytes)"
done

"$ROOT/tools/build_java.sh" "$OUT/java.lib" "$JAR"

# Official Tor, built for Android by the Guardian Project. Goes into the tor-* packages, never into the APK.
TOR=0.4.9.18.1
SUM=85083f2e4dcffdda46849b10cda81cbfaf7e484fb0fad3c23b91ee5f7c9ab061
AAR="$ROOT/build/tor-android-$TOR.aar"
mkdir -p "$ROOT/build"
if ! echo "$SUM  $AAR" | sha256sum -c --status &> /dev/null; then
  curl -fsSL --retry 2 -o "$AAR" "https://maven-central.storage-download.googleapis.com/maven2/info/guardianproject/tor-android/$TOR/tor-android-$TOR.aar" ||
    curl -fsSL --retry 12 --retry-all-errors --retry-delay 15 -o "$AAR" "https://repo1.maven.org/maven2/info/guardianproject/tor-android/$TOR/tor-android-$TOR.aar"
  echo "$SUM  $AAR" | sha256sum -c
fi
for a in arm64:arm64-v8a arm:armeabi-v7a x64:x86_64; do
  unzip -p "$AAR" "jni/${a#*:}/libtor.so" | gzip -9n > "$OUT/tor-${a%%:*}.gz"
done

# Véu and Shield GL: native programs of packages, built as libraries (see tools/build_native.sh)
if [ -n "$NDK" ]; then "$ROOT/tools/build_native.sh" "$NDK" "$SDK" "$OUT"; fi
