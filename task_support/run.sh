set -euo pipefail
cd "$(dirname "$0")/.."
if [[ ${1:-baseline} == target ]]; then
  test -s lib/m2ts/caption-delay.js
  test -s test/task-regression.cjs
  node task_support/consumer.cjs
  out=$(node --test --test-reporter=tap test/task-regression.cjs)
  printf '%s\n' "$out"
  grep -Eq '^ok [0-9]+ - CEA708 delay$' <<< "$out"
  grep -q '^# skipped 0$' <<< "$out"
fi
node task_support/baseline.cjs
