/* Copyright 2015 Google Inc. All Rights Reserved.

   Distributed under MIT license.
   See file LICENSE for detail or copy at https://opensource.org/licenses/MIT
*/

#include "state.h"

#include "common/dictionary.h"
#include "common/platform.h"
#include "dec_static_init.h"
#include "huffman.h"

#if defined(__cplusplus) || defined(c_plusplus)
extern "C" {
#endif

/* Huffman tree storage above this many slots (a "bulk" metablock) is
   allocated exactly; small ones (flush-per-event streams) get a little slack
   so consecutive metablocks can reuse the storage. */
#define kBulkTableLimit 16384u

#ifdef BROTLI_REPORTING
/* When BROTLI_REPORTING is defined extra reporting module have to be linked. */
void BrotliDecoderOnStart(const BrotliDecoderState* s);
void BrotliDecoderOnFinish(const BrotliDecoderState* s);
#define BROTLI_DECODER_ON_START(s) BrotliDecoderOnStart(s);
#define BROTLI_DECODER_ON_FINISH(s) BrotliDecoderOnFinish(s);
#else
#if !defined(BROTLI_DECODER_ON_START)
#define BROTLI_DECODER_ON_START(s) (void)(s);
#endif
#if !defined(BROTLI_DECODER_ON_FINISH)
#define BROTLI_DECODER_ON_FINISH(s) (void)(s);
#endif
#endif

BROTLI_BOOL BrotliDecoderStateInit(BrotliDecoderState* s,
    brotli_alloc_func alloc_func, brotli_free_func free_func, void* opaque) {
  if (!BrotliDecoderEnsureStaticInit()) {
    return BROTLI_FALSE;
  }
  BROTLI_DECODER_ON_START(s);
  if (!alloc_func) {
    s->alloc_func = BrotliDefaultAllocFunc;
    s->free_func = BrotliDefaultFreeFunc;
    s->memory_manager_opaque = 0;
  } else {
    s->alloc_func = alloc_func;
    s->free_func = free_func;
    s->memory_manager_opaque = opaque;
  }

  s->error_code = 0; /* BROTLI_DECODER_NO_ERROR */

  BrotliInitBitReader(&s->br);
  s->state = BROTLI_STATE_UNINITED;
  s->large_window = 0;
  s->substate_metablock_header = BROTLI_STATE_METABLOCK_HEADER_NONE;
  s->substate_uncompressed = BROTLI_STATE_UNCOMPRESSED_NONE;
  s->substate_decode_uint8 = BROTLI_STATE_DECODE_UINT8_NONE;
  s->substate_read_block_length = BROTLI_STATE_READ_BLOCK_LENGTH_NONE;

  s->buffer_length = 0;
  s->loop_counter = 0;
  s->pos = 0;
  s->rb_roundtrips = 0;
  s->partial_pos_out = 0;
  s->used_input = 0;

  s->block_type_trees = NULL;
  s->block_len_trees = NULL;
  s->ringbuffer = NULL;
  s->ringbuffer_size = 0;
  s->new_ringbuffer_size = 0;
  s->ringbuffer_mask = 0;
  s->ringbuffer_capacity = 0;

  s->context_map = NULL;
  s->context_modes = NULL;
  s->dist_context_map = NULL;
  s->context_map_capacity = 0;
  s->dist_context_map_capacity = 0;
  s->context_modes_capacity = 0;
  s->context_map_slice = NULL;
  s->dist_context_map_slice = NULL;

  s->literal_hgroup.codes = NULL;
  s->literal_hgroup.htrees = NULL;
  s->literal_hgroup.num_htrees_capacity = 0;
  s->literal_hgroup.codes_capacity = 0;
  s->insert_copy_hgroup.codes = NULL;
  s->insert_copy_hgroup.htrees = NULL;
  s->insert_copy_hgroup.num_htrees_capacity = 0;
  s->insert_copy_hgroup.codes_capacity = 0;
  s->distance_hgroup.codes = NULL;
  s->distance_hgroup.htrees = NULL;
  s->distance_hgroup.num_htrees_capacity = 0;
  s->distance_hgroup.codes_capacity = 0;

  s->is_last_metablock = 0;
  s->is_uncompressed = 0;
  s->is_metadata = 0;
  s->should_wrap_ringbuffer = 0;
  s->canny_ringbuffer_allocation = 1;

  s->window_bits = 0;
  s->max_distance = 0;
  s->dist_rb[0] = 16;
  s->dist_rb[1] = 15;
  s->dist_rb[2] = 11;
  s->dist_rb[3] = 4;
  s->dist_rb_idx = 0;
  s->block_type_trees = NULL;
  s->block_len_trees = NULL;

  s->mtf_upper_bound = 63;

  s->compound_dictionary = NULL;
  s->dictionary =
      BrotliSharedDictionaryCreateInstance(alloc_func, free_func, opaque);
  if (!s->dictionary) return BROTLI_FALSE;

  s->metadata_start_func = NULL;
  s->metadata_chunk_func = NULL;
  s->metadata_callback_opaque = 0;

  return BROTLI_TRUE;
}

void BrotliDecoderStateMetablockBegin(BrotliDecoderState* s) {
  s->meta_block_remaining_len = 0;
  s->block_length[0] = BROTLI_BLOCK_SIZE_CAP;
  s->block_length[1] = BROTLI_BLOCK_SIZE_CAP;
  s->block_length[2] = BROTLI_BLOCK_SIZE_CAP;
  s->num_block_types[0] = 1;
  s->num_block_types[1] = 1;
  s->num_block_types[2] = 1;
  s->block_type_rb[0] = 1;
  s->block_type_rb[1] = 0;
  s->block_type_rb[2] = 1;
  s->block_type_rb[3] = 0;
  s->block_type_rb[4] = 1;
  s->block_type_rb[5] = 0;
  /* Note: context buffers and Huffman tree group storage from a previous
     metablock are kept for reuse; only the "live" pointers are reset. */
  s->context_map_slice = NULL;
  s->literal_htree = NULL;
  s->dist_context_map_slice = NULL;
  s->dist_htree_index = 0;
  s->context_lookup = NULL;
}

void BrotliDecoderStateCleanupAfterMetablock(BrotliDecoderState* s) {
  /* Buffers from the finished metablock are deliberately not released: the
     next metablock of a flush-per-event stream asks for buffers of the very
     same (small) size, and only a metablock that needs a bigger capacity
     causes a reallocation. Everything is released by
     BrotliDecoderStateCleanup. */
  s->context_map_slice = NULL;
  s->dist_context_map_slice = NULL;
  s->literal_htree = NULL;
}

void BrotliDecoderStateCleanup(BrotliDecoderState* s) {
  BROTLI_DECODER_FREE(s, s->context_modes);
  BROTLI_DECODER_FREE(s, s->context_map);
  BROTLI_DECODER_FREE(s, s->dist_context_map);
  BROTLI_DECODER_FREE(s, s->literal_hgroup.htrees);
  BROTLI_DECODER_FREE(s, s->insert_copy_hgroup.htrees);
  BROTLI_DECODER_FREE(s, s->distance_hgroup.htrees);

  BROTLI_DECODER_ON_FINISH(s);

  BROTLI_DECODER_FREE(s, s->compound_dictionary);
  BrotliSharedDictionaryDestroyInstance(s->dictionary);
  s->dictionary = NULL;
  BROTLI_DECODER_FREE(s, s->ringbuffer);
  BROTLI_DECODER_FREE(s, s->block_type_trees);
}

BROTLI_BOOL BrotliDecoderHuffmanTreeGroupInit(BrotliDecoderState* s,
    HuffmanTreeGroup* group, brotli_reg_t alphabet_size_max,
    brotli_reg_t alphabet_size_limit, brotli_reg_t ntrees) {
  /* 376 = 256 (1-st level table) + 4 + 7 + 15 + 31 + 63 (2-nd level mix-tables)
     This number is discovered "unlimited" "enough" calculator; it is actually
     a wee bigger than required in several cases (especially for alphabets with
     less than 16 symbols). */
  const size_t max_table_size = alphabet_size_limit + 376;
  HuffmanCode** p;
  /* Tables are rebuilt for every metablock, so a metablock might need more
     trees or longer codes than the previous one. Reuse the existing storage
     only if this metablock's tables are guaranteed to fit. The distance
     alphabet varies slightly from metablock to metablock in flush-per-event
     streams, so small allocations are rounded up a little to avoid an
     allocation per event; large tables (bulk streams) are allocated exactly,
     which keeps peak memory tight. */
  if (group->htrees != NULL && ntrees <= group->num_htrees_capacity &&
      (uint32_t)ntrees * (uint32_t)max_table_size <= group->codes_capacity) {
    group->alphabet_size_max = (uint16_t)alphabet_size_max;
    group->alphabet_size_limit = (uint16_t)alphabet_size_limit;
    group->num_htrees = (uint16_t)ntrees;
    return BROTLI_TRUE;
  }
  BROTLI_DECODER_FREE(s, group->htrees);
  {
    const uint32_t wanted = (uint32_t)(ntrees * max_table_size);
    size_t alloc_tables = wanted;
    size_t alloc_bytes;
    if (wanted <= kBulkTableLimit) {
      /* +25%, rounded to 64 slots (mirrors the ring buffer policy for the
         many-tiny-metablock regime). */
      size_t grown = wanted + (wanted >> 2);
      grown = (grown + 63) & ~(size_t)63;
      if (grown < wanted + 64) grown = wanted + 64;
      if (grown > (size_t)kBulkTableLimit) grown = kBulkTableLimit;
      if (grown > wanted) alloc_tables = grown;
    }
    alloc_bytes = sizeof(size_t) * (size_t)ntrees +
                  sizeof(HuffmanCode) * alloc_tables;
    /* Pointer alignment is, hopefully, wider than sizeof(HuffmanCode). */
    p = (HuffmanCode**)BROTLI_DECODER_ALLOC(s, alloc_bytes);
    group->alphabet_size_max = (uint16_t)alphabet_size_max;
    group->alphabet_size_limit = (uint16_t)alphabet_size_limit;
    group->num_htrees = (uint16_t)ntrees;
    group->num_htrees_capacity = p ? (uint16_t)ntrees : 0;
    group->codes_capacity = p ? (uint32_t)alloc_tables : 0;
    group->htrees = p;
    group->codes = p ? (HuffmanCode*)(&p[ntrees]) : NULL;
  }
  return !!p;
}

#if defined(__cplusplus) || defined(c_plusplus)
}  /* extern "C" */
#endif
