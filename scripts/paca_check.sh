#!/usr/bin/env bash
# Builds libh2.a (BLAS via Accelerate on macOS, system BLAS/LAPACK elsewhere)
# and runs the partial-ACA check on a few geometries.
set -euo pipefail
cd "$(dirname "$0")/.."

if [ "$(uname)" = Darwin ]; then
  BLASLIBS="-framework Accelerate"
  SYS=system.inc.macos
else
  BLASLIBS="-llapack -lblas -lm"
  SYS=system.inc.linux
fi
[ -f options.inc ] || printf 'BRIEF_OUTPUT=1\nUSE_BLAS=1\nOPT=1\nHARITH_RKMATRIX_QUICK_EXIT=1\n' > options.inc
[ -f system.inc ] || cp "$SYS" system.inc

make -j"${JOBS:-4}" libh2.a LIBS="$BLASLIBS" >/dev/null
${CC:-cc} -O2 -DUSE_BLAS -I Library Examples/example_paca_cuboid.c libh2.a \
  $BLASLIBS -lm -o Examples/example_paca_cuboid

if [ $# -gt 0 ]; then
  Examples/example_paca_cuboid "$@"
else
  Examples/example_paca_cuboid sphere 16 slp 1e-4
  Examples/example_paca_cuboid cube 12 dlp 1e-4
  Examples/example_paca_cuboid cube 16 dlp 1e-4
  Examples/example_paca_cuboid 4,2,1 16 dlp 1e-4
fi
