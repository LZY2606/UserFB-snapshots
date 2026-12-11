#!/usr/bin/env bash
# Build the library sources with the system C compiler and encode a few large frames.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
out="${TMPDIR:-/tmp}/cgif-demo.$$"
mkdir -p "$out"
trap 'rm -rf "$out"' EXIT
${CC:-cc} -O2 -std=c99 -I"$root/inc" -o "$out/bigframe_demo" "$root/tools/bigframe_demo.c" "$root"/src/*.c -lm
for k in photo noise interlaced; do
  "$out/bigframe_demo" "$k" 4000 3000 "$out/$k.gif"
done
