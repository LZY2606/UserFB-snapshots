# Sourced by run.sh. Explicit upstream portable .cpp source closure.
mkdir -p .task-build
task_obj=$(mktemp -d .task-build/objects.XXXXXX)
task_flags='-std=c++11 -O1 -pthread -I. -Icodec/api -Icodec/api/wels -Icodec/common/inc -Icodec/encoder/core/inc -Icodec/encoder/plus/inc -Icodec/decoder/core/inc -Icodec/decoder/plus/inc -Icodec/processing/interface -Icodec/processing/src/common'
if [[ $mode == target ]]; then
  test -s test/encoder/rc_window_oracle.h
  test -s test/encoder/rc_window_oracle.cpp
  test -s examples/rc_windows_trace.cpp
  c++ $task_flags -include test/encoder/rc_window_oracle.h -fsyntax-only test/encoder/rc_window_oracle.cpp
  c++ $task_flags -include test/encoder/rc_window_oracle.h -fsyntax-only examples/rc_windows_trace.cpp
fi
while IFS= read -r task_src; do
  test -s "$task_src"
  task_name=$(printf '%s' "$task_src" | tr '/.' '__')
  case "$task_src" in
    codec/decoder/*) task_module='-Icodec/decoder/core/inc -Icodec/decoder/plus/inc' ;;
    codec/encoder/*) task_module='-Icodec/encoder/core/inc -Icodec/encoder/plus/inc -Icodec/processing/interface' ;;
    codec/processing/*) task_module='-Icodec/processing/interface -Icodec/processing/src/common -Icodec/processing/src/adaptivequantization -Icodec/processing/src/downsample -Icodec/processing/src/scrolldetection -Icodec/processing/src/vaacalc' ;;
    *) task_module='-Icodec/common/inc' ;;
  esac
  c++ $task_module $task_flags -c "$task_src" -o "$task_obj/$task_name.o"
done < task_support/sources.txt
ar rcs "$task_obj/libcodec.a" "$task_obj/"*.o
c++ $task_flags task_support/baseline.cpp "$task_obj/libcodec.a" -o .task-build/baseline
cc -std=c99 -O1 task_support/mutate.c -o "$task_obj/mutate"
