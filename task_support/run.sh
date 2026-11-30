set -euo pipefail
cd "$(dirname "$0")/.."
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
production=core/src/main/java/be/tarsos/dsp
if [[ ${1:-baseline} == target ]]; then
  test -s "$production/FrameSpan.java"
  test -s test/TaskRegression.java
  javac -d "$dir" -sourcepath core/src/main/java:task_support:test "$production/FrameSpan.java" task_support/Consumer.java test/TaskRegression.java
  java -ea -cp "$dir" Consumer
  out=$(java -ea -cp "$dir" TaskRegression)
  printf '%s\n' "$out"
  grep -q '^CLIP_WINDOWS_COMPLETE$' <<<"$out"
fi
javac -d "$dir" -sourcepath core/src/main/java:task_support:test task_support/Baseline.java
java -ea -cp "$dir" Baseline
