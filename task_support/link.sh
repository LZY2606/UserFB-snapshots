#!/bin/bash
set -euo pipefail
compiler=${CXX:-c++}
flags=(-std=c++17 -O0 -g0 -DPOLYMESH_ENABLE_ASSERTIONS -I. -Isrc -Ivendor/clean-core/src)
for path in src/polymesh/algorithms/grid_atlas.hh src/polymesh/algorithms/grid_atlas.cc src/polymesh/detail/grid_quotient.hh src/polymesh/detail/grid_quotient.cc examples/grid_atlas.cpp; do test -s "$path"; done
"$compiler" "${flags[@]}" -include src/polymesh/algorithms/grid_atlas.hh -include src/polymesh/detail/grid_quotient.hh -c src/polymesh/algorithms/grid_atlas.cc -o .task-build/grid.o
"$compiler" "${flags[@]}" -include src/polymesh/detail/grid_quotient.hh -c src/polymesh/detail/grid_quotient.cc -o .task-build/quotient.o
objects=(.task-build/mesh.o .task-build/assert.o .task-build/debug.o .task-build/obj.o .task-build/grid.o .task-build/quotient.o)
"$compiler" "${flags[@]}" task_support/api_consumer.cpp "${objects[@]}" -o .task-build/api_consumer
.task-build/api_consumer
"$compiler" "${flags[@]}" examples/grid_atlas.cpp "${objects[@]}" -o .task-build/example
rm -f .task-build/grid.obj
.task-build/example .task-build/grid.obj
test -s .task-build/grid.obj
awk '/^v / {v++} /^f / {f++} END {exit !(v>0&&f>0)}' .task-build/grid.obj
"$compiler" "${flags[@]}" -c task_support/driver.c -o .task-build/driver.o
"$compiler" "${flags[@]}" checks/test_grid_atlas.cpp .task-build/driver.o "${objects[@]}" -o .task-build/target
