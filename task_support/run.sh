#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/picture_parallel.cc; fi
required_object=
mkdir -p .task-build
if [[ $mode == target ]]; then
 test -s libde265/picture-scheduler.cc
 test -s libde265/picture-scheduler.h
fi
cmake -S . -B .task-build/de265 -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DENABLE_SDL=OFF -DENABLE_SIMD=OFF -DENABLE_DECODER=OFF -DENABLE_ENCODER=OFF -DENABLE_SHERLOCK265=OFF -DENABLE_INTERNAL_DEVELOPMENT_TOOLS=OFF >.task-build/configure.log 2>&1 || { tail -30 .task-build/configure.log; exit 1; }
cmake --build .task-build/de265 --target de265 --clean-first -j4 >.task-build/build.log 2>&1 || { tail -30 .task-build/build.log; exit 1; }
if [[ $mode == target ]]; then
 test -s .task-build/de265/libde265/CMakeFiles/de265.dir/picture-scheduler.cc.o
 ar t .task-build/de265/libde265/libde265.a | grep -qx picture-scheduler.cc.o
 required_object=.task-build/de265/libde265/CMakeFiles/de265.dir/picture-scheduler.cc.o
 c++ -std=c++17 -DHAVE_CONFIG_H -DLIBDE265_STATIC_BUILD -I. -I.task-build/de265 -I.task-build/de265/libde265 -include libde265/picture-scheduler.h task_support/require_api.cpp $required_object .task-build/de265/libde265/libde265.a -pthread -o .task-build/required-api
 .task-build/required-api
fi
c++ -std=c++17 -DHAVE_CONFIG_H -DLIBDE265_STATIC_BUILD -I. -I.task-build/de265 -I.task-build/de265/libde265 task_support/baseline.cpp $required_object .task-build/de265/libde265/libde265.a -pthread -o .task-build/baseline
if [[ $mode == target ]]; then
  test -s examples/picture_parallel_demo.cc
c++ -std=c++17 -DHAVE_CONFIG_H -DLIBDE265_STATIC_BUILD -I. -I.task-build/de265 -I.task-build/de265/libde265 examples/picture_parallel_demo.cc $required_object .task-build/de265/libde265/libde265.a -pthread -o .task-build/picture-demo
.task-build/picture-demo testdata/girlshy.h265
c++ -std=c++17 -DHAVE_CONFIG_H -DLIBDE265_STATIC_BUILD -I. -I.task-build/de265 -I.task-build/de265/libde265 task_support/driver.c tests/picture_parallel.cc $required_object .task-build/de265/libde265/libde265.a -pthread -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in dependency lifetime compat; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
