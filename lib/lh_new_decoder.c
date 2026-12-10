/*

Copyright (c) 2011, 2012, Simon Howard

Permission to use, copy, modify, and/or distribute this software
for any purpose with or without fee is hereby granted, provided
that the above copyright notice and this permission notice appear
in all copies.

THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL
WARRANTIES WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE
AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR
CONSEQUENTIAL DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM
LOSS OF USE, DATA OR PROFITS, WHETHER IN AN ACTION OF CONTRACT,
NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN
CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.

 */

// Decoder for "new-style" LHA algorithms, used with LHA v2 and onwards
// (-lh4-, -lh5-, -lh6-, -lh7-).
//
// This file is designed to be a template. It is #included by other
// files to generate an optimized decoder.
//
// The hot decode loop uses a small multi-bit lookup table built by
// walking the same binary tree used by read_from_tree(); the lookup is
// therefore always consistent with the generic tree walker (including
// for the unusual table encodings found in old archives), and codes
// longer than the lookup width simply fall back to the tree walk.
// Multiple commands are decoded per read() call and written directly
// into the output buffer, which removes one decoder invocation and one
// byte-at-a-time buffer copy per command.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

#include "lha_decoder.h"

#include "bit_stream_reader.c"

// Include tree decoder.

typedef uint16_t TreeElement;
#include "tree_decode.c"

// Threshold for copying. The first copy code starts from here.

#define COPY_THRESHOLD       3 /* bytes */

// Ring buffer containing history has a size that is a power of two.
// The number of bits is specified.

#define RING_BUFFER_SIZE     (1 << HISTORY_BITS)
#define RING_BUFFER_MASK      (RING_BUFFER_SIZE - 1)

// Required size of the output buffer.  At most, a single call to read()
// might result in a copy of the entire ring buffer.

#define OUTPUT_BUFFER_SIZE   RING_BUFFER_SIZE

// Number of possible codes in the "temporary table" used to encode the
// codes table. This is a function of the number of bits used to encode
// the field that contains the number of temp codes.

#define TEMP_CODE_BITS       5
#define MAX_TEMP_CODES       ((1 << TEMP_CODE_BITS) - 1)

// Similarly, the maximum # of offset codes is a function of the number
// of offset bits.

#define MAX_OFFSET_CODES     ((1 << OFFSET_BITS) - 1)

// Width of the first-level Huffman lookup table.  Codes of this length
// or shorter are decoded in a single table lookup; longer codes fall
// back to the generic tree walker.  Overridable for benchmarking.

#ifndef FAST_TREE_BITS
#define FAST_TREE_BITS       12
#endif
#define FAST_TREE_SIZE       (1u << FAST_TREE_BITS)

// Packed lookup entry: low 9 bits hold the decoded symbol (code values
// are at most 511), bits 9..15 hold the code length.  A length of
// FAST_LEN_MISS means the code is longer than FAST_TREE_BITS and
// read_from_tree() must be used.

#define FAST_SYMBOL_MASK     0x1ffu
#define FAST_LEN_SHIFT       9
#define FAST_LEN_MISS        0x7fu

// Flattened lookup table for one of the Huffman trees.

typedef struct {

	// Underlying tree, used for the slow-path fallback.

	TreeElement *tree;

	// Packed (length, symbol) entries indexed by the next
	// FAST_TREE_BITS bits.

	uint16_t entry[FAST_TREE_SIZE];

} FastTree;

typedef struct {
	// Input bit stream.

	BitStreamReader bit_stream_reader;

	// Ring buffer of past data.  Used for position-based copies.

	uint8_t ringbuf[RING_BUFFER_SIZE];
	unsigned int ringbuf_pos;

	// Number of commands remaining before we start a new block.

	unsigned int block_remaining;

	// Set once the bit stream has failed; subsequent reads return
	// zero immediately so the caller stops decoding.

	unsigned int decode_failed;

	// This table is used to encode the temp-tree, which
	// is itself used to encode the code tree.

	TreeElement temp_tree[MAX_TEMP_CODES * 2];

	// Table used for the code tree.

	TreeElement code_tree[NUM_CODES * 2];

	// Table used to encode the offset tree, used to read offsets
	// into the history buffer.

	TreeElement offset_tree[MAX_OFFSET_CODES * 2];

	// Fast lookup tables derived from the trees above.

	FastTree code_fast;
	FastTree offset_fast;
} LHANewDecoder;

// Initialize the history ring buffer.

static void init_ring_buffer(LHANewDecoder *decoder)
{
	memset(decoder->ringbuf, ' ', RING_BUFFER_SIZE);
	decoder->ringbuf_pos = 0;
}

