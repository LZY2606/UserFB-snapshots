#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/array/contract.c; fi
mkdir -p .task-build
cc -std=c99 -O0 -D_DEFAULT_SOURCE -I. -Iinclude -Isrc -c task_support/observe.c -o .task-build/observe.o
for unit in denoise rnn rnn_data rnn_reader pitch kiss_fft celt_lpc; do
 cc -std=c99 -O0 -D_DEFAULT_SOURCE -I. -Iinclude -Isrc -finstrument-functions -include task_support/observe.h -c "src/$unit.c" -o ".task-build/$unit.o"
done
objects=(.task-build/denoise.o .task-build/rnn.o .task-build/rnn_data.o .task-build/rnn_reader.o .task-build/pitch.o .task-build/kiss_fft.o .task-build/celt_lpc.o .task-build/observe.o)
if [[ $mode == target ]]; then
  test -s include/rnnoise_array.h
test -s src/array.c
cc -std=c99 -O0 -D_DEFAULT_SOURCE -I. -Iinclude -Isrc -finstrument-functions -include task_support/observe.h -include rnnoise_array.h -c src/array.c -o .task-build/array.o
objects+=(.task-build/array.o)
fi
cc -std=c99 -O0 -D_DEFAULT_SOURCE -I. -Iinclude -Isrc task_support/baseline.c "${objects[@]}" -lm -o .task-build/baseline
if [[ $mode == target ]]; then
cc -std=c99 -O0 -D_DEFAULT_SOURCE -I. -Iinclude -Isrc -Werror=implicit-function-declaration task_support/api_consumer.c "${objects[@]}" -lm -o .task-build/api-consumer
.task-build/api-consumer
test -s examples/array_render.c
cc -std=c99 -O0 -D_DEFAULT_SOURCE -I. -Iinclude -Isrc examples/array_render.c "${objects[@]}" -lm -o .task-build/example
rm -f .task-build/array.f32
.task-build/example .task-build/array.f32
test -s .task-build/array.f32
cc -std=c99 -O0 -D_DEFAULT_SOURCE -I. -Iinclude -Isrc task_support/fresh_output.c -lm -o .task-build/fresh-output
.task-build/fresh-output .task-build/array.f32
cc -std=c99 -O0 -D_DEFAULT_SOURCE -I. -Iinclude -Isrc -c task_support/driver.c -o .task-build/driver.o
cc -std=c99 -O0 -D_DEFAULT_SOURCE -I. -Iinclude -Isrc tests/array/contract.c .task-build/driver.o "${objects[@]}" -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in covariance render lifecycle; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
