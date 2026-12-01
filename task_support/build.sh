#!/bin/bash
set -euo pipefail
mkdir -p .task-build
if [[ $1 == target ]]; then
    test -s src/h264bsd_reliability.c
    test -s src/h264bsd_reliability.h
    test -s examples/reliability_dump.c
fi
objects=()
while IFS= read -r source; do
    object=".task-build/$(basename "${source%.c}").o"
    if [[ $1 == target ]]; then
        cc -std=c99 -O2 -I. -Isrc -include src/h264bsd_reliability.h -c "$source" -o "$object"
    else
        cc -std=c99 -O2 -I. -Isrc -c "$source" -o "$object"
    fi
    objects+=("$object")
done < <(find src -maxdepth 1 -name '*.c' | sort)
test "${#objects[@]}" -gt 0
printf '%s\n' "${objects[@]}" > .task-build/objects.list
cc -std=c99 -O2 -I. -Isrc task_support/probe.c "${objects[@]}" -o .task-build/probe
