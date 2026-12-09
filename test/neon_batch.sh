#!/bin/sh
# Build and run the NEON batch division timing (AArch64 only).
set -e
here=$(cd "$(dirname "$0")/.." && pwd)
out=${TMPDIR:-/tmp}
bin=$(mktemp "$out/neon_batch.XXXXXX")
${CXX:-c++} -O2 -std=c++17 -DLIBDIVIDE_NEON -I"$here" "$here/test/neon_batch.cpp" -o "$bin"
status=0
"$bin" || status=$?
rm -f "$bin"
exit $status
