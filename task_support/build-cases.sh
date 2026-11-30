#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
test -s tests/dsp_encoder.c
cc -std=c99 -O2 -I. task_support/driver.c tests/dsp_encoder.c "$@" -lm -o .task-build/target
