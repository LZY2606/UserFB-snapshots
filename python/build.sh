#!/usr/bin/env bash
# Build the ctypes library next to the Python package.
set -euo pipefail
cd "$(dirname "$0")"
EXT=so; [ "$(uname)" = Darwin ] && EXT=dylib
${CXX:-clang++} -std=c++17 -O3 -fPIC -shared ${CXXFLAGS:-} pfstft/_capi.cc -o pfstft/libpfstft.$EXT
