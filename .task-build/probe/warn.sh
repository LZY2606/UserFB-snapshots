#!/bin/bash
set -euo pipefail
cd /Users/lzy/pro/UserFB/workspace/Z20027/attempts/20261201T212758814070Z/repo
. task_support/build.sh
echo "--- oracle ---"; cc $task_flags -Wall -Wextra -c tests/rc_oracle.c -o /dev/null 2>&1 | head
echo "--- cases ---"; cc $task_flags -Wall -Wextra -include tests/rc_oracle.h -c tests/rc_cases.c -o /dev/null 2>&1 | head -20
echo "--- example ---"; cc $task_flags -Wall -Wextra -include tests/rc_oracle.h -c examples/rc_trace.c -o /dev/null 2>&1 | head
