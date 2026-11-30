#!/bin/bash
set -euo pipefail
objects=()
while IFS= read -r object; do test -s "$object"; objects+=("$object"); done < .task-build/objects.list
test "${#objects[@]}" -gt 0
cc -std=c99 -O2 -I. -Isrc task_support/driver.c tests/reliability_cases.c "${objects[@]}" -o .task-build/target
cc -std=c99 -O2 -I. -Isrc examples/reliability_dump.c "${objects[@]}" -o .task-build/reliability_dump
.task-build/probe normal
rm -f .task-build/example.yuv .task-build/example.mask
.task-build/reliability_dump .task-build/damaged.264 .task-build/example
test -s .task-build/example.yuv
test -s .task-build/example.mask
cmp .task-build/example.yuv .task-build/damaged.expected.yuv
test "$(wc -c < .task-build/example.mask | tr -d ' ')" = 4608
cc -std=c99 -O2 -Werror=implicit-function-declaration -I. -Isrc task_support/api_consumer.c "${objects[@]}" -o .task-build/api_consumer
.task-build/api_consumer
