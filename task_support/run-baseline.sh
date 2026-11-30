#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
bash task_support/build.sh baseline
bash task_support/link.sh .task-build/baseline task_support/baseline.cpp
.task-build/baseline
