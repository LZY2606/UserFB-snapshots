#!/bin/bash
set -euo pipefail
cmake -S . -B .task-build -DCMAKE_BUILD_TYPE=Release -DSHARED_LIBRARY=OFF -DBUILD_DEMOS=OFF -DWITH_C=OFF -DWITH_DOCS=OFF -DWITH_PYTHON=OFF -DWITH_FFMPEG=OFF -DWITH_FFTW=OFF -DWITH_JACK=OFF -DWITH_LIBSNDFILE=OFF -DWITH_OPENAL=OFF -DWITH_RUBBERBAND=OFF -DWITH_SDL=OFF -DWITH_COREAUDIO=OFF -DWITH_PULSEAUDIO=OFF -DWITH_PIPEWIRE=OFF -DWITH_WASAPI=OFF
cmake --build .task-build --target audaspace -j 4
c++ -std=c++17 -Iinclude -I.task-build task_support/baseline.cpp .task-build/libaudaspace.a -lpthread -ldl -o .task-build/baseline
