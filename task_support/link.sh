#!/bin/bash
set -euo pipefail
compiler=${CXX:-c++}
flags=(-std=c++17 -O0 -g0 -I. -Iinclude -Iexternal/eigen)
for path in include/cinolib/multires_detail.h include/cinolib/multires_detail.cpp include/cinolib/detail/multires_projection.h include/cinolib/detail/multires_projection.cpp examples/multires_detail.cpp; do test -s "$path"; done
# Headers must support separate compilation; unlike optional upstream header-only APIs,
# these two new .cpp units are linked explicitly once into each program.
"$compiler" "${flags[@]}" -include include/cinolib/multires_detail.h -include include/cinolib/detail/multires_projection.h -c include/cinolib/multires_detail.cpp -o .task-build/detail.o
"$compiler" "${flags[@]}" -include include/cinolib/detail/multires_projection.h -c include/cinolib/detail/multires_projection.cpp -o .task-build/projection.o
objects=(.task-build/detail.o .task-build/projection.o)
"$compiler" "${flags[@]}" task_support/api_consumer.cpp "${objects[@]}" -o .task-build/api_consumer
.task-build/api_consumer
"$compiler" "${flags[@]}" examples/multires_detail.cpp "${objects[@]}" -o .task-build/example
rm -f .task-build/detail.obj
.task-build/example .task-build/detail.obj
test -s .task-build/detail.obj
awk '/^v / {v++} /^f / {f++} END {exit !(v>0&&f>0)}' .task-build/detail.obj
"$compiler" "${flags[@]}" -c task_support/driver.c -o .task-build/driver.o
"$compiler" "${flags[@]}" tests/multires_detail.cpp .task-build/driver.o "${objects[@]}" -o .task-build/target
