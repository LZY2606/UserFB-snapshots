#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/layered_deform_target.cpp; fi
mkdir -p .task-build
sources=(DragonBones/src/dragonBones/animation/Animation.cpp)
while IFS= read -r file; do
  [[ "$file" == "${sources[0]}" ]] || sources+=("$file")
done < <(find DragonBones/src -name '*.cpp' -type f | LC_ALL=C sort)
if [[ $mode == target ]]; then
  test -s DragonBones/src/dragonBones/armature/LayeredDeformBlend.h
  test -s DragonBones/src/dragonBones/armature/LayeredDeformBlend.cpp
  test -s examples/layered_deform.cpp
fi
objects=()
for source_file in "${sources[@]}"; do
  object_path=".task-build/$(echo "$source_file" | tr / _).o"
  c++ -std=c++17 -O0 -Wno-deprecated-declarations -IDragonBones/src -I3rdParty -I. -Itask_support -c "$source_file" -o "$object_path"
  objects+=("$object_path")
done
c++ -std=c++17 -O0 -Wno-deprecated-declarations -IDragonBones/src -I3rdParty -I. -Itask_support task_support/normal.cpp "${objects[@]}" -o .task-build/normal
if [[ $mode == baseline ]]; then
  c++ -std=c++17 -O0 -Wno-deprecated-declarations -IDragonBones/src -I3rdParty -I. -Itask_support task_support/probe.cpp "${objects[@]}" -o .task-build/probe
fi
if [[ $mode == target ]]; then
  c++ -std=c++17 -O0 -Wno-deprecated-declarations -IDragonBones/src -I3rdParty -I. -Itask_support -include dragonBones/armature/LayeredDeformBlend.h task_support/driver.c tests/layered_deform_target.cpp "${objects[@]}" -o .task-build/target
c++ -std=c++17 -O0 -Wno-deprecated-declarations -IDragonBones/src -I3rdParty -I. -Itask_support task_support/entry.cpp "${objects[@]}" -o .task-build/entry
.task-build/entry
c++ -std=c++17 -O0 -Wno-deprecated-declarations -IDragonBones/src -I3rdParty -I. -Itask_support examples/layered_deform.cpp "${objects[@]}" -o .task-build/example
c++ -std=c++17 task_support/example_check.cpp -o .task-build/example_check
example_dir=$(mktemp -d)
.task-build/example "$example_dir/ffd.txt"
test -s "$example_dir/ffd.txt"
.task-build/example_check "$example_dir/ffd.txt"
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in mix topology publication; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
.task-build/normal
if [[ $mode == baseline ]]; then .task-build/probe; fi
