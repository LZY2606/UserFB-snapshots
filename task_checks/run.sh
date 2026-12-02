#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
temp=$(mktemp -d "${TMPDIR:-/tmp}/fb-task-checks.XXXXXX")
trap 'rm -rf "$temp"' EXIT
if [[ "$mode" != baseline && "$mode" != target ]]; then exit 2; fi

cxx_bin=${TASK_REVIEW_CXX:-c++}
cc_bin=${TASK_REVIEW_CC:-cc}
root=${TASK_REVIEW_ROOT:-$PWD}
cd "$root"

if [[ "$mode" == baseline ]]; then
  fixture="task_checks/baseline.cpp"
  if [[ ! -s "$fixture" ]]; then
    printf 'missing native fixture: %s\n' "$fixture" >&2
    exit 2
  fi
  "$cxx_bin" -std=c++17 -I include "$fixture" -o "$temp/run"
  "$temp/run"
  exit 0
fi

# Target mode: task_checks/target.cpp registers task_cases/task_case_count and
# has no main(). Compile it together with the fixed task_review/driver.c
# (which owns main() and drives the normal/boundary/compatibility groups),
# link the two object files, and run the resulting binary.
target=${TASK_REVIEW_TARGET:-task_checks/target.cpp}
driver="task_review/driver.c"
check_inc="task_review"
if [[ ! -s "$target" ]]; then
  printf 'missing target fixture: %s\n' "$target" >&2
  exit 2
fi
if [[ ! -s "$driver" || ! -s "$check_inc/check.h" ]]; then
  printf 'missing review driver or check header under task_review/\n' >&2
  exit 2
fi

"$cxx_bin" -std=c++17 -Wall -Wextra -Wno-unused-parameter \
  -I include -I "$check_inc" -I tests \
  -c "$target" -o "$temp/target.o"
"$cc_bin" -std=c11 -Wall -Wextra -I "$check_inc" \
  -c "$driver" -o "$temp/driver.o"
"$cxx_bin" "$temp/target.o" "$temp/driver.o" -o "$temp/run"

log="$temp/run.log"
if ! "$temp/run" >"$log" 2>&1; then
  cat "$log" >&2
  printf 'task_checks: target run failed\n' >&2
  exit 1
fi
cat "$log"

# Confirm, group by group, that the driver actually executed cases and that
# each group recorded at least one assertion (TASK_CHECK increments).
for group in normal boundary compatibility; do
  line=$(grep -E "^GROUP ${group} cases=[0-9]+ checks=[0-9]+ COMPLETE$" "$log" || true)
  if [[ -z "$line" ]]; then
    printf 'task_checks: missing or incomplete group report: %s\n' "$group" >&2
    exit 1
  fi
  checks=$(printf '%s\n' "$line" | sed -E "s/^GROUP ${group} cases=[0-9]+ checks=([0-9]+) COMPLETE\$/\1/")
  if [[ -z "$checks" || "$checks" -lt 1 ]]; then
    printf 'task_checks: group %s executed no assertions\n' "$group" >&2
    exit 1
  fi
  printf 'task_checks: group %s executed %s assertions\n' "$group" "$checks"
done

grep -Eq '^TASK_REVIEW_COMPLETE cases=[1-9][0-9]*$' "$log" || {
  printf 'task_checks: missing TASK_REVIEW_COMPLETE marker\n' >&2
  exit 1
}
