#!/bin/bash
set -euo pipefail
cmake -S . -B .task-build -DCMAKE_BUILD_TYPE=Release -DENABLE_SHARED_LIB=OFF -DENABLE_STATIC_LIB=ON -DG722_BUILD_TEST_PROGRAMS=OFF -DBUILD_TESTING=OFF
cmake --build .task-build --target g722_static -j 4
cc -std=c11 -I. task_support/baseline.c .task-build/libg722.a -lm -o .task-build/baseline
