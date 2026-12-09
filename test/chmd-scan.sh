#!/bin/sh
# Build test/chmd_scan with AddressSanitizer + UndefinedBehaviorSanitizer and
# run it over the sample CHM files (or the files given on the command line).
# Each file gets a time limit, as the ingest service would apply.
set -u
cd "$(dirname "$0")/.."
OUT=${TMPDIR:-/tmp}/chmd_scan.$$
CC=${CC:-cc}
$CC -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined \
    -DSIZEOF_OFF_T=8 -DHAVE_FSEEKO=1 -DHAVE_INTTYPES_H=1 -DHAVE_TOWLOWER=1 -w \
    -Imspack -o "$OUT" test/chmd_scan.c mspack/chmd.c mspack/lzxd.c mspack/system.c || exit 1
[ $# -gt 0 ] || set -- test/test_files/chmd/scan/*.chm
status=0
for f in "$@"; do
  ASAN_OPTIONS=detect_leaks=0 perl -e 'alarm shift; exec @ARGV' 5 "$OUT" "$f"
  rc=$?
  if [ $rc -eq 142 ]; then echo "  TIMEOUT after 5s"; status=1
  elif [ $rc -ne 0 ]; then echo "  exited with status $rc"; status=1; fi
done
rm -f "$OUT"
exit $status
