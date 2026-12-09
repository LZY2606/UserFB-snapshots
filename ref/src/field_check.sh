#!/bin/bash
# Build a serial debug miniFE in a scratch directory, solve the boxes that
# have reference fields under reference/, and print how far x.vec is from them.
# Also runs one stretched box with the normal build and shows the CG summary.
set -e
here="$(cd "$(dirname "$0")" && pwd)"
work="$(mktemp -d "${TMPDIR:-/tmp}/minife-check.XXXXXX")"
trap 'rm -rf "$work"' EXIT
cp -R "$here/.." "$work/ref"
cd "$work/ref/src"
make -f Makefile.gnu.serial clean >/dev/null 2>&1 || true
make -f Makefile.gnu.serial -j4 >/dev/null 2>&1
cp miniFE.x "$work/miniFE.release"
make -f Makefile.gnu.serial clean >/dev/null 2>&1
make -f Makefile.gnu.serial -j4 \
  "CPPFLAGS=-I. -I../utils -I../fem -DMINIFE_SCALAR=double -DMINIFE_LOCAL_ORDINAL=int -DMINIFE_GLOBAL_ORDINAL=int -DMINIFE_CSR_MATRIX -DMINIFE_DEBUG" \
  >/dev/null 2>&1
for f in "$here"/reference/field_*.txt; do
  dims="$(basename "$f" .txt)"; dims="${dims#field_}"
  IFS=x read -r nx ny nz <<< "$dims"
  run="$work/run_$dims"; mkdir -p "$run"; cd "$run"
  "$work/ref/src/miniFE.x" -nx "$nx" -ny "$ny" -nz "$nz" > out.txt 2>&1
  printf '%-10s iterations %-5s ' "$dims" "$(grep -o 'Iterations: [0-9]*' miniFE.*.yaml | awk '{print $2}')"
  python3 "$here/compare_field.py" "$f" x.vec.1.0
done
run="$work/run_stretched"; mkdir -p "$run"; cd "$run"
"$work/miniFE.release" -nx 240 -ny 12 -nz 12 -verify_solution 1 > out.txt 2>&1
echo "240x12x12 (release):"
grep -E "Initial Residual|Iteration = (100|200)|Final Resid Norm|solution" out.txt | sed 's/^/  /'
