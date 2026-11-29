#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s task_tests/psola.cpp; fi
mkdir -p .task-build
c++ -std=c++20 -O2 -I q_lib/include -I vendor/infra/include task_support/baseline.cpp -o .task-build/baseline
if [[ $mode == target ]]; then
  test -s q_lib/include/q/fx/psola.hpp
test -s q_lib/src/psola.cpp
test -s examples/psola.cpp
c++ -std=c++20 -O2 -I . -I q_lib/include -I vendor/infra/include -include q/fx/psola.hpp -c q_lib/src/psola.cpp -o .task-build/psola.o
c++ -std=c++20 -O2 -I . -I q_lib/include -I vendor/infra/include task_support/api_consumer.cpp .task-build/psola.o -o .task-build/api_consumer
.task-build/api_consumer
c++ -std=c++20 -O2 -I . -I q_lib/include -I vendor/infra/include -x c++ task_support/driver.c task_tests/psola.cpp -x none .task-build/psola.o -o .task-build/target
c++ -std=c++20 -O2 -I . -I q_lib/include -I vendor/infra/include examples/psola.cpp .task-build/psola.o -o .task-build/example
c++ -std=c++20 -O2 task_support/artifact_check.cpp -o .task-build/artifact_check
rm -f .task-build/example.pcm
.task-build/example .task-build/example.pcm
test -s .task-build/example.pcm
.task-build/artifact_check .task-build/example.pcm
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in epochs render lifetime; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
