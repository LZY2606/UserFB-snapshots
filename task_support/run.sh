#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/refractive_target.cpp; fi
mkdir -p .task-build
c++ -std=c++11 -O1 -DSTB_IMAGE_STATIC -I. -Isrc -Isrc/TheRestOfYourLife task_support/baseline.cpp -o .task-build/baseline
if [[ $mode == target ]]; then
  test -s src/TheRestOfYourLife/refractive_connector.h
test -s src/TheRestOfYourLife/refractive_connector.cc
test -s examples/refractive_render.cpp
printf '#include "task_support/api_consumer.cpp"\n#include "src/TheRestOfYourLife/refractive_connector.cc"\n' > .task-build/consumer_unity.cpp
c++ -std=c++11 -O1 -DSTB_IMAGE_STATIC -I. -Isrc -Isrc/TheRestOfYourLife -include src/TheRestOfYourLife/refractive_connector.h .task-build/consumer_unity.cpp -o .task-build/api_consumer
.task-build/api_consumer
printf '#include "task_support/driver.c"\n#include "tests/refractive_target.cpp"\n#include "src/TheRestOfYourLife/refractive_connector.cc"\n' > .task-build/test_unity.cpp
c++ -std=c++11 -O1 -DSTB_IMAGE_STATIC -I. -Isrc -Isrc/TheRestOfYourLife -include src/TheRestOfYourLife/refractive_connector.h .task-build/test_unity.cpp -o .task-build/target
printf '#include "examples/refractive_render.cpp"\n#include "src/TheRestOfYourLife/refractive_connector.cc"\n' > .task-build/example_unity.cpp
c++ -std=c++11 -O1 -DSTB_IMAGE_STATIC -I. -Isrc -Isrc/TheRestOfYourLife -include src/TheRestOfYourLife/refractive_connector.h .task-build/example_unity.cpp -o .task-build/example
example_out=$(mktemp -d .task-build/refractive.XXXXXX)
.task-build/example "$example_out"
test -s "$example_out/refractive.ppm"
head -n 1 "$example_out/refractive.ppm" | grep -qx P3
  output_log=$(mktemp 2>/dev/null) || output_log=".task-build/target_output.log"
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in solver density transport; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
