#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s test/texture_view.c; fi
mkdir -p .task-build
target_build=OFF
if [[ $mode == target ]]; then
  test -s examples/renderer/texture_view.c
  target_build=ON
fi
cmake -S task_support -B .task-build/cmake -DTASK_TARGET="$target_build" -DCMAKE_BUILD_TYPE=Debug -DSDL_SHARED=OFF -DSDL_STATIC=ON -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF -DSDL_TEST_LIBRARY=OFF -DSDL_INSTALL=OFF -DSDL_UNINSTALL=OFF -DSDL_AUDIO=OFF -DSDL_GPU=OFF -DSDL_CAMERA=OFF -DSDL_JOYSTICK=OFF -DSDL_HAPTIC=OFF -DSDL_HIDAPI=OFF -DSDL_POWER=OFF -DSDL_SENSOR=OFF -DSDL_DIALOG=OFF -DSDL_TRAY=OFF -DSDL_NOTIFICATION=ON -DSDL_COCOA=OFF -DSDL_X11=OFF -DSDL_WAYLAND=OFF -DSDL_KMSDRM=OFF -DSDL_OPENGL=OFF -DSDL_OPENGLES=OFF -DSDL_RENDER_METAL=OFF -DSDL_METAL=OFF -DSDL_VULKAN=OFF -DSDL_RENDER_GPU=OFF -DSDL_OFFSCREEN=OFF -DSDL_DUMMYVIDEO=ON -DSDL_LIBICONV=OFF
cmake --build .task-build/cmake --clean-first --target task_baseline --parallel 4
if [[ $mode == target ]]; then
  test -s examples/renderer/texture_view.c
cmake -S task_support -B .task-build/cmake -DTASK_TARGET=ON
cmake --build .task-build/cmake --target task_api_consumer --parallel 4
.task-build/api_consumer
cmake --build .task-build/cmake --target task_example --parallel 4
example_output=$(mktemp .task-build/texture-view.XXXXXX)
rm -f "$example_output"
.task-build/texture_view_demo "$example_output"
test -s "$example_output"
head -c 2 "$example_output" | grep -Eq '^P[36]$'
cmake --build .task-build/cmake --target task_regression --parallel 4
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in mapping ordering ownership targets; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/baseline
