#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/chain_cases.cpp; fi
cmake -S src -B .task-build/rp -DCMAKE_BUILD_TYPE=Debug
cmake --build .task-build/rp -j 2
if [[ $mode == target ]]; then
  c++ -std=c++20 -DFMT_HEADER_ONLY -DFMT_UNICODE=0 -DBEA_ENGINE_STATIC -I. -Isrc/rp -Isrc/third_party/fmt/include -Isrc/third_party/beaengine/include -x c++ task_support/driver.c tests/chain_cases.cpp task_support/options.cpp -x none .task-build/rp/librp-core.a -pthread -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in transfers layout search integration; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/rp/rp-baseline
cli=$(find .task-build/rp -maxdepth 1 -type f -name 'rp-*' ! -name 'rp-baseline' | head -n 1)
test -n "$cli"
"$cli" -f .task-build/sample.bin --raw x64 --rop 2 --unique --print-bytes > .task-build/cli.log
cat .task-build/cli.log
grep -q '3 unique gadgets found' .task-build/cli.log
if [[ $mode == target ]]; then
  test -s examples/chain_demo.cpp
  c++ -std=c++20 -DFMT_HEADER_ONLY -DFMT_UNICODE=0 -DBEA_ENGINE_STATIC -I. -Isrc/rp -Isrc/third_party/fmt/include -Isrc/third_party/beaengine/include examples/chain_demo.cpp task_support/options.cpp .task-build/rp/librp-core.a -pthread -o .task-build/demo
  .task-build/demo | tee .task-build/demo.log
  grep -qx CHAIN_DEMO_OK .task-build/demo.log
fi
