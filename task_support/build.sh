#!/bin/bash
set -euo pipefail
mkdir -p .task-build
cc -std=gnu11 -O1 -I include api.c decode.c irq.c mem.c ops.c ops2.c prim_ops.c task_support/baseline.c -o .task-build/baseline
