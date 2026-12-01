#!/bin/bash
set -euo pipefail
cd /Users/lzy/pro/UserFB/workspace/Z20027/attempts/20261201T212758814070Z/repo
. task_support/build.sh
cc $task_flags -include tests/rc_oracle.h task_support/driver.c tests/rc_cases.c tests/rc_oracle.c "$task_obj/libcodec.a" -lm -o .task-build/probe/target
echo BUILD_OK
.task-build/probe/target
