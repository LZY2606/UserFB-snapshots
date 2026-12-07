#!/usr/bin/env bash
# Build and run the device-free notifySourceChanged() playback example.
#
# The example lives in task_src/playback_example.cpp with its main() guarded by
# TASK_BUILD_PLAYBACK_EXAMPLE so that task_support/build.sh can compile the same
# file as an ordinary extra translation unit linked into the baseline/target
# harness binaries (which provide their own main). This script builds the JUCE
# objects via the regular build entry, then compiles the example with the guard
# and links it against those objects.
set -euo pipefail
cd "$(dirname "$0")/.."

bash task_support/build.sh baseline

cxx=${CXX:-c++}
flags=(-std=c++17 -O0 -DNDEBUG
       -DJUCE_GLOBAL_MODULE_SETTINGS_INCLUDED=1
       -DJUCE_STANDALONE_APPLICATION=1
       -DJUCE_USE_CURL=0 -DJUCE_WEB_BROWSER=0
       -I. -Imodules -pthread
       -DTASK_BUILD_PLAYBACK_EXAMPLE)

platform=()
if [[ $(uname -s) == Darwin ]]; then
  platform=(-framework Cocoa -framework Foundation -framework IOKit
            -framework Security -framework Accelerate)
else
  platform=(-ldl -lrt)
fi

"$cxx" "${flags[@]}" task_src/playback_example.cpp \
  .task-build/juce_core.o .task-build/juce_events.o \
  .task-build/juce_audio_basics.o .task-build/transport.o \
  "${platform[@]}" -o .task-build/playback_example

.task-build/playback_example
