set -euo pipefail
cd "$(dirname "$0")/.."
if [[ ${1:-baseline} == target ]]; then
  test -s src/opus-trim.ts
  test -s test/task-regression.cjs
fi
node task_support/compile.cjs
if [[ ${1:-baseline} == target ]]; then
  node task_support/consumer.cjs
  out=$(node --test --test-reporter=tap test/task-regression.cjs)
  printf '%s\n' "$out"
  grep -Eq '^ok [0-9]+ - Opus trim$' <<< "$out"
  grep -q '^# skipped 0$' <<< "$out"
fi
node task_support/baseline.cjs
