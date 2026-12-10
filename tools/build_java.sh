#!/usr/bin/env bash
# Creates java.lib, the library of the "java" package: compiler (ECJ), converter to Android (D8) and the shield API.
# Usage: build_java.sh <output file> [android.jar]   Without android.jar, the version the tests run on a computer.
set -euo pipefail
OUT="$1"; JAR="${2:-}"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SRC="$ROOT/packages/java"
JAVA="${JAVA_HOME:+$JAVA_HOME/bin/}"
mkdir -p "$ROOT/build"

download() {  # name, SHA-256, address and an optional mirror
  if ! echo "$2  $ROOT/build/$1" | sha256sum -c --status &> /dev/null; then
    { [ -n "${4:-}" ] && curl -fsSL --retry 2 -o "$ROOT/build/$1" "$4"; } ||
      curl -fsSL --retry 12 --retry-all-errors --retry-delay 15 -o "$ROOT/build/$1" "$3"
    echo "$2  $ROOT/build/$1" | sha256sum -c
  fi
}
ECJ=3.26.0
R8=8.7.18
download "ecj-$ECJ.jar" ac0ba5876eaf7ebb47749a0d1be179c51f194b9dd0b875d1c09e1b530f5a2db5 "https://repo1.maven.org/maven2/org/eclipse/jdt/ecj/$ECJ/ecj-$ECJ.jar" \
  "https://maven-central.storage-download.googleapis.com/maven2/org/eclipse/jdt/ecj/$ECJ/ecj-$ECJ.jar"
ECJ="$ROOT/build/ecj-$ECJ.jar"

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
mkdir -p "$TMP/lib/api" "$TMP/cls"
"${JAVA}javac" -encoding UTF-8 --release 11 -nowarn -d "$TMP/lib/api" "$SRC"/api/shield/*.java
(cd "$TMP/lib" && unzip -q "$ECJ" 'org/eclipse/jdt/internal/compiler/parser/*.rsc' 'org/eclipse/jdt/internal/compiler/parser/*.props' \
  'org/eclipse/jdt/internal/compiler/parser/unicode*/*' 'org/eclipse/jdt/internal/compiler/problem/messages.properties' about.html 2> /dev/null || [ $? = 11 ])

if [ -n "$JAR" ]; then
  download "r8-$R8.jar" 58366f77067207c39a17d469de7b05701d2877212a9c55201bcb0af43e59e903 "https://dl.google.com/dl/android/maven2/com/android/tools/r8/$R8/r8-$R8.jar"
  R8="$ROOT/build/r8-$R8.jar"
  "${JAVA}javac" -encoding UTF-8 --release 11 -nowarn -cp "$ECJ:$R8" -d "$TMP/cls" "$SRC"/compiler/*.java
  (cd "$TMP/cls" && "${JAVA}jar" cf "$TMP/build.jar" .)
  cat > "$TMP/rules" <<'RULES'
-keep class Build { public static byte[] run(...); }
-keep class com.android.tools.r8.threading.providers.** { *; }
-dontobfuscate
-dontoptimize
-dontwarn **
-ignorewarnings
-keepattributes Signature
RULES
  # only what is used: 24 MB become 8 MB
  "${JAVA}java" -Xmx1800m -cp "$R8" com.android.tools.r8.R8 --release --min-api 26 --lib "$JAR" --pg-conf "$TMP/rules" --output "$TMP/tool.zip" \
    "$TMP/build.jar" "$ECJ" "$R8" > "$TMP/log" 2>&1 || { tail -50 "$TMP/log"; exit 1; }
  [ "$(unzip -l "$TMP/tool.zip" | grep -c 'classes.*\.dex')" = 1 ] || { echo "java: the compiler no longer fits in one .dex"; exit 1; }
  unzip -q "$TMP/tool.zip" classes.dex -d "$TMP/lib"
  unzip -p "$R8" LICENSE > "$TMP/lib/LICENSE-r8"
else
  echo 'final class Dex { static byte[] of(java.util.Collection<byte[]> c) { throw new UnsupportedOperationException(); } }' > "$TMP/Dex.java"
  "${JAVA}javac" -encoding UTF-8 --release 11 -nowarn -cp "$ECJ" -d "$TMP/lib" "$SRC"/compiler/{Build,Stubs,Jdk}.java "$TMP/Dex.java"
  (cd "$TMP/lib" && unzip -qn "$ECJ" 'org/*.class')
fi
rm -f "$OUT"
(cd "$TMP/lib" && "${JAVA}jar" cMf "$OUT" .)
echo "java: library ($(wc -c < "$OUT") bytes)"
