#!/bin/bash
set -euo pipefail
cd /Users/lzy/pro/UserFB/workspace/Z20027/attempts/20261201T212758814070Z/repo
. task_support/build.sh
cc $task_flags .task-build/probe/probe.c "$task_obj/libcodec.a" -lm -o .task-build/probe/probe
.task-build/probe/probe
