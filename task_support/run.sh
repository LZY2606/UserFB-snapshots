#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/../tools/osv-linter"
exec bash task_support/run.sh "$@"
