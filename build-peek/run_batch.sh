#!/bin/bash
# Build and run a curated set of tests against the modified standalone lib.
REPO=/Users/lzy/pro/UserFB/workspace/C01128/attempts/20261209T232949620116Z/repo
RUN="$REPO/build-peek/testrun"
MK="$REPO/build-peek/mktest.sh"
cd "$RUN" || exit 2

TESTS="
test_frame test_frame_cbytes_overflow test_frame_chunk_header
test_frame_copy_bad_chunk test_frame_decompress_chunk_cbytes
test_frame_get_offsets test_frame_lazychunk_io
test_frame_lazychunk_malformed_cbytes test_frame_malformed_offsets
test_frame_malformed_trailer_len test_frame_metalayer_overflow
test_frame_offset test_frame_self_chunk test_frame_shared_reader
test_frame_symlink test_frame_trailer_neg_nvlmeta test_frame_writer_handle
test_frame_close_error test_frame_lock
test_sframe test_sframe_lazychunk test_sframe_get_sparse test_sframe_special_eviction
test_stale_sframe
test_schunk test_schunk_buffer test_schunk_frame test_schunk_header
test_schunk_min_header_chunk test_schunk_negative_index test_schunk_slice_chunksize
test_schunk_to_buffer_alloc test_schunk_to_buffer_filters
test_getitem test_getitem_bytes test_getitem_delta test_getitem_overflow
test_getitem_ranges test_getitem_special_value_typesize
test_lazychunk test_lazychunk_memcpyed test_lazychunk_typesize_threads
test_update_chunk test_insert_chunk test_insert_chunk_reopen test_delete_chunk
test_reorder_offsets test_reorder_offsets_negative test_compact_tail_update
test_deferred_updates test_growth_swmr test_udio test_vlblocks
test_vl_block_overflow test_vlmeta_prepostfilter test_mmap test_mmap_arithmetic
test_copy test_copy_errors test_chunk_ownership test_empty_buffer
test_failed_read_mask test_maskout test_maxout test_noinit test_nolock
test_offsets_typesize test_blocksize_typesize test_variable_chunks
test_small_chunks test_compress_roundtrip test_api test_contexts
test_check_arith
"

PASS=0; FAIL=0; BUILDFAIL=0; FAILED_LIST=""
for t in $TESTS; do
  out=$("$MK" "$t" 2>&1)
  if [ ! -x "$RUN/$t" ]; then
    echo "BUILD-FAIL $t"; BUILDFAIL=$((BUILDFAIL+1)); FAILED_LIST="$FAILED_LIST BUILD:$t"; continue
  fi
  if [ "$t" = "test_frame_writer_handle" ]; then
    for mode in cached nocache budget1; do
      ASAN_OPTIONS=detect_leaks=0 ./"$t" "$mode" >"$RUN/run_$t.$mode.log" 2>&1
      ec=$?
      if [ $ec -eq 0 ]; then PASS=$((PASS+1)); else FAIL=$((FAIL+1)); FAILED_LIST="$FAILED_LIST $t($mode,ec=$ec)"; echo "FAIL $t $mode ec=$ec"; tail -5 "$RUN/run_$t.$mode.log"; fi
    done
    continue
  fi
  ASAN_OPTIONS=detect_leaks=0 ./"$t" >"$RUN/run_$t.log" 2>&1
  ec=$?
  if [ $ec -eq 0 ]; then
    PASS=$((PASS+1))
  else
    FAIL=$((FAIL+1)); FAILED_LIST="$FAILED_LIST $t(ec=$ec)"; echo "FAIL $t ec=$ec"; tail -8 "$RUN/run_$t.log"
  fi
done
echo "==================="
echo "PASS=$PASS FAIL=$FAIL BUILDFAIL=$BUILDFAIL"
echo "FAILED:$FAILED_LIST"
