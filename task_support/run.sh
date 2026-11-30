#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/xll_contract.c; fi
mkdir -p .task-build
for source in libdcadec/bitstream.c libdcadec/core_decoder.c libdcadec/dca_context.c libdcadec/dmix_tables.c libdcadec/exss_parser.c libdcadec/idct_fixed.c libdcadec/idct_float.c libdcadec/interpolator.c libdcadec/interpolator_fixed.c libdcadec/interpolator_float.c libdcadec/lbr_decoder.c libdcadec/ta.c libdcadec/xll_decoder.c; do
  object=".task-build/${source##*/}"
  cc -std=gnu99 -O1 -I. -c "$source" -o "${object%.c}.o"
done
ar rcs .task-build/libdcadec.a .task-build/*.o
cc -std=gnu99 -O1 -I. task_support/baseline.c .task-build/libdcadec.a -lm -o .task-build/baseline
if [[ $mode == target ]]; then
  test -s tests/xll_model.c && test -s tests/xll_model.h && test -s tests/xll_fixture.c
cc -std=gnu99 -O1 -I. task_support/driver.c tests/xll_contract.c tests/xll_model.c tests/xll_fixture.c .task-build/libdcadec.a -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in predictors ordering bitstream; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
