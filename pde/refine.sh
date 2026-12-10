#!/usr/bin/env bash
# Refinement sweep: the same problems on successively finer grids.
set -euo pipefail
cd "$(dirname "$0")"
make -s pde_solve
run() { # label, then problem args
    local label="$1"; shift
    for n in 128 256 512; do
        printf '%-32s n=%-4s ' "$label" "$n"
        ./pde_solve "$@" n="$n" | awk -F= '/^(iterations|true_residual|error_inf|levels|operator_complexity)=/{printf "%s=%s ", $1, $2} END{print ""}'
    done
}
run "ky=1e-3" ky=1e-3
run "inclusions contrast=1e6" field=inclusions contrast=1e6
run "isotropic"
