#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
case ${1:-baseline} in
  baseline) node --test --test-reporter=tap test/baseline.test.cjs ;;
  target)
    test -s test/transfer.test.cjs
    # An explicit template honours TMPDIR; a bare mktemp ignores it on macOS and
    # can land on a directory the sandbox does not allow writes in.
    output_log=$(mktemp "${TMPDIR:-/tmp}/jmd-transfer.XXXXXX")
    trap 'rm -f "$output_log"' EXIT
    set +e
    node --test --test-reporter=tap test/transfer.test.cjs >"$output_log" 2>&1
    status=$?
    set -e
    cat "$output_log"
    [[ $status == 0 ]] || exit "$status"
    for group in TransferSuccess TransferFailure SaveIsolation; do
      grep -Eq "^# TASK_GROUP_DONE ${group} checks=[1-9][0-9]*$" "$output_log"
      grep -Eq "^ok [0-9]+ - ${group}$" "$output_log"
    done
    if grep -Eq '^# (skipped|cancelled) [1-9]' "$output_log"; then exit 4; fi
    ;;
  *) exit 2 ;;
esac
