#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
bash task_support/build.sh
.task-build/baseline
