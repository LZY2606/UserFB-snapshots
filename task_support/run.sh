#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
case "${1:-baseline}" in
 baseline) exec node task_support/baseline.cjs;;
 target) test -s task_support/feature_check.cjs; exec node task_support/run.mjs;;
 *) printf 'Use baseline or target.\n' >&2; exit 64;;
esac
