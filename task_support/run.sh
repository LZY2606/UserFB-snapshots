#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s task_tests/test_source_edits.cpp; fi
bash task_support/build.sh "$mode"
if [[ $mode == target ]]; then
  test -x .task-build/target
  output_log=$(mktemp 2>/dev/null || true)
  if [[ -z "${output_log:-}" || ! -e "$output_log" ]]; then
    # Some sandboxed environments deny the platform per-user temp directory
    # that bare mktemp resolves to; fall back to a writable TMPDIR (or a
    # repo-local build directory) instead of failing the harness.
    log_dir="${TMPDIR:-/tmp}"
    probe="$log_dir/.task_run_probe.$$"
    if ! ( : > "$probe" ) 2>/dev/null; then
      log_dir="$PWD/.task-build/tmp"
      mkdir -p "$log_dir"
    else
      rm -f "$probe"
    fi
    output_log="$log_dir/target_run.$$.$RANDOM.log"
    : > "$output_log"
  fi
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in prefetch resampling continuity; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
