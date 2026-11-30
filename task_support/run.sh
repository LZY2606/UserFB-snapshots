set -euo pipefail
cd "$(dirname "$0")/.."
if [[ ${1:-baseline} == target ]]; then
  test -s src/core/verified-seek.js
  test -s test/task-regression.mjs
  node task_support/consumer.mjs
  out=$(node --test --test-reporter=tap test/task-regression.mjs)
  printf '%s\n' "$out"
  grep -Eq '^ok [0-9]+ - Verified FLV seek$' <<< "$out"
  grep -q '^# skipped 0$' <<< "$out"
fi
node task_support/baseline.mjs
