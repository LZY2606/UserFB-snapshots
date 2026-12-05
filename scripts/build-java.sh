#!/usr/bin/env bash
# Compile all Java sources with the JDK (no external dependencies).
set -euo pipefail
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
CLASSES="$ROOT/build/classes"
mkdir -p "$CLASSES"
find "$ROOT/src/java" -name '*.java' -type f > "$ROOT/build/sources.txt"
javac -encoding UTF-8 -d "$CLASSES" @"$ROOT/build/sources.txt"
echo "JAVA_BUILD_OK classes=$CLASSES sources=$(wc -l < "$ROOT/build/sources.txt" | tr -d ' ')"
