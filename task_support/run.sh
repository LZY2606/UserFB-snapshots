#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
case "${1:-baseline}" in
 baseline) node task_support/baseline.cjs ;;
 target)
  test -s tests/bframes.cjs
  test -s examples/bframes.cjs
  bash task_support/test-groups.sh
  node task_support/consumer.cjs
  example_output=$(mktemp)
  trap 'rm -f "$example_output"' EXIT
  node examples/bframes.cjs > "$example_output"
  cat "$example_output"
  grep -q '^BFRAMES_DEMO_OK$' "$example_output"
  node task_support/baseline.cjs
  ;;
 *) exit 2 ;;
esac
