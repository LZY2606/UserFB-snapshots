#!/usr/bin/env bash
# Refinement sweep: the same problems on successively finer grids.
set -euo pipefail
cd "$(dirname "$0")"
make -s pde_solve
for case in "ky=1e-3" "field=inclusions contrast=1e6" ""; do
    for n in 128 256 512; do
        printf '%-32s n=%-4s ' "${case:-isotropic}" "$n"
        ./pde_solve n=$n $case | awk -F= '/^(iterations|true_residual|error_inf|levels|operator_complexity)=/{printf "%s=%s ", $1, $2} END{print ""}'
    done
done
