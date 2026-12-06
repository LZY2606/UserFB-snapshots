#!/bin/bash
R=/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo
cd "$R"
echo "=== official-built target ==="
.task-build/target > .task-build/target_official.out 2>&1
echo "TARGET_RC=$?"
cat .task-build/target_official.out
echo "=== baseline ==="
.task-build/baseline
echo "BASELINE_RC=$?"
