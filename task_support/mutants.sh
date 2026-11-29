#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
# Normal target must pass first. Each mutation uses a fresh copy and a fresh
# unconditional build; no objects or output are copied from an earlier run.
bash task_support/run.sh target
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
for change in tail noise dtx; do
    mkdir "$work/$change"
    tar --exclude=.task-build --exclude=.git -cf - . | tar -xf - -C "$work/$change"
    where="$work/$change"
    if [[ $change == tail ]]; then
        file=amrwbenc/src/wb_vad.c
        from='l_temp2 = vo_L_add(l_temp1, L_shl(*sub_level, 16 - scale));'
        to='l_temp2 = l_temp1;'
    elif [[ $change == noise ]]; then
        file=amrwbenc/src/wb_vad.c
        from='temp = (st->old_level[i] - st->bckr_est[i]);'
        to='temp = (level[i] - st->bckr_est[i]);'
    else
        file=amrwbenc/src/dtx.c
        from='st->dtxHangoverCount = sub(st->dtxHangoverCount, 1);'
        to='st->dtxHangoverCount = 0;'
    fi
    # Literal single replacement; awk is orchestration only.
    awk -v from="$from" -v to="$to" '
        { p=index($0,from); if(p) { n++; $0=substr($0,1,p-1) to substr($0,p+length(from)); } print; }
        END { if(n!=1) { print "anchor count=" n > "/dev/stderr"; exit 9; } }
    ' "$where/$file" > "$where/$file.task-tmp"
    mv "$where/$file.task-tmp" "$where/$file"
    set +e
    (cd "$where" && bash task_support/run.sh target) >"$work/$change.log" 2>&1
    task_rc=$?
    set -e
    # Both 4 (test driver) and 42 (fixed model consumer) are content failures.
    [[ $task_rc == 4 || $task_rc == 42 ]] || { tail -30 "$work/$change.log"; exit 7; }
    grep -E '^ASSERT |^CONTENT_MISMATCH|^FAIL tests/' "$work/$change.log" || exit 8
    echo "MUTANT_REJECTED $change rc=$task_rc"
done
