#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/frame_tiles.c; fi
required_object=
mkdir -p .task-build
if [[ $mode == target ]]; then
 test -s src/frame_tiles.c
 test -s src/frame_tiles.h
fi
cmake -S . -B .task-build/kvz -DBUILD_SHARED_LIBS=OFF -DBUILD_TESTS=OFF -DBUILD_KVAZAAR_BINARY=OFF -DUSE_CRYPTO=OFF -DGIT_SUBMODULE=OFF -DCMAKE_BUILD_TYPE=Release -DKVZ_BIT_DEPTHS=8 >.task-build/configure.log 2>&1 || { tail -30 .task-build/configure.log; exit 1; }
cmake --build .task-build/kvz --target kvazaar --clean-first -j4 >.task-build/build.log 2>&1 || { tail -30 .task-build/build.log; exit 1; }
if [[ $mode == target ]]; then
 required_object=.task-build/kvz/CMakeFiles/kvazaar_objects.dir/src/frame_tiles.c.o
 test -s "$required_object"
 ar t .task-build/kvz/libkvazaar.a | grep -qx frame_tiles.c.o
 cc -std=c11 -Werror=implicit-function-declaration -DKVZ_STATIC_LIB -DKVZ_BIT_DEPTH=8 -I. -I src -I.task-build/kvz -include src/frame_tiles.h task_support/require_api.c "$required_object" .task-build/kvz/libkvazaar.a -lm -pthread -o .task-build/required-api
 .task-build/required-api
fi
cc -std=c11 -DKVZ_STATIC_LIB -I src task_support/baseline.c $required_object .task-build/kvz/libkvazaar.a -lm -pthread -o .task-build/baseline
if [[ $mode == target ]]; then
  test -s examples/frame_tiles_demo.c
cc -std=c11 -DKVZ_STATIC_LIB -I src examples/frame_tiles_demo.c "$required_object" .task-build/kvz/libkvazaar.a -lm -pthread -o .task-build/frame-tiles-demo
rm -f .task-build/frame-tiles.h265
.task-build/frame-tiles-demo .task-build/frame-tiles.h265
test -s .task-build/frame-tiles.h265
cc -std=c11 -DKVZ_STATIC_LIB -I. -I src tests/frame_tiles.c task_support/driver.c "$required_object" .task-build/kvz/libkvazaar.a -lm -pthread -o .task-build/target
  # Some sandboxed environments deny mktemp in the system Darwin temp dir;
  # fall back to a workspace-local log instead of aborting the harness.
  output_log=$(mktemp 2>/dev/null || echo ".task-build/target-output.$$.log")
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in geometry dependency pipeline; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
