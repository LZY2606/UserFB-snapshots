#!/usr/bin/env bash
# Build the static library and replay the synthetic captures.
set -euo pipefail
cd "$(dirname "$0")/.."
make -j4 libhiredis.a >/dev/null
${CC:-cc} -O2 -I. -o bench/replay bench/replay.c libhiredis.a
./bench/replay "$@"
