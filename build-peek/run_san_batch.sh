#!/bin/bash
# Run key frame/corruption tests under ASan+UBSan against the final san lib.
REPO=/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo
MK="$REPO/build-peek/mktest.sh"
cd "$REPO/build-peek/testrun" || exit 2
export ASAN_OPTIONS=detect_leaks=0:abort_on_error=0
export UBSAN_OPTIONS=print_stacktrace=1

TESTS="test_frame_malformed_offsets test_frame_lazychunk_io test_frame_malformed_trailer_len \
test_frame_trailer_neg_nvlmeta test_frame_cbytes_overflow test_frame_metalayer_overflow \
test_frame_lazychunk_malformed_cbytes test_frame_chunk_header test_frame_close_error \
test_failed_read_mask test_deferred_updates test_growth_swmr test_chunk_ownership \
test_tmp_cache test_vlmeta_prepostfilter test_checked_arith test_frame_get_offsets \
test_frame_offset test_frame_self_chunk test_stale_sframe"

PASS=0; FAIL=0; BLDFAIL=0; FAILED=""
for t in $TESTS; do
  "$MK" "$t" san >/dev/null 2>&1 || { echo "BUILD-FAIL $t"; BLDFAIL=$((BLDFAIL+1)); FAILED="$FAILED BUILD:$t"; continue; }
  if [ "$t" = "test_frame_writer_handle" ]; then :; fi
  ./san_$t > sanrun_$t.log 2>&1
  ec=$?
  reports=$(grep -c "runtime error\|ERROR: AddressSanitizer\|SUMMARY: UndefinedBehavior" sanrun_$t.log 2>/dev/null)
  if [ $ec -eq 0 ] && [ "$reports" -eq 0 ]; then
    PASS=$((PASS+1)); echo "SAN-PASS $t"
  else
    FAIL=$((FAIL+1)); FAILED="$FAILED $t(ec=$ec,reports=$reports)"
    echo "SAN-FAIL $t ec=$ec reports=$reports"; tail -6 sanrun_$t.log
  fi
done
# writer handle modes separately
"$MK" test_frame_writer_handle san >/dev/null 2>&1
for mode in cached nocache budget1; do
  ./san_test_frame_writer_handle "$mode" > sanrun_writer_$mode.log 2>&1
  ec=$?; reports=$(grep -c "runtime error\|ERROR: AddressSanitizer" sanrun_writer_$mode.log 2>/dev/null)
  if [ $ec -eq 0 ] && [ "$reports" -eq 0 ]; then PASS=$((PASS+1)); echo "SAN-PASS writer-$mode"; else
    FAIL=$((FAIL+1)); FAILED="$FAILED writer-$mode(ec=$ec,r=$reports)"; echo "SAN-FAIL writer-$mode"; tail -8 sanrun_writer_$mode.log; fi
done
echo "==================="
echo "SAN BATCH PASS=$PASS FAIL=$FAIL BUILDFAIL=$BLDFAIL"
echo "FAILED:$FAILED"