static int lha_lh_new_init(void *data, LHADecoderCallback callback,
                           void *callback_data)
{
	LHANewDecoder *decoder = data;

	// Initialize input stream reader.

	bit_stream_reader_init(&decoder->bit_stream_reader,
	                       callback, callback_data);

	// Initialize data structures.

	init_ring_buffer(decoder);

	// First read starts the first block.

	decoder->block_remaining = 0;
	decoder->decode_failed = 0;

	// Initialize tree tables to a known state.

	init_tree(decoder->code_tree, NUM_CODES * 2);
	init_tree(decoder->offset_tree, MAX_OFFSET_CODES * 2);
	init_tree(decoder->temp_tree, MAX_TEMP_CODES * 2);

	return 1;
}

// Build a FAST_TREE_BITS-wide lookup table by walking the exact tree
// used by read_from_tree().  Every prefix therefore decodes to the same
// symbol and consumes the same number of bits as the tree walk would.

static void fast_tree_build(FastTree *fast, TreeElement *tree)
{
	unsigned int prefix;

	fast->tree = tree;

	for (prefix = 0; prefix < FAST_TREE_SIZE; ++prefix) {
		TreeElement code = tree[0];
		unsigned int depth = 0;

		while ((code & TREE_NODE_LEAF) == 0
		       && depth < FAST_TREE_BITS) {
			unsigned int bit =
			    (prefix >> (FAST_TREE_BITS - 1 - depth)) & 1u;

			code = tree[code + bit];
			++depth;
		}

		if (code & TREE_NODE_LEAF) {
			unsigned int symbol = code & ~TREE_NODE_LEAF;

			fast->entry[prefix] =
			    (uint16_t) (symbol
			              | (depth << FAST_LEN_SHIFT));
		} else {
			fast->entry[prefix] =
			    (uint16_t) (FAST_LEN_MISS << FAST_LEN_SHIFT);
		}
	}
}

// Decode one symbol using the fast table when possible, falling back to
// the generic tree walker for long codes or when fewer than
// FAST_TREE_BITS bits are currently buffered (the tail of a stream).

static int fast_tree_decode(FastTree *fast, BitStreamReader *reader)
{
	unsigned int prefix;
	uint16_t entry;
	unsigned int length;

	(void) bit_stream_reader_ensure(reader, FAST_TREE_BITS);

	if (reader->bits >= FAST_TREE_BITS) {
		prefix = (unsigned int)
		    (reader->bit_buffer >> (64 - FAST_TREE_BITS));
		entry = fast->entry[prefix];
		length = entry >> FAST_LEN_SHIFT;

		if (length != FAST_LEN_MISS) {
			if (length != 0) {
				reader->bit_buffer <<= length;
				reader->bits -= length;
			}

			return (int) (entry & FAST_SYMBOL_MASK);
		}
	}

	return read_from_tree(reader, fast->tree);
}

// Read a length value - this is normally a value in the 0-7 range, but
// sometimes can be longer.

static int read_length_value(LHANewDecoder *decoder)
{
	int i, len;

	len = read_bits(&decoder->bit_stream_reader, 3);

	if (len < 0) {
		return -1;
	}

	if (len == 7) {
		// Read more bits to extend the length until we reach a '0'.

		for (;;) {
			i = read_bit(&decoder->bit_stream_reader);

			if (i < 0) {
				return -1;
			} else if (i == 0) {
				break;
			}

			++len;
		}
	}

	return len;
}

// Read the values from the input stream that define the temporary table
// used to encode the code table.

static int read_temp_table(LHANewDecoder *decoder)
{
	int i, j, n, len, code;
	uint8_t code_lengths[MAX_TEMP_CODES];

	// How many codes?

	n = read_bits(&decoder->bit_stream_reader, TEMP_CODE_BITS);

	if (n < 0) {
		return 0;
	}

	// n=0 is a special case, meaning only a single code that
	// is of zero length.

	if (n == 0) {
		code = read_bits(&decoder->bit_stream_reader, 5);

		if (code < 0) {
			return 0;
		}

		set_tree_single(decoder->temp_tree, code);
		return 1;
	}

	// The count field is only TEMP_CODE_BITS wide, so n can never
	// exceed MAX_TEMP_CODES; clamp defensively.

	if (n > MAX_TEMP_CODES) {
		n = MAX_TEMP_CODES;
	}

	// Read the length of each code.

	for (i = 0; i < n; ++i) {
		len = read_length_value(decoder);

		if (len < 0) {
			return 0;
		}

		code_lengths[i] = (uint8_t) len;

		// After the first three lengths, there is a 2-bit
		// field to allow skipping over up to a further three
		// lengths. Not sure of the reason for this ...

		if (i == 2) {
			len = read_bits(&decoder->bit_stream_reader, 2);

			if (len < 0) {
				return 0;
			}

			for (j = 0; j < len; ++j) {
				++i;
				code_lengths[i] = 0;
			}
		}
	}

	build_tree(decoder->temp_tree, MAX_TEMP_CODES * 2, code_lengths, n);

	return 1;
}

