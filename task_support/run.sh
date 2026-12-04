#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
[[ $mode == baseline || $mode == target ]] || exit 2
if [[ $mode == target ]]; then
  test -s src/test/java/org/jcodec/codecs/prores/Prores4444Test.java
  test -s samples/Prores4444RoundTrip.java
fi
rm -rf .task-build/classes
mkdir -p .task-build/classes
javac --release 8 -Xlint:-options -sourcepath src/main/java -d .task-build/classes task_support/Check.java task_support/Baseline.java
java -cp .task-build/classes task_support.Baseline
if [[ $mode == target ]]; then
  javac --release 8 -Xlint:-options -sourcepath src/main/java -cp .task-build/classes -d .task-build/classes task_support/Runner.java src/test/java/org/jcodec/codecs/prores/Prores4444Test.java samples/Prores4444RoundTrip.java
  output_log=$(mktemp)
  trap 'rm -f "$output_log"' EXIT
  java -cp .task-build/classes task_support.Runner > "$output_log" 2>&1
  cat "$output_log"
  for g in color alpha boundaries; do grep -Eq "^GROUP $g checks=[1-9][0-9]* COMPLETE$" "$output_log"; done
  grep -qx 'TARGET_COMPLETE' "$output_log"
  rm -f .task-build/roundtrip.prores .task-build/roundtrip.alpha16le
  java -cp .task-build/classes Prores4444RoundTrip .task-build/roundtrip.prores .task-build/roundtrip.alpha16le
  test -s .task-build/roundtrip.prores
  test -s .task-build/roundtrip.alpha16le
  java -cp .task-build/classes org.jcodec.codecs.prores.Prores4444Test .task-build/roundtrip.prores .task-build/roundtrip.alpha16le
fi
