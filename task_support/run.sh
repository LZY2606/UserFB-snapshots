#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/eac3_access_units.cpp; test -s examples/eac3_pack.cpp; fi
mkdir -p .task-build
cmake -S . -B .task-build/upstream -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES="$(uname -m)" > .task-build/configure.log 2>&1
cmake --build .task-build/upstream --target mp4mux -j 4 > .task-build/build.log 2>&1
c++ -std=c++11 -O2 -I Source/C++/Core -I Source/C++/Codecs -I Source/C++/Crypto -I Source/C++/MetaData -I. task_support/baseline.cpp .task-build/upstream/libap4.a -o .task-build/baseline
if [[ $mode == target ]]; then
  c++ -std=c++11 -O2 -I Source/C++/Core -I Source/C++/Codecs -I Source/C++/Crypto -I Source/C++/MetaData -I. -x c++ task_support/driver.c tests/eac3_access_units.cpp examples/eac3_pack.cpp -x none .task-build/upstream/libap4.a -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in Assembly Descriptions Boundaries; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
rm -f .task-build/normal.mp4
.task-build/upstream/mp4mux --track ec3:task_support/normal.ec3 .task-build/normal.mp4
.task-build/baseline
