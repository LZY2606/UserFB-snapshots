#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
mkdir -p .task-build
export GOCACHE="$PWD/.task-build/go-cache" GOPATH="$PWD/.task-build/go-path" GOPROXY=off GOTOOLCHAIN=local
go build -mod=vendor -o .task-build/mp4ff-mvhevc ./cmd/mp4ff-mvhevc
if [[ $mode == target ]]; then
  test -s cmd/mp4ff-mvhevc/operating_point_test.go
  output_log=$(mktemp 2>/dev/null || echo "$PWD/.task-build/target-run.log")
  trap 'rm -f "$output_log"' EXIT
  set +e
  go test -mod=vendor -count=1 -v ./cmd/mp4ff-mvhevc -run '^(TestOperatingPointMapping|TestOperatingPointPayload|TestOperatingPointRoundTrip)$' >"$output_log" 2>&1
  status=$?
  set -e
  cat "$output_log"
  [[ $status == 0 ]] || exit "$status"
  for group in TestOperatingPointMapping TestOperatingPointPayload TestOperatingPointRoundTrip; do
    grep -Eq "^=== RUN +${group}$" "$output_log"
    grep -Eq "^--- PASS: ${group} " "$output_log"
    if grep -Eq "^[[:space:]]*--- (SKIP|FAIL): ${group}([/ ]|$)" "$output_log"; then exit 4; fi
    grep -Eq "TASK_GROUP_DONE ${group} checks=[1-9][0-9]*$" "$output_log"
  done
  grep -qx 'PASS' "$output_log"
fi
.task-build/mp4ff-mvhevc add cmd/mp4ff-mvhevc/testdata/stereo_spatial.mp4 .task-build/remux.mp4
go run -mod=vendor ./task_support/baseline
go test -mod=vendor -count=1 ./hevc ./mp4 ./cmd/mp4ff-mvhevc -run '^(TestVPS|TestBuildOinf|TestBuildLinf|TestAddMultiLayerAndInfo|TestAddAppleSpatialMp4|TestInfoAppleSpatial)'
