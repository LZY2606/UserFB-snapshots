#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/task_truncate.cpp; fi
if [[ $mode == target ]]; then
 test -s include/mp4v2/truncate.h
 test -s src/mp4truncate.cpp
 test -s examples/truncate.cpp
fi
cmake -S . -B .task-build -DMP4V2_BUILD_SHARED=OFF -DCMAKE_EXPORT_COMPILE_COMMANDS=ON > .task-config.log 2>&1
if [[ $mode == target ]]; then
 grep -Fq "CMakeFiles/mp4v2.dir/src/mp4truncate.cpp.o" .task-build/compile_commands.json
fi
cmake --build .task-build --target mp4v2 --clean-first -j 4 > .task-library.log 2>&1
if [[ $(uname -s) == Darwin ]]; then
 task_library="-Wl,-force_load,$PWD/.task-build/libmp4v2.a"
else
 task_library="-Wl,--whole-archive $PWD/.task-build/libmp4v2.a -Wl,--no-whole-archive"
fi
if [[ $mode == target ]]; then
  c++ -std=c++11 -DMP4V2_USE_STATIC_LIB -I. -Iinclude -c task_support/header_compile.cpp -o .task-build/header-compile.o
  c++ -std=c++11 -DMP4V2_USE_STATIC_LIB -I. -Iinclude task_support/consumer.cpp $task_library -o .task-build/consumer
.task-build/consumer
c++ -std=c++11 -DMP4V2_USE_STATIC_LIB -I. -Iinclude examples/truncate.cpp $task_library -o .task-build/example
rm -f .task-build/example.mp4
.task-build/example .task-build/example.mp4
test -s .task-build/example.mp4
c++ -std=c++11 -DMP4V2_USE_STATIC_LIB -I. -Iinclude task_support/check_example.cpp $task_library -o .task-build/check-example
.task-build/check-example .task-build/example.mp4
c++ -std=c++11 -DMP4V2_USE_STATIC_LIB -I. -Iinclude task_support/driver.c tests/task_truncate.cpp $task_library -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in boundary tables resume reject; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
c++ -std=c++11 -DMP4V2_USE_STATIC_LIB -I. -Iinclude task_support/baseline.cpp $task_library -o .task-build/baseline
.task-build/baseline
