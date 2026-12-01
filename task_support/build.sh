#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p .task-build
task_arch=$(uname -m)
case "$task_arch" in aarch64) task_arch=arm64;; esac
cmake -S . -B .task-build/cmake -DBUILD_TESTS=OFF -DBUILD_TESTS_LIBS=OFF -DBUILD_SHARED_LIBS=OFF -DXVC_TARGET_ARCH="${task_arch}" -DENABLE_ASSEMBLY=OFF -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5
cmake --build .task-build/cmake -j 4
