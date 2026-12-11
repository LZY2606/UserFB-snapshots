#!/usr/bin/env bash
# Builds and runs the editops timing demo against the headers in this checkout.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"
out="${TMPDIR:-/tmp}/rapidfuzz-editops-demo-$$"
"${CXX:-c++}" -std=c++17 -O2 -DNDEBUG -I"$root" "$here/editops_demo.cpp" -o "$out"
trap 'rm -f "$out"' EXIT
"$out" "$@"
