#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
mode=${1:-baseline}
bash task_support/core.sh "$mode"
if [[ $mode != target ]]; then exit 0; fi
work=$(mktemp -d "${TMPDIR:-/tmp}/voaac-mut.XXXXXX")
trap 'rm -rf "$work"' EXIT
for variant in iir grouping threshold; do
 dir="$work/$variant"
 mkdir -p "$dir"
 cp -R aacenc common tests task_support "$dir/"
 case "$variant" in
 iir) sed 's/states0 = blockSwitchingControl->iirStates\[0\];/states0 = 0;/' aacenc/src/block_switch.c > "$dir/aacenc/src/block_switch.c"; original=aacenc/src/block_switch.c;;
 grouping) sed 's/if (blockSwitchingControlLeft->maxWindowNrg > blockSwitchingControlRight->maxWindowNrg)/if (blockSwitchingControlLeft->maxWindowNrg < blockSwitchingControlRight->maxWindowNrg)/' aacenc/src/block_switch.c > "$dir/aacenc/src/block_switch.c"; original=aacenc/src/block_switch.c;;
 threshold) sed 's/pbThresholdNm1\[i\] = pbThreshold\[i\];/pbThresholdNm1[i] = tmpThreshold2;/' aacenc/src/pre_echo_control.c > "$dir/aacenc/src/pre_echo_control.c"; original=aacenc/src/pre_echo_control.c;;
 esac
 if cmp -s "$original" "$dir/$original"; then echo "MUTATION_NOT_APPLIED $variant"; exit 20; fi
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
