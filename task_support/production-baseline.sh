#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
out=$(mktemp -d)
trap 'rm -rf "$out"' EXIT
inputs=task_support/baseline.cpp
cc -std=c99 -c libs/kiss_fft130/kiss_fft.c -o "$out/kiss.o"
c++ -std=c++17 -DUSE_KISS_FFT -Isrc -Ilibs/kiss_fft130 $inputs src/Gist.cpp src/TransientTimeline.cpp src/CoreFrequencyDomainFeatures.cpp src/CoreTimeDomainFeatures.cpp src/MFCC.cpp src/OnsetDetectionFunction.cpp src/WindowFunctions.cpp src/Yin.cpp "$out/kiss.o" -o "$out/check"
"$out/check"
