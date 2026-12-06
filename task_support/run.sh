#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/qmf_contract.c; fi
bash task_support/build.sh "$mode"
if [[ $mode == target ]]; then
  test -s tests/qmf_reference.c
test -s tests/qmf_reference.h
test -s examples/qmf_trace.c
for variant in float fixed; do
 flags=(-std=c99 -O2 -I. -Iinclude -Ilibspeex -DVAR_ARRAYS -DEXPORT=)
 if [[ $variant == fixed ]]; then flags+=(-DFIXED_POINT); else flags+=(-DFLOATING_POINT); fi
 cc "${flags[@]}" -DTASK_QMF_OBSERVE=1 -include tests/qmf_reference.h task_support/driver.c tests/qmf_contract.c tests/qmf_reference.c .task-build/obj-target-$variant/*.o -lm -o .task-build/tests-$variant
done
bash task_support/build.sh example
for variant in float fixed; do
 flags=(-std=c99 -O2 -I. -Iinclude -Ilibspeex -DVAR_ARRAYS -DEXPORT=)
 if [[ $variant == fixed ]]; then flags+=(-DFIXED_POINT); else flags+=(-DFLOATING_POINT); fi
 cc "${flags[@]}" examples/qmf_trace.c .task-build/obj-example-$variant/*.o -lm -o .task-build/trace-$variant
 trace_output=$(mktemp .task-build/trace-$variant.XXXXXX)
 .task-build/trace-$variant "$trace_output"
 test -s "$trace_output"
 awk -F, 'NF>=4 && $1 ~ /^[0-9]+$/ && $2+0>0 {n++} END {exit !(n>=3)}' "$trace_output"
done
cat > .task-build/target <<'RUN'
#!/bin/bash
set -euo pipefail
.task-build/tests-float
.task-build/tests-fixed
RUN
chmod +x .task-build/target
  # Plain `mktemp` picks the platform user-temp dir even when TMPDIR is set;
  # use the sandbox-writable TMPDIR template first and fall back to .task-build.
  output_log=$(mktemp "${TMPDIR:-/tmp}/qmf-target-log.XXXXXX" 2>/dev/null) || output_log=$(mktemp .task-build/target-log.XXXXXX)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in analysis synthesis frames; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
if [[ $mode == baseline ]]; then .task-build/baseline-float; .task-build/baseline-fixed; fi
