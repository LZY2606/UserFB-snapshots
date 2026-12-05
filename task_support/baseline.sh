#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
bash task_support/build.sh
c++ -std=c++11 -Iinclude task_support/baseline.cc .task-build/cmake/src/lib/libexhale.a -pthread -o .task-build/baseline
.task-build/baseline
