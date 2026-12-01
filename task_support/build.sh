#!/bin/bash
set -euo pipefail
trap 'echo BUILD_FAILED_LINE=$LINENO >&2' ERR
mkdir -p .task-build
feature=OFF
if [[ ${1:-baseline} == target ]]; then
  echo TASK_STAGE=required_files
  test -s xvidcore/src/motion/temporal_aq.c
  test -s xvidcore/src/motion/temporal_aq.h
  test -s xvidcore/examples/temporal_aq_demo.c
  echo TASK_STAGE=forced_header
  cc -DARCH_IS_GENERIC -DARCH_IS_64BIT -DHAVE_PTHREAD -std=c99 -Ixvidcore/src -include xvidcore/src/motion/temporal_aq.h -fsyntax-only task_support/header_consumer.c
  feature=ON
fi
cmake -S task_support -B .task-build/codec -DCMAKE_BUILD_TYPE=Release -DTASK_TARGET="$feature" -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build .task-build/codec --clean-first --parallel 4
cc -std=c99 -O2 -Ixvidcore/src -Itask_support task_support/baseline.c task_support/sequence.c .task-build/codec/libxvidcore.a -lm -lpthread -o .task-build/baseline
if [[ ${1:-baseline} == target ]]; then
  grep -q '/motion/temporal_aq.c' .task-build/codec/compile_commands.json
  echo TASK_STAGE=fixed_consumer
  cc -DARCH_IS_GENERIC -DARCH_IS_64BIT -DHAVE_PTHREAD -std=c99 -O2 -Ixvidcore/src -Itask_support task_support/fixed_consumer.c .task-build/codec/libxvidcore.a -lm -lpthread -o .task-build/consumer
  .task-build/consumer
  echo TASK_STAGE=example
  cc -std=c99 -O2 -Ixvidcore/src xvidcore/examples/temporal_aq_demo.c .task-build/codec/libxvidcore.a -lm -lpthread -o .task-build/demo
  rm -f .task-build/temporal-demo.m4v
  .task-build/demo .task-build/temporal-demo.m4v
  test -s .task-build/temporal-demo.m4v
fi
