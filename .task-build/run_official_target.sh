#!/bin/bash
R=/Users/lzy/pro/UserFB/workspace/RE20261207BZ20080/attempts/20261206T160651788538Z/repo
cd "$R"
bash task_support/run.sh target > .task-build/run_target_final2.log 2>&1
echo "RUN_SH_TARGET_EXIT=$?" >> .task-build/run_target_final2.log
