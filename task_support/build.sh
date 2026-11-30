#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
cmake -S . -B .task-build -DBUILD_SHARED_LIBS=OFF -DCMAKE_DISABLE_FIND_PACKAGE_MySofa=ON -DBUILD_TESTING=OFF
cmake --build .task-build -j4
