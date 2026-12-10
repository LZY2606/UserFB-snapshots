#!/usr/bin/env bash
# Remove regenerable scratch artifacts; keep scripts, the original source, and generators.
set -euo pipefail
cd "$(dirname "$0")"
rm -f w2v_* dump_* dt_* t_orig t_new bo bn ko kn no nn co cn cv_* p_orig p_new \
      c_orig c_new o2_* rel_o rss meter_* uni_* sample_pre_test pmu frq cnt san \
      t_orig t_new bo bn 2>/dev/null || true
rm -f *.o *.s *.bin *.json *.profraw *.profdata 2>/dev/null || true
rm -f *.txt 2>/dev/null || true
rm -rf *.dSYM 2>/dev/null || true
echo "cleaned; remaining files:"
ls -1
du -sh .
