#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
cc -std=c11 -Iinclude -Idependencies/zycore/include task_support/baseline.c .task-build/libZydis.a .task-build/zycore/libZycore.a -o .task-build/baseline
.task-build/baseline
