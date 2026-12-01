#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
bash task_support/core.sh "$mode"
bash task_support/upstream-vectors.sh
if [[ $mode != target ]]; then exit 0; fi
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
for variant in scfsi sentinel reservoir; do
 dir="$work/$variant"
 mkdir -p "$dir"
 cp minimp3.h minimp3_ex.h "$dir/"
 cp -R task_support tests "$dir/"
 case "$variant" in
 scfsi) sed 's/if (scfsi \& 8)/if (scfsi \& 4)/' minimp3.h > "$dir/minimp3.h";;
 sentinel) sed 's/ist_pos\[k\] = (s == max_scf ? -1 : s);/ist_pos[k] = s;/' minimp3.h > "$dir/minimp3.h";;
 reservoir) sed 's/h->reserv_buf + MINIMP3_MAX(0, h->reserv - main_data_begin)/h->reserv_buf/' minimp3.h > "$dir/minimp3.h";;
 esac
 if cmp -s minimp3.h "$dir/minimp3.h"; then echo "MUTATION_NOT_APPLIED $variant"; exit 20; fi
 set +e
 (cd "$dir"; bash task_support/core.sh target) > "$work/$variant.log" 2>&1
 status=$?
 set -e
 cat "$work/$variant.log"
 if [[ $status != 4 ]] || ! grep -Eq '^FAIL tests/' "$work/$variant.log"; then
  echo "CONTENT_REJECTION_MISSING variant=$variant status=$status"; exit 21
 fi
 echo "CONTENT_REJECTED variant=$variant assertion=1 status=4"
done
