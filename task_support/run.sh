#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/component_target.cpp; fi
mkdir -p .task-build
c++ -std=c++17 -O1 -include cstddef -include cstdint -I. -Iinclude -Ivendor/eigen -c src/surface_nets.cpp -o .task-build/upstream.o
c++ -std=c++17 -O1 -include cstddef -include cstdint -Iinclude -Ivendor/eigen task_support/probe.cpp .task-build/upstream.o -o .task-build/baseline
if [[ $mode == target ]]; then
  test -s src/surface_component.cpp
test -s include/surface_component.h
c++ -std=c++17 -O1 -include cstddef -include cstdint -I. -Iinclude -Ivendor/eigen -x c++ task_support/driver.c tests/component_target.cpp src/surface_component.cpp -x none .task-build/upstream.o -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in topology selection lazy compat; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline

if [[ $mode == target ]]; then
  test -s examples/component.cpp
  c++ -std=c++17 -O1 -include cstddef -include cstdint -Iinclude -Ivendor/eigen examples/component.cpp src/surface_component.cpp .task-build/upstream.o -o .task-build/component
  rm -f .task-build/component.obj
  .task-build/component .task-build/component.obj
  test -s .task-build/component.obj
  grep -q '^v ' .task-build/component.obj
  grep -q '^f ' .task-build/component.obj
fi
