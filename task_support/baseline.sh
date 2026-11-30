#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mkdir -p .task-build
cc -std=c99 -O2 -I. task_support/baseline.c src/coding/ngc_dsp_decoder.c -o .task-build/baseline
.task-build/baseline
