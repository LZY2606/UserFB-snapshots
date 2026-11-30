#!/bin/bash
set -euo pipefail
if [[ $1 == target ]]; then
  test -s src/elliptic.h
  test -s src/elliptic.cpp
  c++ -std=c++17 -w -Isrc -Iextlib/eigen -Itask_support -I. -include src/elliptic.h -fsyntax-only task_support/header_consumer.cpp
  c++ -std=c++17 -w -Isrc -Iextlib/eigen -Itask_support -I. -fsyntax-only src/elliptic.cpp
fi
mkdir -p .task-build
object_dir=$(mktemp -d .task-build/obj.XXXXXX)
: > .task-build/objects.list
compile_source(){
  source=$1
  obj="$object_dir/$(echo "$source" | tr / _).o"
  c++ -std=c++17 -O1 -w -ffunction-sections -fdata-sections -Isrc -Iextlib/eigen -Itask_support -I. -c "$source" -o "$obj"
  printf '%s\n' "$obj" >> .task-build/objects.list
}
for source in src/util.cpp src/entity.cpp src/expr.cpp src/constrainteq.cpp src/system.cpp src/request.cpp src/group.cpp src/drawentity.cpp src/style.cpp src/polygon.cpp src/srf/curve.cpp src/srf/ratpoly.cpp task_support/host.cpp; do
  compile_source "$source"
done
# The elliptic arc translation unit shares Entity/System/SBezier evaluation
# with the baseline sources above, which now reference it unconditionally, so
# it must be built in every mode.
compile_source src/elliptic.cpp
