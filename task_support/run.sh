#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
case "${1:-baseline}" in
 baseline) exec node task_support/baseline.mjs;;
 target) test -s tests/regression.mjs
   node task_support/run.mjs
   exec node task_support/partition-demo.mjs;;
 *) printf 'Use baseline or target.\n' >&2; exit 64;;
esac
