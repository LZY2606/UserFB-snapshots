#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s libmov/test/live-reader-test.c; fi
mkdir -p .task-build
if [[ $mode == target ]]; then
  test -s libmov/include/mov-live-reader.h
  test -s libmov/source/mov-live-reader.c
fi
task_objects_dir=$(mktemp -d .task-build/objects.XXXXXX)
for task_source in libmov/source/*.c; do
  task_name=$(basename "$task_source" .c)
  if [[ "$task_source" == libmov/source/mov-live-reader.c ]]; then
    cc -std=c99 -DNDEBUG -I. -Ilibmov/include -Ilibmov/source -include libmov/include/mov-live-reader.h -c "$task_source" -o "$task_objects_dir/$task_name.o"
  else
    cc -std=c99 -DNDEBUG -I. -Ilibmov/include -Ilibmov/source -c "$task_source" -o "$task_objects_dir/$task_name.o"
  fi
done
ar rcs "$task_objects_dir/libmov.a" "$task_objects_dir"/*.o
if [[ $mode == target ]]; then
  cc -std=c99 -I. -Ilibmov/include task_support/api_consumer.c "$task_objects_dir/mov-live-reader.o" "$task_objects_dir/libmov.a" -lm -o .task-build/api_consumer
.task-build/api_consumer
cc -std=c99 -I. -Ilibmov/include task_support/driver.c libmov/test/live-reader-test.c "$task_objects_dir/mov-live-reader.o" "$task_objects_dir/libmov.a" -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in reorder watermarks atomic lifetime; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
cc -std=c99 -I. -Ilibmov/include task_support/baseline.c "$task_objects_dir/libmov.a" -lm -o .task-build/baseline
.task-build/baseline