// Code table codes can indicate that a sequence of codes should be
// skipped over. The number to skip is Huffman-encoded. Given a skip
// range (0-2), this reads the number of codes to skip over.

static int read_skip_count(LHANewDecoder *decoder, int skiprange)
{
	int result;

	// skiprange=0 => 1 code.

	if (skiprange == 0) {
		result = 1;
	}

	// skiprange=1 => 3-18 codes.

	else if (skiprange == 1) {
		result = read_bits(&decoder->bit_stream_reader, 4);

		if (result < 0) {
			return -1;
		}

		result += 3;
	}

	// skiprange=2 => 20+ codes.

	else {
		result = read_bits(&decoder->bit_stream_reader, 9);

		if (result < 0) {
			return -1;
		}

		result += 20;
	}

	return result;
}

static int read_code_table(LHANewDecoder *decoder)
{
	int i, j, n, skip_count, code;
	uint8_t code_lengths[NUM_CODES];

	// How many codes?

	n = read_bits(&decoder->bit_stream_reader, 9);

	if (n < 0) {
		return 0;
	}

	// n=0 implies a single code of zero length; all inputs
	// decode to the same code.

	if (n == 0) {
		code = read_bits(&decoder->bit_stream_reader, 9);

		if (code < 0) {
			return 0;
		}

		set_tree_single(decoder->code_tree, code);

		return 1;
	}

	// The table only has NUM_CODES entries; reject any count
	// beyond that rather than overflowing code_lengths[].

	if (n > NUM_CODES) {
		n = NUM_CODES;
	}

	// Read the length of each code.
	// The lengths are encoded using the temp-table previously read.

	i = 0;

	while (i < n) {
		code = read_from_tree(&decoder->bit_stream_reader,
		                      decoder->temp_tree);

		if (code < 0) {
			return 0;
		}

		// The code that was read can have different meanings.
		// If in the range 0-2, it indicates that a number of
		// codes are unused and should be skipped over.
		// Values greater than two represent a frequency count.

		if (code <= 2) {
			skip_count = read_skip_count(decoder, code);

			if (skip_count < 0) {
				return 0;
			}

			for (j = 0; j < skip_count && i < n; ++j) {
				code_lengths[i] = 0;
				++i;
			}
		} else {
			code_lengths[i] = (uint8_t) (code - 2);
			++i;
		}
	}

	build_tree(decoder->code_tree, NUM_CODES * 2, code_lengths, n);

	return 1;
}

static int read_offset_table(LHANewDecoder *decoder)
{
	int i, n, len, code;
	uint8_t code_lengths[MAX_OFFSET_CODES];

	// How many codes?

	n = read_bits(&decoder->bit_stream_reader, OFFSET_BITS);

	if (n < 0) {
		return 0;
	}

	// n=0 is a special case, meaning only a single code that
	// is of zero length.

	if (n == 0) {
		code = read_bits(&decoder->bit_stream_reader, OFFSET_BITS);

		if (code < 0) {
			return 0;
		}

		set_tree_single(decoder->offset_tree, code);
		return 1;
	}

	// Enforce a hard limit on the number of codes.

	if (n > MAX_OFFSET_CODES) {
		n = MAX_OFFSET_CODES;
	}

	// Read the length of each code.

	for (i = 0; i < n; ++i) {
		len = read_length_value(decoder);

		if (len < 0) {
			return 0;
		}

		code_lengths[i] = (uint8_t) len;
	}

	build_tree(decoder->offset_tree, MAX_OFFSET_CODES * 2, code_lengths, n);

	return 1;
}

// Start reading a new block from the input stream.

