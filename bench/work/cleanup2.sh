#!/usr/bin/env bash
# Whitelist cleanup: keep only scripts (.sh), generators (.py) and C sources/tests (.c).
set -euo pipefail
cd "$(dirname "$0")"
find . -maxdepth 1 -type f \
  ! -name '*.sh' ! -name '*.py' ! -name '*.c' \
  -delete
# remove instrumented throwaway copies but keep the pristine baseline and unit tests
rm -f b_orig.c b_new.c c_orig.c c_new.c f_orig.c f_new.c k_orig.c k_new.c \
      num_orig.c num_new.c r_orig.c r_new.c s_orig.c s_new.c trace_orig.c trace_new.c \
      w2v_prof.c w2v_meter.c w2v_phase.c w2v_rss.c 2>/dev/null || true
echo "remaining:"; ls -1; du -sh .
