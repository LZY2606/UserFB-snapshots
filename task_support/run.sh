set -euo pipefail
cd "$(dirname "$0")/.."
export GOTOOLCHAIN=local GOPROXY=off GOSUMDB=off CGO_ENABLED=0
if [[ ${1:-baseline} == target ]]; then
  test -s steering.go
  test -s task_regression_test.go
  go run ./task_support/consumer
  output=$(go test . -run '^TestSteeringPlan$' -count=1 -v)
  printf '%s\n' "$output"
  grep -q '^--- PASS: TestSteeringPlan ' <<<"$output"
fi
go run ./task_support/baseline
