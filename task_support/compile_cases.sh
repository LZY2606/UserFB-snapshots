#!/bin/bash
set -euo pipefail
src_dir=$1
build_dir=$2
test_exe=$3
test -s "$src_dir/tests/rext_residual_cases.cc"
test -s "$src_dir/tests/rext_residual_model.cc"
test -s "$src_dir/tests/rext_residual_model.h"
cmake -S "$src_dir" -B "$build_dir" -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DENABLE_SIMD=OFF -DENABLE_SDL=OFF -DENABLE_DECODER=OFF -DENABLE_ENCODER=OFF -DENABLE_SHERLOCK265=OFF -DENABLE_INTERNAL_DEVELOPMENT_TOOLS=OFF -DWITH_FUZZERS=OFF
cmake --build "$build_dir" --clean-first --target de265 -j 4
bash "$src_dir/task_support/link_cases.sh" "$src_dir" "$build_dir" "$test_exe"
