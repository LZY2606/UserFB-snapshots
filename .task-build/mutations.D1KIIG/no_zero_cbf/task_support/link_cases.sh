#!/bin/bash
set -euo pipefail
src_dir=$1
build_dir=$2
test_exe=$3
test -s "$src_dir/tests/rext_residual_cases.cc"
test -s "$src_dir/tests/rext_residual_model.cc"
test -s "$src_dir/tests/rext_residual_model.h"
c++ -std=c++17 -DLIBDE265_STATIC_BUILD -I"$src_dir" -I"$build_dir" -x c++ -c "$src_dir/task_support/driver.c" -o "$build_dir/driver.o"
c++ -std=c++17 -DLIBDE265_STATIC_BUILD -I"$src_dir" -I"$build_dir" -include "$src_dir/tests/rext_residual_model.h" "$src_dir/tests/rext_residual_cases.cc" "$src_dir/tests/rext_residual_model.cc" "$build_dir/driver.o" "$build_dir/libde265/libde265.a" -pthread -lm -o "$test_exe"
