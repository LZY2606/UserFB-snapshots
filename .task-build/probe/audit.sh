#!/bin/bash
set -euo pipefail
cd /Users/lzy/pro/UserFB/workspace/Z20027/attempts/20261201T212758814070Z/repo
. task_support/build.sh
cc $task_flags -include tests/rc_oracle.h task_support/driver.c tests/rc_cases.c tests/rc_oracle.c "$task_obj/libcodec.a" -lm -o .task-build/probe/target
for f in dup_income trial_commit window_sum; do
  m=$(mktemp -d .task-build/probe/fault.XXXXXX)
  "$task_obj/mutate" "$f" lib/rate.c "$m/rate.c"
  cc $task_flags -c "$m/rate.c" -o "$m/rate.o"
  cp "$task_obj/libcodec.a" "$m/libcodec.a"
  ar rcs "$m/libcodec.a" "$m/rate.o"
  cc $task_flags -include tests/rc_oracle.h task_support/driver.c tests/rc_cases.c tests/rc_oracle.c "$m/libcodec.a" -lm -o "$m/target"
  echo "=== FAULT $f ==="
  set +e
  "$m/target" > "$m/log" 2>&1
  rc=$?
  set -e
  echo "rc=$rc"
  grep -m2 "RC_MISMATCH\|^FAIL" "$m/log" || true
  grep -c "RC_MISMATCH" "$m/log" || true
done
