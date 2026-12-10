#!/usr/bin/env bash
# CPU ratio table: new vs baseline, single setup + N solves, best of REPS.
set -uo pipefail
cd "$(dirname "$0")"
NRHS=${1:-4}; REPS=${2:-5}
best() { local b=1e30; for r in $(seq "$REPS"); do local t; t=$("$1" "${@:2}" | sed -n 's/.*total_cpu=\(.*\)$/\1/p'); awk -v a="$t" -v z="$b" 'BEGIN{exit !(a<z)}' && b=$t; done; echo "$b"; }
for dir in ky kx; do for w in 1e-3 1e-4; do for n in 128 256 512 768; do
    tn=$(best ./exp        nrhs=$NRHS n=$n $dir=$w)
    tb=$(best ./exp_baseline nrhs=$NRHS n=$n $dir=$w)
    ratio=$(awk -v a="$tn" -v b="$tb" 'BEGIN{printf "%.3f", a/b}')
    inew=$(./exp n=$n $dir=$w | sed -n 's/^iterations=\([0-9]*\).*/\1/p')
    ibase=$(./exp_baseline n=$n $dir=$w | sed -n 's/^iterations=\([0-9]*\).*/\1/p')
    printf '%s=%-5s n=%-4s iters %3s/%3s  cpu %9s/%9s ratio=%s\n' "$dir" "$w" "$n" "$inew" "$ibase" "$tn" "$tb" "$ratio"
done; done; done
