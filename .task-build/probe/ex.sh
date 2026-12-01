#!/bin/bash
set -euo pipefail
cd /Users/lzy/pro/UserFB/workspace/Z20027/attempts/20261201T212758814070Z/repo
. task_support/build.sh
cc $task_flags -include tests/rc_oracle.h examples/rc_trace.c "$task_obj/libcodec.a" -lm -o .task-build/probe/example
.task-build/probe/example .task-build/probe/trace.csv
cat .task-build/probe/trace.csv
wc -l .task-build/probe/trace.csv
