# Sourced with task_obj/task_flags from the fresh normal build.
for task_fault in dup_income trial_commit window_sum; do
  task_mut=$(mktemp -d .task-build/fault.XXXXXX)
  "$task_obj/mutate" "$task_fault" lib/rate.c "$task_mut/rate.c"
  cc $task_flags -c "$task_mut/rate.c" -o "$task_mut/rate.o"
  cp "$task_obj/libcodec.a" "$task_mut/libcodec.a"
  ar rcs "$task_mut/libcodec.a" "$task_mut/rate.o"
  cc $task_flags -include tests/rc_oracle.h task_support/driver.c tests/rc_cases.c tests/rc_oracle.c "$task_mut/libcodec.a" -lm -o "$task_mut/target"
  echo "FAULT_BUILT $task_fault"
  set +e
  "$task_mut/target" > "$task_mut/output.log" 2>&1
  task_rc=$?
  set -e
  cat "$task_mut/output.log"
  if [[ $task_rc == 0 ]]; then echo "FAULT_SURVIVED $task_fault" >&2; exit 1; fi
  if [[ $task_rc -gt 125 ]]; then echo "FAULT_CRASHED $task_fault status=$task_rc" >&2; exit 1; fi
  [[ $task_rc == 4 ]] || { echo "FAULT_NOT_ASSERTION $task_fault status=$task_rc" >&2; exit 1; }
  grep -q '^RC_MISMATCH ' "$task_mut/output.log"
  grep -Eq '^FAIL tests/(rc_cases\.c|rc_oracle\.c|rc_oracle\.h):[0-9]+ ' "$task_mut/output.log"
  echo "FAULT_REJECTED $task_fault status=$task_rc"
done
