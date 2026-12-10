#!/usr/bin/env bash
# Build the API core library sources together with the demo driver and run it.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${OUT_DIR:-$ROOT/tools/build}"; mkdir -p "$OUT"
${CXX:-clang++} -O2 -DNDEBUG -std=gnu++11 -DMDYNAMICAUDIONORMALIZER_EXPORTS \
  -I"$ROOT/DynamicAudioNormalizerAPI/include" -I"$ROOT/DynamicAudioNormalizerAPI/src" -I"$ROOT/DynamicAudioNormalizerShared/include" \
  "$ROOT/tools/dn_demo.cpp" "$ROOT"/DynamicAudioNormalizerAPI/src/*.cpp -o "$OUT/dn_demo"
"$OUT/dn_demo" channels
"$OUT/dn_demo" timing
