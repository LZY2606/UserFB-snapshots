#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/dsp_encoder.c; fi
mkdir -p .task-build
cc -std=c99 -O2 -I. task_support/baseline.c src/coding/ngc_dsp_decoder.c -o .task-build/baseline
if [[ $mode == target ]]; then
  cc -std=c99 -O2 -I. -c src/coding/dsp_encoder.c -o .task-build/dsp_encoder.o
cc -std=c99 -O2 -I. -c src/coding/dsp_predictors.c -o .task-build/dsp_predictors.o
cc -std=c99 -O2 -I. -c src/coding/ngc_dsp_decoder.c -o .task-build/ngc_dsp_decoder.o
bash task_support/build-cases.sh .task-build/dsp_encoder.o .task-build/dsp_predictors.o .task-build/ngc_dsp_decoder.o
cc -std=c99 -O2 -I. task_support/consumer.c .task-build/dsp_encoder.o .task-build/dsp_predictors.o .task-build/ngc_dsp_decoder.o -lm -o .task-build/consumer
cc -std=c99 -O2 -I. examples/dsp_encode.c .task-build/dsp_encoder.o .task-build/dsp_predictors.o -lm -o .task-build/example
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in training quantization loops; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
if [[ $mode == target ]]; then
  .task-build/consumer
  rm -f .task-build/demo.dsp
  .task-build/example > .task-build/example.log
  cat .task-build/example.log
  grep -q '^DSP_ENCODE_DEMO_OK$' .task-build/example.log
  test -s .task-build/demo.dsp
  .task-build/consumer .task-build/demo.dsp
fi
