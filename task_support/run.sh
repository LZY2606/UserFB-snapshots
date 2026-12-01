#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/wave_field.c; fi
mkdir -p .task-build
for source_file in math/*.c render/*.c; do
  object_name=$(basename "$source_file" .c)
  cc -std=c99 -O2 -I. -c "$source_file" -o ".task-build/$object_name.o"
done
cc -std=c99 -O2 -I. -DPINGO_REFERENCE_DIR='"render/tests/references"' .task-build/*.o render/tests/memory_backend.c render/tests/golden.c render/tests/test_render.c -lm -o .task-build/static
cc -std=c99 -O2 -I. -DPINGO_REFERENCE_DIR='"render/tests/references"' .task-build/*.o render/tests/memory_backend.c render/tests/golden.c task_support/static_probe.c -lm -o .task-build/static_probe
cc -std=c99 -O2 task_support/check_ppm.c -o .task-build/check_ppm
if [[ $mode == target ]]; then
  test -s render/wave_field.h
test -s render/wave_field.c
test -s render/wave_material.h
test -s render/wave_material.c
cc -std=c99 -O2 -I. .task-build/*.o render/tests/memory_backend.c task_support/driver.c tests/wave_field.c -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in filter bounds material; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/static
.task-build/static_probe
if [[ $mode == target ]]; then
  test -s examples/wave_material.c
  cc -std=c99 -O2 -I. .task-build/*.o render/tests/memory_backend.c examples/wave_material.c -lm -o .task-build/demo
  rm -f .task-build/wave.ppm
  .task-build/demo .task-build/wave.ppm
  .task-build/check_ppm .task-build/wave.ppm
fi
