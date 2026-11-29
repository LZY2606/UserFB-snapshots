#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then
  test -s include/sequence/PlaybackCurve.h
  test -s src/sequence/PlaybackCurve.cpp
  test -s examples/playback_curve.cpp
fi
cmake -S . -B .task-build/lib -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
  -DCMAKE_BUILD_TYPE=Release -DSHARED_LIBRARY=OFF -DBUILD_DEMOS=OFF \
  -DWITH_C=OFF -DWITH_DOCS=OFF -DWITH_BINDING_DOCS=OFF \
  -DWITH_PYTHON=OFF -DWITH_FFMPEG=OFF -DWITH_FFTW=OFF -DWITH_JACK=OFF \
  -DWITH_LIBSNDFILE=OFF -DWITH_OPENAL=OFF -DWITH_RUBBERBAND=OFF \
  -DWITH_SDL=OFF -DWITH_COREAUDIO=OFF -DWITH_PULSEAUDIO=OFF \
  -DWITH_PIPEWIRE=OFF -DWITH_WASAPI=OFF -DAUD_TASK_TARGET="$([[ $mode == target ]] && echo ON || echo OFF)"
cmake --build .task-build/lib --target audaspace --clean-first --parallel 6
c++ -std=c++17 -I. -Iinclude -I.task-build/lib task_support/baseline.cpp .task-build/lib/libaudaspace.a -pthread -o .task-build/baseline
