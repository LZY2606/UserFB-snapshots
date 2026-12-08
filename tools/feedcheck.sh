#!/usr/bin/env bash
# Build tools/feedcheck against the library sources and run it.
# usage: tools/feedcheck.sh FILE [CHUNK]   (CHUNK defaults to 1)
set -eu
root="$(cd "$(dirname "$0")/.." && pwd)"
out="${TMPDIR:-/tmp}/cmark-feedcheck.$$"
mkdir -p "$out/gen"
trap 'rm -r "$out"' EXIT
printf '#define CMARK_EXPORT\n#define CMARK_NO_EXPORT\n' > "$out/gen/cmark_export.h"
printf '#define CMARK_VERSION ((0 << 16) | (31 << 8) | 1)\n#define CMARK_VERSION_STRING "0.31.1"\n' > "$out/gen/cmark_version.h"
srcs=()
for f in "$root"/src/*.c; do [ "$(basename "$f")" = main.c ] || srcs+=("$f"); done
cc -O2 -w -I"$out/gen" -I"$root/src" "${srcs[@]}" "$root/tools/feedcheck.c" -o "$out/feedcheck"
"$out/feedcheck" "$@"
