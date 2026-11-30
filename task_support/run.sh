#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s task_support/feature_check.c; fi
mkdir -p .task-build
if [[ $mode == target ]]; then
  { printf '#ifndef SOUNDPIPE_H\n#define SOUNDPIPE_H\n'; cat h/base.h h/ftbl.h h/randmt.h h/sndwarp.h; printf '#endif\n'; } > .task-build/soundpipe.h
cc -std=gnu99 -DNO_LIBSNDFILE -DSPFLOAT=float -I.task-build -I. -c task_support/driver.c -o .task-build/driver.o
cc -std=gnu99 -DNO_LIBSNDFILE -DSPFLOAT=float -I.task-build -I. task_support/feature_check.c .task-build/driver.o modules/base.c modules/ftbl.c modules/randmt.c modules/sndwarp.c -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  if grep -q '^FAIL ' "$output_log"; then exit 4; fi
  for group in window transitions partitioning; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
bash task_support/production-baseline.sh