static int start_new_block(LHANewDecoder *decoder)
{
	int len;

	// Read length of new block (in commands).

	len = read_bits(&decoder->bit_stream_reader, 16);

	if (len < 0) {
		return 0;
	}

	decoder->block_remaining = (size_t) len;

	// Read the temporary decode table, used to encode the codes table.

	if (!read_temp_table(decoder)) {
		return 0;
	}

	// Read the code table; this is encoded *using* the temp table.

	if (!read_code_table(decoder)) {
		return 0;
	}

	// Read the offset table.

	if (!read_offset_table(decoder)) {
		return 0;
	}

	// Derive the fast lookup tables from the trees that will be
	// used for the command stream.

	fast_tree_build(&decoder->code_fast, decoder->code_tree);
	fast_tree_build(&decoder->offset_fast, decoder->offset_tree);

	return 1;
}

#ifdef LHARK
static int lhark_read_offset_code(LHANewDecoder *decoder, int code)
{
	unsigned int num_low_bits;
	int low_bits;

	if (code < 4) {
		return code;
	}

	num_low_bits = (code - 2) / 2;
	low_bits = read_bits(&decoder->bit_stream_reader, num_low_bits);
	if (low_bits < 0) {
		return -1;
	}
	return (int) (((unsigned int) (2 + (code % 2)) << num_low_bits)
	              + (unsigned int) low_bits);
}
#endif

// Read an offset distance from the input stream.
// Returns the offset, or -1 if an error occurred.

static int read_offset_code(LHANewDecoder *decoder)
{
	int bits;

	bits = fast_tree_decode(&decoder->offset_fast,
	                         &decoder->bit_stream_reader);

	if (bits < 0) {
		return -1;
	}

	// The code read indicates the length of the offset in bits.
	//
	// The returned value looks like this:
	//   bits = 0  ->         0
	//   bits = 1  ->         1
	//   bits = 2  ->        1x
	//   bits = 3  ->       1xx
	//   bits = 4  ->      1xxx
	//             etc.

	if (bits == 0) {
		return 0;
	} else if (bits == 1) {
		return 1;
#ifdef LHARK
	} else {
		return lhark_read_offset_code(decoder, bits);
#else
	} else {
		int result;
		result = read_bits(&decoder->bit_stream_reader, bits - 1);

		if (result < 0) {
			return -1;
		}

		return result + (1 << (bits - 1));
#endif
	}
}

#ifdef LHARK
static int lhark_decode_copy_count(LHANewDecoder *decoder, int code)
{
	if (code < 264) {
		return code - 256 + COPY_THRESHOLD;
	} else if (code < 288) {
		int low_bits, num_low_bits;
		num_low_bits = (code - 260) / 4;
		low_bits = read_bits(&decoder->bit_stream_reader,
				     num_low_bits);
		if (low_bits < 0) {
			return -1;
		}
		return ((4 + (code % 4)) << num_low_bits) + low_bits + 3;
	} else {
		return 514;
	}
}
#endif

// Maximum number of output bytes that a single command can produce.
// Ordinary copy codes encode at most NUM_CODES-1 -> NUM_CODES - 254
// bytes (256 for the standard 510-code tables; the n=0 single-code
// path can yield 511 -> 258); the LHARK variant can produce up to 514.

#define MAX_COMMAND_OUTPUT   514

// Append a history copy of @count bytes (at encoded @offset) to the
// output buffer at *result and to the ring buffer.  The semantics are
// identical to the original byte-at-a-time copy, including forward
// propagation for overlapping copies (where the copy distance is
// shorter than the length).  The common non-overlapping and repeated-
// byte cases are served with memcpy/memset.

