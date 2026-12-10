#!/usr/bin/env bash
# Build intersect_dso.so next to PyGetIntersect.py from the library sources
# in this tree (no install of GeographicLib needed).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
CXX="${CXX:-c++}"
"$CXX" -O2 -std=c++17 -fPIC -shared -pipe -I"$root/include" \
  "$root"/src/*.cpp "$here/PyGetIntersect.cpp" \
  -o "$here/intersect_dso.so"
