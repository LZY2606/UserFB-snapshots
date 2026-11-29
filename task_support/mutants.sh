#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT
for mutant in lar_previous lattice_time deemphasis; do
  copy="$scratch/$mutant"
  mkdir -p "$copy"
  tar --exclude='./.task-build' --exclude='./.git' -cf - . | tar -xf - -C "$copy"
  (
    cd "$copy"
    patch -p1 < "task_support/mutations/$mutant.patch" > patch.log
    bash task_support/build.sh > compile.log 2>&1
    bash task_support/link.sh >> compile.log 2>&1
    test -s .task-build/target
    set +e
    .task-build/target > content.log 2>&1
    result=$?
    set -e
    cat content.log
    if [[ $result != 4 ]] || ! grep -q 'CONTENT_MISMATCH' content.log || ! grep -q '^FAIL ' content.log; then
      echo "MUTANT_NOT_REJECTED name=$mutant exit=$result" >&2
      exit 1
    fi
    echo "MUTANT_CONTENT_REJECTED name=$mutant exit=4 build=0"
  )
done
