#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s task_tests/wide_audio.c; fi
mkdir -p .task-build
includes='-I. -Iinclude'; for directory in libs/*/include; do includes="$includes -I$directory"; done
sources='libs/linne_encoder/src/*.c libs/linne_decoder/src/*.c libs/linne_coder/src/*.c libs/linne_internal/src/*.c libs/linne_network/src/*.c libs/lpc/src/*.c libs/static_huffman/src/*.c libs/bit_stream/src/*.c'
cc -std=c99 -O2 $includes $sources task_support/baseline.c -lm -o .task-build/baseline
if [[ $mode == target ]]; then
  cc -std=c99 -O2 $includes $sources task_support/driver.c task_tests/wide_audio.c -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in precision entropy compatibility; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
