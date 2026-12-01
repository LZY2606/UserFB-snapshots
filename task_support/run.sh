#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s task_support/switch_stack_test.cpp; fi
cmake -S . -B .task-build -DCMAKE_OSX_ARCHITECTURES="$(uname -m)" -DOTIO_PYTHON_INSTALL=OFF -DOTIO_AUTOMATIC_SUBMODULES=OFF -DOTIO_CXX_INSTALL=OFF -DOTIO_INSTALL_COMMANDLINE_TOOLS=OFF -DBUILD_TESTING=OFF -DIMATH_BUILD_TESTS=OFF -DIMATH_INSTALL=OFF -DOTIO_SHARED_LIBS=OFF -DMZ_ZLIB=OFF -DMZ_FETCH_LIBS=OFF -DTASK_TARGET="$([[ $mode == target ]] && echo ON || echo OFF)"
cmake --build .task-build --target task_baseline --clean-first -j 4
if [[ $mode == target ]]; then
  test -s src/opentimelineio/switchStack.h
test -s src/opentimelineio/switchStack.cpp
test -s examples/switch_stack.cpp
cmake --build .task-build --target task_target task_api_probe task_example -j 4
.task-build/task_support/task_api_probe
.task-build/task_support/task_example > .task-build/example.log
cat .task-build/example.log
grep -qx SWITCH_EXAMPLE_OK .task-build/example.log
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in selection editing persistence; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/task_support/task_baseline
