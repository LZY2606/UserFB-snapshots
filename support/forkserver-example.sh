#!/bin/sh
#
# support/forkserver-example.sh
#
# A small, dependency-free walkthrough of the afl-tmin / afl-analyze -F
# forkserver backend.  It builds the two tools together with the shared
# afl-tool-runner backend and a deterministic local target linked against the
# real LLVM runtime, then shows:
#
#   1. ordinary -F minimization over stdin replay (exact bytes per round);
#   2. persistent mode reusing one target process across all analysis rounds;
#   3. the explicit -F/-Q mutual-exclusion error.
#
# The script uses support/file-shm.c, the same file-backed SHM adaptation as
# support/run.sh, so it also runs on hosts where SysV shmat is denied.
#
# Usage: sh support/forkserver-example.sh

set -eu

cd "$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)"

cc=${CC:-cc}
work=$(mktemp -d "${TMPDIR:-/tmp}/fst-example.XXXXXX")
trap 'rm -rf "$work"' EXIT HUP INT TERM

export SHM_ROOT="$work/shm"
mkdir -p "$SHM_ROOT"

# Build the tools with the shared runner and the file-SHM shim.

common_flags="-std=gnu11 -O1 -Wno-pointer-sign -Wno-format \
  -Wno-deprecated-declarations \
  -DBIN_PATH=\".\" -DAFL_PATH=\".\" -DDOC_PATH=\"docs\" \
  -Dshmget=check_shmget -Dshmat=check_shmat -Dshmctl=check_shmctl"

# shellcheck disable=SC2086
$cc $common_flags afl-tmin.c support/file-shm.c afl-tool-runner.c \
  -o "$work/afl-tmin"
# shellcheck disable=SC2086
$cc $common_flags afl-analyze.c support/file-shm.c afl-tool-runner.c \
  -o "$work/afl-analyze"

# The upstream runtime protocol object and the deterministic test target.

$cc -std=gnu11 -O1 -Wno-pointer-sign -Dshmat=check_shmat \
  -c llvm_mode/afl-llvm-rt.o.c -o "$work/runtime.o"

$cc -std=gnu11 -O1 -Wno-pointer-sign -I. \
  tests/forkserver_target.c support/file-shm.c "$work/runtime.o" \
  -o "$work/target"

printf 'FDBK-0123456' > "$work/seed"

echo "== 1. afl-tmin -F over stdin (one forkserver, exact replay) =="
FST_MODE=replay FST_LOG="$work/replay.log" \
  "$work/afl-tmin" -F -i "$work/seed" -o "$work/min" \
  -m none -t 1000 -- "$work/target" > "$work/tmin.out" 2>&1
grep -q 'We.re done here' "$work/tmin.out"
printf 'minimized bytes: '
od -An -tx1 "$work/min" | tr -d ' \n'
echo
printf 'target read records: '
grep -c '^READ ' "$work/replay.log"

echo "== 2. afl-analyze -F in persistent mode (one process identity) =="
FST_MODE=persist __AFL_PERSISTENT=1 FST_LOG="$work/persist.log" \
  "$work/afl-analyze" -F -i "$work/seed" -m none -t 2000 \
  -- "$work/target" > "$work/analyze.out" 2>&1
grep -q 'Analysis complete' "$work/analyze.out"
init_count=$(grep -c '^INIT ' "$work/persist.log" || true)
read_pids=$(grep '^READ ' "$work/persist.log" | sed -E 's/^READ pid=([0-9]+).*/\1/' | sort -u | wc -l | tr -d ' ')
printf 'INIT records=%s distinct READ pids=%s (expect 1/1)\n' \
  "$init_count" "$read_pids"
test "$init_count" = "1"
test "$read_pids" = "1"

echo "== 3. -F together with -Q is rejected explicitly =="
if "$work/afl-tmin" -F -Q -i "$work/seed" -o "$work/should-not-exist" \
     -m none -t 1000 -- "$work/target" > "$work/cq.out" 2>&1; then
  echo "ERROR: afl-tmin accepted -F -Q" >&2
  exit 1
fi
grep -q 'mutually exclusive' "$work/cq.out"
test ! -e "$work/should-not-exist"
echo "OK: -F/-Q rejected; no output written"

echo
echo "Example completed successfully. Artifacts were in $work (removed)."
