# Sourced with the fresh normal build; faults replace precisely ratectl.o.
for task_fault in boundary_late skip_odd_income; do
  task_mut=$(mktemp -d .task-build/fault.XXXXXX)
  "$task_obj/mutate" "$task_fault" codec/encoder/core/src/ratectl.cpp "$task_mut/ratectl.cpp"
  c++ $task_flags -c "$task_mut/ratectl.cpp" -o "$task_mut/codec_encoder_core_src_ratectl_cpp.o"
  cp "$task_obj/libcodec.a" "$task_mut/libcodec.a"
  ar rcs "$task_mut/libcodec.a" "$task_mut/codec_encoder_core_src_ratectl_cpp.o"
  c++ $task_flags -include test/encoder/rc_window_oracle.h task_support/driver.c test/encoder/EncUT_RcWindows_task.cpp test/encoder/rc_window_oracle.cpp "$task_mut/libcodec.a" -o "$task_mut/target"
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
  grep -Eq '^FAIL test/encoder/(EncUT_RcWindows_task\.cpp|rc_window_oracle\.cpp|rc_window_oracle\.h):[0-9]+ ' "$task_mut/output.log"
  echo "FAULT_REJECTED $task_fault status=$task_rc"
done
