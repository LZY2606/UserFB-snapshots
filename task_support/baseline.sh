#!/bin/bash
set -euo pipefail
task_root=$PWD
work=$(mktemp -d "${TMPDIR:-/tmp}/lossywav-baseline-XXXXXX")
trap 'rm -rf "$work"' EXIT
.task-build/baseline make "$work"
(cd "$work"; "$task_root/.task-build/lossywav" signal.wav --quality 0 --correction --silent > cli.log 2>&1)
.task-build/baseline check "$work"
