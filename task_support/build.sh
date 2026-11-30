#!/bin/bash
set -euo pipefail
mkdir -p .task-build
compiler=${CXX:-c++}
flags=(-std=c++17 -O0 -g0 -I. -Iinclude -Iexternal/eigen)
"$compiler" "${flags[@]}" task_support/baseline.cpp -o .task-build/baseline
