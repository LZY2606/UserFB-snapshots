#!/usr/bin/env bash
# Build the ctypes library next to the Python package.
set -euo pipefail
cd "$(dirname "$0")"
EXT=so; [ "$(uname)" = Darwin ] && EXT=dylib
# POCKETFFT_CACHE_SIZE enables the header's small LRU plan cache, so repeated
# transforms of the same length (the common STFT case) reuse factorization
# and twiddle tables instead of rebuilding a plan per frame/chunk.
${CXX:-clang++} -std=c++17 -O3 -fPIC -shared -DPOCKETFFT_CACHE_SIZE=64 ${CXXFLAGS:-} pfstft/_capi.cc -o pfstft/libpfstft.$EXT
