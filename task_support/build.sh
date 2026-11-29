#!/bin/bash
set -euo pipefail
mode=$1
mkdir -p .task-build
shared=-shared
if [[ $(uname -s) == Darwin ]]; then shared=-dynamiclib; fi
extra=
if [[ $mode == target ]]; then
 test -s src/filter/common/camera_motion.h
 test -s src/filter/common/camera_motion.c
 cc -std=c99 -fPIC -Iinclude -Isrc/filter/common -include camera_motion.h -c src/filter/common/camera_motion.c -o .task-build/camera_motion.o
 extra=.task-build/camera_motion.o
fi
c++ -std=c++11 -fPIC "$shared" -Iinclude -Isrc/filter/common src/filter/baltan/baltan.cpp $extra -o .task-build/baltan.so
cc -std=c99 -fPIC "$shared" -Iinclude -Isrc/filter/common src/filter/vertigo/vertigo.c $extra -lm -o .task-build/vertigo.so
cc -std=c99 -I. -Iinclude task_support/baseline.c -lm ${task_dl:-} -o .task-build/baseline
