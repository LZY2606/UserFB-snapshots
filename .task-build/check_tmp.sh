#!/bin/bash
R=/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo
mkdir -p "$R/.task-build/tmp"
echo "wrapper TMPDIR=$TMPDIR"
export TMPDIR="$R/.task-build/tmp"
echo "exported TMPDIR=$TMPDIR"
echo "mktemp direct: $(mktemp 2>&1)"
echo "mktemp -t task: $(mktemp -t task_sens 2>&1)"
ls -ld "$R/.task-build/tmp"
cd "$R"
echo "=== run freshly official-built target (12 cases) ==="
.task-build/target > .task-build/target_official_final.out 2>&1
echo "TARGET_RC=$?"
tail -6 .task-build/target_official_final.out
echo "=== baseline ==="
.task-build/baseline
echo "BASELINE_RC=$?"
