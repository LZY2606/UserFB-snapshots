#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s tests/lexical.cpp; fi
mkdir -p .task-build
if [[ ! -f .task-build/editor.o || TextEditor.cpp -nt .task-build/editor.o || TextEditor.h -nt .task-build/editor.o ]]; then c++ -std=c++17 -O0 -I. -Ivendor/imgui -include imgui_internal.h -c TextEditor.cpp -o .task-build/editor.o; fi
for src in imgui imgui_draw imgui_tables imgui_widgets; do if [[ ! -f .task-build/$src.o || vendor/imgui/$src.cpp -nt .task-build/$src.o || vendor/imgui/imgui.h -nt .task-build/$src.o ]]; then c++ -std=c++17 -O0 -Ivendor/imgui -c vendor/imgui/$src.cpp -o .task-build/$src.o; fi; done
if [[ $mode == target ]]; then
  c++ -std=c++17 -O0 -I. -Ivendor/imgui task_support/driver.c tests/lexical.cpp .task-build/*.o -o .task-build/target
  output_log=$(mktemp .task-build/target-output.XXXXXX)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in raw incremental frames; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
baseline_flags=(); if [[ $mode == baseline ]]; then baseline_flags=(-DSTARTING_POINT); fi
c++ -std=c++17 -O0 -I. -Ivendor/imgui ${baseline_flags[@]+"${baseline_flags[@]}"} task_support/baseline.cpp .task-build/*.o -o .task-build/baseline
.task-build/baseline
