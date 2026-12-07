#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s task_tests/feedback_gate.cpp; fi
mkdir -p .task-build
cmake -S . -B .task-build -DENABLE_ENCRYPTION=OFF -DENABLE_APPS=OFF -DENABLE_SHARED=OFF -DENABLE_STATIC=ON -DENABLE_TESTING=OFF -DENABLE_UNITTESTS=OFF -DENABLE_LOGGING=OFF -DENABLE_STDCXX_SYNC=ON -DENABLE_MONOTONIC_CLOCK=ON >.task-build/configure.log 2>&1
if [[ $mode == target ]]; then
 test -s srtcore/feedback_gate.h
 test -s srtcore/feedback_gate.cpp
 test -s examples/feedback_gate.cpp
 c++ -std=c++11 -DENABLE_STDCXX_SYNC=1 -DENABLE_MONOTONIC_CLOCK=1 -I. -Isrtcore -I.task-build -include srtcore/feedback_gate.h -x c++ -c /dev/null -o .task-build/header.o
fi
cmake --build .task-build --clean-first -j4 >.task-build/build.log 2>&1
c++ -std=c++11 -DENABLE_STDCXX_SYNC=1 -DENABLE_MONOTONIC_CLOCK=1 -I. -Isrtcore -I.task-build task_baseline.cpp .task-build/libsrt.a -lpthread -o .task-build/baseline
if [[ $mode == target ]]; then
  ar -t .task-build/libsrt.a | grep -q 'feedback_gate.cpp.o'
c++ -std=c++11 -DENABLE_STDCXX_SYNC=1 -DENABLE_MONOTONIC_CLOCK=1 -I. -Isrtcore -I.task-build task_support/api_consumer.cpp .task-build/libsrt.a -lpthread -o .task-build/api_consumer
.task-build/api_consumer
c++ -std=c++11 -DENABLE_STDCXX_SYNC=1 -DENABLE_MONOTONIC_CLOCK=1 -I. -Isrtcore -Ihaicrypt -I.task-build examples/feedback_gate.cpp .task-build/libsrt.a -lpthread -o .task-build/example
.task-build/example
c++ -std=c++11 -DENABLE_STDCXX_SYNC=1 -DENABLE_MONOTONIC_CLOCK=1 -I. -Isrtcore -Ihaicrypt -I.task-build task_support/driver.c task_tests/feedback_gate.cpp .task-build/libsrt.a -lpthread -o .task-build/target
  output_log=$(mktemp 2>/dev/null) || output_log=".task-build/target-output.log"
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in timing ack integration; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