static void copy_history(LHANewDecoder *decoder, uint8_t *buf,
                        size_t *result, unsigned int count, int offset)
{
	uint8_t *ring = decoder->ringbuf;
	unsigned int pos = decoder->ringbuf_pos;
	unsigned int dist = ((unsigned int) offset + 1) & RING_BUFFER_MASK;
	unsigned int i;

	if (dist == 1) {
		// Distance one: every byte is a repeat of the byte most
		// recently written to the ring (the zero-run case).

		uint8_t b = ring[(pos - 1) & RING_BUFFER_MASK];
		unsigned int first = RING_BUFFER_SIZE - pos;

		memset(buf + *result, b, count);

		if (count <= first) {
			memset(ring + pos, b, count);
		} else {
			memset(ring + pos, b, first);
			memset(ring, b, count - first);
		}

		decoder->ringbuf_pos = (pos + count) & RING_BUFFER_MASK;
		*result += count;
		return;
	}

	if (dist == 0 || dist >= count) {
		// The source and destination ring intervals are disjoint
		// (dist == 0 means they share the same phase).  Materialize
		// the cyclic source sequence into the output buffer first,
		// then write it into the ring at the new write position.

		unsigned int src = (pos - dist) & RING_BUFFER_MASK;
		unsigned int src_first = RING_BUFFER_SIZE - src;
		unsigned int dst_first = RING_BUFFER_SIZE - pos;

		if (count <= src_first) {
			memcpy(buf + *result, ring + src, count);
		} else {
			memcpy(buf + *result, ring + src, src_first);
			memcpy(buf + *result + src_first, ring,
			       count - src_first);
		}

		if (count <= dst_first) {
			memcpy(ring + pos, buf + *result, count);
		} else {
			memcpy(ring + pos, buf + *result, dst_first);
			memcpy(ring, buf + *result + dst_first,
			       count - dst_first);
		}

		decoder->ringbuf_pos = (pos + count) & RING_BUFFER_MASK;
		*result += count;
		return;
	}

	// Overlapping copy with a small repeat distance: preserve the
	// byte-by-byte forward propagation semantics.  The source base is
	// fixed at the start of the copy; the destination cursor advances
	// independently so that a source slot which was already written
	// by this copy is read back (repeat propagation).

	unsigned int src_base = (pos - dist) & RING_BUFFER_MASK;
	unsigned int dst_pos = pos;

	for (i = 0; i < count; ++i) {
		uint8_t b = ring[(src_base + i) & RING_BUFFER_MASK];

		buf[*result] = b;
		++*result;

		ring[dst_pos] = b;
		dst_pos = (dst_pos + 1) & RING_BUFFER_MASK;
	}

	decoder->ringbuf_pos = dst_pos;
}

// Decode as many commands as fit into buf (which has at least
// OUTPUT_BUFFER_SIZE bytes).  Returns the number of bytes written.
// A return value of zero with decode_failed set indicates that the
// stream could not be decoded.

static size_t lha_lh_new_read(void *data, uint8_t *buf)
{
	LHANewDecoder *decoder = data;
	size_t result = 0;

	if (decoder->decode_failed) {
		return 0;
	}

	while (result + MAX_COMMAND_OUTPUT <= OUTPUT_BUFFER_SIZE) {
		int code, copy_count, offset;

		// Start of a new block?

		while (decoder->block_remaining == 0) {
			if (!start_new_block(decoder)) {
				decoder->decode_failed = 1;
				return result;
			}
		}

		--decoder->block_remaining;

		// Read next command from input stream.

		code = fast_tree_decode(&decoder->code_fast,
		                        &decoder->bit_stream_reader);

		if (code < 0) {
			decoder->decode_failed = 1;
			break;
		}

		// The code may be either a literal byte value or a copy
		// command.

		if (code < 256) {
			uint8_t b = (uint8_t) code;

			buf[result++] = b;
			decoder->ringbuf[decoder->ringbuf_pos] = b;
			decoder->ringbuf_pos
			    = (decoder->ringbuf_pos + 1) & RING_BUFFER_MASK;
			continue;
		}

#ifdef LHARK
		copy_count = lhark_decode_copy_count(decoder, code);
		if (copy_count < 0) {
			decoder->decode_failed = 1;
			break;
		}
#else
		copy_count = code - 256 + COPY_THRESHOLD;
#endif

		// Defensive bound: every command reachable through a
		// valid table is within MAX_COMMAND_OUTPUT; anything
		// larger means the table/stream is corrupt.

		if (copy_count < COPY_THRESHOLD
		 || copy_count > MAX_COMMAND_OUTPUT) {
			decoder->decode_failed = 1;
			break;
		}

		offset = read_offset_code(decoder);

		if (offset < 0) {
			// The old single-command decoder swallowed an
			// offset read failure and returned zero for the
			// command, which the outer layer treats as end of
			// stream.  Stop the batch and report failure on
			// the next refill.

			decoder->decode_failed = 1;
			break;
		}

		// Copy from the history ring (with exact overlap
		// semantics handled by copy_history()).

		copy_history(decoder, buf, &result,
		             (unsigned int) copy_count, offset);
	}

	return result;
}

const LHADecoderType DECODER_NAME = {
	lha_lh_new_init,
	NULL,
	lha_lh_new_read,
	sizeof(LHANewDecoder),
	OUTPUT_BUFFER_SIZE,
	RING_BUFFER_SIZE / 2
};

// This is a hack for -lh4-:

#ifdef DECODER2_NAME
const LHADecoderType DECODER2_NAME = {
	lha_lh_new_init,
	NULL,
	lha_lh_new_read,
	sizeof(LHANewDecoder),
	OUTPUT_BUFFER_SIZE,
	RING_BUFFER_SIZE / 4
};
#endif
