#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
if [[ $mode == target ]]; then test -s task_support/regression.cpp; fi
mkdir -p .task-build
if [[ $mode == target ]]; then
  test -s CPP/Clipper2Lib/src/clipper.snapmask.cpp
  c++ -std=c++17 -ICPP/Clipper2Lib/include -I. task_support/fixed-consumer.cpp CPP/Clipper2Lib/src/clipper.engine.cpp CPP/Clipper2Lib/src/clipper.offset.cpp CPP/Clipper2Lib/src/clipper.rectclip.cpp CPP/Clipper2Lib/src/clipper.triangulation.cpp CPP/Clipper2Lib/src/clipper.snapmask.cpp -lm -o .task-build/fixed-consumer
  .task-build/fixed-consumer
  c++ -std=c++17 -ICPP/Clipper2Lib/include -I. task_support/driver.c task_support/regression.cpp CPP/Clipper2Lib/src/clipper.engine.cpp CPP/Clipper2Lib/src/clipper.offset.cpp CPP/Clipper2Lib/src/clipper.rectclip.cpp CPP/Clipper2Lib/src/clipper.triangulation.cpp CPP/Clipper2Lib/src/clipper.snapmask.cpp -lm -o .task-build/target
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  set +e
  .task-build/target >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in snapNested snapOptimal snapFailure; do
    grep -Eq "^GROUP ${group} cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$" "$output_log"
  done
  grep -Eq '^TARGET_COMPLETE cases=[1-9][0-9]*$' "$output_log"
fi
c++ -std=c++17 -ICPP/Clipper2Lib/include -I. task_support/baseline.cpp CPP/Clipper2Lib/src/clipper.engine.cpp CPP/Clipper2Lib/src/clipper.offset.cpp CPP/Clipper2Lib/src/clipper.rectclip.cpp CPP/Clipper2Lib/src/clipper.triangulation.cpp -lm -o .task-build/baseline
.task-build/baseline
