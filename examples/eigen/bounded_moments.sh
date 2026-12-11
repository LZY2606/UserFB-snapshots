#!/usr/bin/env bash
# Build and run the box-constrained moment check against the bundled Eigen.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"
out="${TMPDIR:-/tmp}/mcmc_bounded_moments.$$"
"${CXX:-c++}" -std=c++14 -O2 -w -DMCMC_ENABLE_EIGEN_WRAPPERS \
    -I"$root/include" -I"${EIGEN_INCLUDE_PATH:-$root/third_party/eigen}" \
    "$here/bounded_moments.cpp" "$root"/src/*.cpp -o "$out"
"$out" "$@"
rm -f "$out"
