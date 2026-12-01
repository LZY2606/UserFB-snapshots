#!/bin/bash
set -euo pipefail
trap 'echo BUILD_FAILED_LINE=$LINENO >&2' ERR
mkdir -p .task-build
if [[ ${1:-baseline} == target ]]; then
  echo TASK_STAGE=required_files
  test -s src/joint_intra.c
  test -s src/joint_intra.h
  test -s examples/joint_intra_demo.c
  echo TASK_STAGE=forced_header
  cc -std=c11 -Isrc -include src/joint_intra.h -fsyntax-only task_support/header_consumer.c
fi
cmake -S . -B .task-build/codec -DCMAKE_BUILD_TYPE=Release -DKVZ_BIT_DEPTHS=8 -DBUILD_SHARED_LIBS=OFF -DBUILD_TESTS=OFF -DBUILD_KVAZAAR_BINARY=OFF -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build .task-build/codec --clean-first --parallel 4
cc -std=c11 -O2 -Isrc task_support/baseline.c .task-build/codec/libkvazaar.a -lm -lpthread -o .task-build/baseline
if [[ ${1:-baseline} == target ]]; then
  grep -q '/src/joint_intra.c' .task-build/codec/compile_commands.json
  echo TASK_STAGE=fixed_consumer
  cc -std=c11 -O2 -Isrc task_support/fixed_consumer.c .task-build/codec/libkvazaar.a -lm -lpthread -o .task-build/consumer
  .task-build/consumer
  echo TASK_STAGE=example
  cc -std=c11 -O2 -Isrc examples/joint_intra_demo.c .task-build/codec/libkvazaar.a -lm -lpthread -o .task-build/demo
  rm -f .task-build/joint-demo.hevc
  .task-build/demo .task-build/joint-demo.hevc
  test -s .task-build/joint-demo.hevc
fi
