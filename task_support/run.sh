#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/.."
case "${1:-}" in
  baseline) node --experimental-vm-modules task_support/baseline.cjs ;;
  target) node --experimental-vm-modules task_support/run-target.cjs ;;
  *) echo 'Usage: bash task_support/run.sh baseline|target' >&2; exit 2 ;;
esac
