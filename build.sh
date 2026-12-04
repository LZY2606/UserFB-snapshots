#!/usr/bin/env bash
# Compile the zero-dependency Java server (JDK 17+; developed on JDK 21).
set -euo pipefail
cd "$(dirname "$0")"
OUT=build/classes
rm -rf "$OUT"
mkdir -p "$OUT"
find server/src/main/java -name '*.java' -print0 | xargs -0 javac -d "$OUT"
echo "Compiled into $OUT"
