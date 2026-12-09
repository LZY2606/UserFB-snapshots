/*
 * tinflate - tiny inflate
 *
 * Copyright (c) 2003-2019 Joergen Ibsen
 *
 * This software is provided 'as-is', without any express or implied
 * warranty. In no event will the authors be held liable for any damages
 * arising from the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 *
 *   1. The origin of this software must not be misrepresented; you must
 *      not claim that you wrote the original software. If you use this
 *      software in a product, an acknowledgment in the product
 *      documentation would be appreciated but is not required.
 *
 *   2. Altered source versions must be plainly marked as such, and must
 *      not be misrepresented as being the original software.
 *
 *   3. This notice may not be removed or altered from any source
 *      distribution.
 */

#include "tinf.h"

#include <string.h>

#if defined(UINT_MAX) && (UINT_MAX) < 0xFFFFFFFFUL
#  error "tinf requires unsigned int to be at least 32-bit"
#endif

/* -- Internal data structures -- */

/*
 * Short Huffman codes are decoded through a direct lookup table of
 * TINF_FAST_BITS bits.  An entry packs the code length in the top bits
 * and the symbol in the low 9 bits (literal/length symbols go up to 285
 * and distance symbols up to 29).  A zero entry means the code is longer
 * than TINF_FAST_BITS and must be decoded with the tree walk.
 */
#define TINF_FAST_BITS 12
#define TINF_FAST_SIZE (1U << TINF_FAST_BITS)
#define TINF_FAST_SYM_MASK 0x1FFU

	struct tinf_tree {
		unsigned short counts[16]; /* Number of codes with a given length */
		unsigned short symbols[288]; /* Symbols sorted by code */
		unsigned short fast[TINF_FAST_SIZE]; /* (length << 9) | symbol */
		int max_sym;
		int single_code; /* Special one-code-length-1 tree with a fake code */
	};

struct tinf_data {
	const unsigned char *source;
	const unsigned char *source_end;
	unsigned int tag;
	int bitcount;

	unsigned char *dest_start;
	unsigned char *dest;
	unsigned char *dest_end;

	struct tinf_tree ltree; /* Literal/length tree */
	struct tinf_tree dtree; /* Distance tree */
};

/* -- Utility functions -- */

static unsigned int read_le16(const unsigned char *p)
{
	return ((unsigned int) p[0])
	     | ((unsigned int) p[1] << 8);
}

/* Build lookup table for codes of at most TINF_FAST_BITS bits */
static void tinf_build_fast(struct tinf_tree *t)
{
	unsigned int code = 0, idx = 0;
	int len;
	unsigned int j;

	for (j = 0; j < TINF_FAST_SIZE; ++j) {
		t->fast[j] = 0;
	}

	for (len = 1; len <= TINF_FAST_BITS; ++len) {
		unsigned int n;

		for (n = 0; n < t->counts[len]; ++n, ++code, ++idx) {
			unsigned int rev = 0, c = code, k;

			/* Codes are stored most significant bit first */
			for (k = 0; k < (unsigned int) len; ++k) {
				rev = (rev << 1) | (c & 1);
				c >>= 1;
			}

			for (j = rev; j < TINF_FAST_SIZE; j += 1U << len) {
				t->fast[j] = (unsigned short) ((len << 9) | t->symbols[idx]);
			}
		}

		code <<= 1;
	}
}

/* Build fixed Huffman trees */
static void tinf_build_fixed_trees(struct tinf_tree *lt, struct tinf_tree *dt)
{
	int i;

	/* Build fixed literal/length tree */
	for (i = 0; i < 16; ++i) {
		lt->counts[i] = 0;
	}

	lt->counts[7] = 24;
	lt->counts[8] = 152;
	lt->counts[9] = 112;

	for (i = 0; i < 24; ++i) {
		lt->symbols[i] = 256 + i;
	}
	for (i = 0; i < 144; ++i) {
		lt->symbols[24 + i] = i;
	}
	for (i = 0; i < 8; ++i) {
		lt->symbols[24 + 144 + i] = 280 + i;
	}
	for (i = 0; i < 112; ++i) {
		lt->symbols[24 + 144 + 8 + i] = 144 + i;
	}

	lt->max_sym = 285;
	lt->single_code = 0;

	/* Build fixed distance tree */
	for (i = 0; i < 16; ++i) {
		dt->counts[i] = 0;
	}

	dt->counts[5] = 32;

	for (i = 0; i < 32; ++i) {
		dt->symbols[i] = i;
	}

	dt->max_sym = 29;
	dt->single_code = 0;

	tinf_build_fast(lt);
	tinf_build_fast(dt);
}

/* Given an array of code lengths, build a tree */
static int tinf_build_tree(struct tinf_tree *t, const unsigned char *lengths,
                           unsigned int num)
{
	unsigned short offs[16];
	unsigned int i, num_codes, available;

	for (i = 0; i < 16; ++i) {
		t->counts[i] = 0;
		offs[i] = 0;
	}

	t->max_sym = -1;
	t->single_code = 0;

	if (num > 288) {
		return TINF_DATA_ERROR;
	}

	/* Count number of codes for each non-zero length */
	for (i = 0; i < num; ++i) {
		if (lengths[i] > 15) {
			return TINF_DATA_ERROR;
		}

		if (lengths[i]) {
			t->max_sym = (int) i;
			t->counts[lengths[i]]++;
		}
	}

	/* Compute offset table for distribution sort */
	for (available = 1, num_codes = 0, i = 0; i < 16; ++i) {
		unsigned int used = t->counts[i];

		/* Check length contains no more codes than available */
		if (used > available) {
			return TINF_DATA_ERROR;
		}
		available = 2 * (available - used);

		offs[i] = (unsigned short) num_codes;
		num_codes += used;
	}

	/*
	 * Check all codes were used, or for the special case of only one
	 * code that it has length 1.  A tree with no codes at all is allowed
	 * here: it can be an unused distance alphabet in a block that only
	 * contains literals and EOB; such a tree is never decoded.  The code
	 * length tree and the literal/length tree are checked for emptiness
	 * by the caller.
	 */
	if ((num_codes > 1 && available > 0)
	 || (num_codes == 1 && t->counts[1] != 1)) {
		return TINF_DATA_ERROR;
	}

	/* Fill in symbols sorted by code */
	for (i = 0; i < num; ++i) {
		if (lengths[i]) {
			t->symbols[offs[lengths[i]]++] = (unsigned short) i;
		}
	}

	/*
	 * For the special case of only one code (which will be 0) add a
	 * code 1 which results in a symbol that is too large.  Decoding
	 * the extra bit yields this symbol, which callers reject.
	 */
	if (num_codes == 1) {
		t->counts[1] = 2;
		t->symbols[1] = (unsigned short) (t->max_sym + 1);
		t->single_code = 1;
	}

	tinf_build_fast(t);

	return TINF_OK;
}

/* -- Bit reader -- */

/*
 * Refill the bit reservoir until at least `num` bits are available.
 *
 * Unlike the original tinf, reading past the end of the input is not
 * treated as zero bits: a truncated stream is a data error.
 */
static int tinf_refill(struct tinf_data *d, int num)
{
	while (d->bitcount < num) {
		if (d->source == d->source_end) {
			return TINF_DATA_ERROR;
		}

		d->tag |= (unsigned int) *d->source++ << d->bitcount;
		d->bitcount += 8;
	}

	return TINF_OK;
}

/* Get num bits from source stream */
static int tinf_getbits(struct tinf_data *d, int num, unsigned int *value)
{
	unsigned int bits;

	if (num == 0) {
		*value = 0;
		return TINF_OK;
	}

	if (tinf_refill(d, num) != TINF_OK) {
		return TINF_DATA_ERROR;
	}

	bits = d->tag & ((1U << num) - 1U);

	/* Remove bits from tag */
	d->tag >>= num;
	d->bitcount -= num;

	*value = bits;
	return TINF_OK;
}

/* Read a num bit value from stream and add base */
static int tinf_getbits_base(struct tinf_data *d, int num, int base,
                             unsigned int *value)
{
	unsigned int bits;
	int res = tinf_getbits(d, num, &bits);

	if (res != TINF_OK) {
		return res;
	}

	*value = (unsigned int) base + bits;
	return TINF_OK;
}

/*
 * Best-effort refill of the lookup window.  Keeps the fast table index
 * populated with as many bits as the input holds, but never fails when
 * the end of input is reached: a short hit is rejected via the code
 * length check and the strict slow path reports truncation.
 */
static void tinf_peek_refill(struct tinf_data *d)
{
	while (d->bitcount < TINF_FAST_BITS && d->source < d->source_end) {
		d->tag |= (unsigned int) *d->source++ << d->bitcount;
		d->bitcount += 8;
	}
}

/* Given a data stream and a tree, decode a symbol */
static int tinf_decode_symbol(struct tinf_data *d, const struct tinf_tree *t,
                             int *symbol)
{
	int base = 0, offs = 0;
	int len;
	unsigned int entry;

	/* Look up short codes directly */
	tinf_peek_refill(d);

	entry = t->fast[d->tag & (TINF_FAST_SIZE - 1U)];

	if (entry != 0) {
		int codelen = (int) (entry >> 9);

		/* Only consume if the whole code is actually buffered */
		if (codelen <= d->bitcount) {
			d->tag >>= codelen;
			d->bitcount -= codelen;
			*symbol = (int) (entry & TINF_FAST_SYM_MASK);
			return TINF_OK;
		}
	}

	/*
	 * Get more bits while code index is above number of codes.
	 *
	 * Rather than the actual code, we are computing the position of the
	 * code in the sorted order of codes, which is the index of the
	 * corresponding symbol.
	 *
	 * Conceptually, for each code length (level in the tree), there are
	 * counts[len] leaves on the left and internal nodes on the right.
	 * The index we have decoded so far is base + offs, and if that
	 * falls within the leaves we are done. Otherwise we adjust the range
	 * of offs and add one more bit to it.
	 */
	for (len = 1; len <= 15; ++len) {
		unsigned int bit;
		int res = tinf_getbits(d, 1, &bit);

		if (res != TINF_OK) {
			return res;
		}

		offs = 2 * offs + (int) bit;

		if (offs < t->counts[len]) {
			*symbol = t->symbols[base + offs];
			return TINF_OK;
		}

		base += t->counts[len];
		offs -= t->counts[len];
	}

	return TINF_DATA_ERROR;
}

/* Given a data stream, decode dynamic trees from it */
static int tinf_decode_trees(struct tinf_data *d, struct tinf_tree *lt,
                             struct tinf_tree *dt)
{
	unsigned char lengths[288 + 32];

	/* Special ordering of code length codes */
	static const unsigned char clcidx[19] = {
		16, 17, 18, 0,  8, 7,  9, 6, 10, 5,
		11,  4, 12, 3, 13, 2, 14, 1, 15
	};

	unsigned int hlit, hdist, hclen;
	unsigned int i, num, total;
	unsigned int length;
	int sym;
	int res;

	/* Get 5 bits HLIT (257-286) */
	res = tinf_getbits_base(d, 5, 257, &hlit);
	if (res != TINF_OK) {
		return res;
	}

	/* Get 5 bits HDIST (1-32) */
	res = tinf_getbits_base(d, 5, 1, &hdist);
	if (res != TINF_OK) {
		return res;
	}

	/* Get 4 bits HCLEN (4-19) */
	res = tinf_getbits_base(d, 4, 4, &hclen);
	if (res != TINF_OK) {
		return res;
	}

	/*
	 * The RFC limits the range of HLIT to 286, but lists HDIST as range
	 * 1-32, even though distance codes 30 and 31 have no meaning. While
	 * we could allow the full range of HLIT and HDIST to make it possible
	 * to decode the fixed trees with this function, we consider it an
	 * error here.
	 *
	 * See also: https://github.com/madler/zlib/issues/82
	 */
	if (hlit > 286 || hdist > 30 || hclen > 19) {
		return TINF_DATA_ERROR;
	}

	for (i = 0; i < 19; ++i) {
		lengths[i] = 0;
	}

	/* Read code lengths for code length alphabet */
	for (i = 0; i < hclen; ++i) {
		unsigned int clen;

		/* Get 3 bits code length (0-7) */
		res = tinf_getbits(d, 3, &clen);
		if (res != TINF_OK) {
			return res;
		}

		lengths[clcidx[i]] = (unsigned char) clen;
	}

	/* Build code length tree (in literal/length tree to save space) */
	res = tinf_build_tree(lt, lengths, 19);

	if (res != TINF_OK) {
		return res;
	}

	/* Check code length tree is not empty */
	if (lt->max_sym == -1) {
		return TINF_DATA_ERROR;
	}

	total = hlit + hdist;

	/* Decode code lengths for the dynamic trees */
	for (num = 0; num < total; ) {
		res = tinf_decode_symbol(d, lt, &sym);
		if (res != TINF_OK) {
			return res;
		}

		if (sym > lt->max_sym || sym < 0) {
			return TINF_DATA_ERROR;
		}

		switch (sym) {
		case 16:
			/* Copy previous code length 3-6 times (read 2 bits) */
			if (num == 0) {
				return TINF_DATA_ERROR;
			}
			sym = lengths[num - 1];
			res = tinf_getbits_base(d, 2, 3, &length);
			if (res != TINF_OK) {
				return res;
			}
			break;
		case 17:
			/* Repeat code length 0 for 3-10 times (read 3 bits) */
			sym = 0;
			res = tinf_getbits_base(d, 3, 3, &length);
			if (res != TINF_OK) {
				return res;
			}
			break;
		case 18:
			/* Repeat code length 0 for 11-138 times (read 7 bits) */
			sym = 0;
			res = tinf_getbits_base(d, 7, 11, &length);
			if (res != TINF_OK) {
				return res;
			}
			break;
		default:
			/* Values 0-15 represent the actual code lengths */
			length = 1;
			break;
		}

		if (length > total - num) {
			return TINF_DATA_ERROR;
		}

		while (length--) {
			lengths[num++] = (unsigned char) sym;
		}
	}

	/* Check EOB symbol is present */
	if (lengths[256] == 0) {
		return TINF_DATA_ERROR;
	}

	/* Build dynamic trees */
	res = tinf_build_tree(lt, lengths, hlit);

	if (res != TINF_OK) {
		return res;
	}

	res = tinf_build_tree(dt, lengths + hlit, hdist);

	if (res != TINF_OK) {
		return res;
	}

	return TINF_OK;
}

/* -- Block inflate functions -- */

/*
 * Copy a DEFLATE match.
 *
 * The source is `offset` bytes behind the destination and the ranges may
 * overlap, so the copy must reproduce the byte-wise recurrence
 * `dst[i] = dst[i - offset]`.  The offset-1 case is a run of a single
 * byte and uses memset.
 */
static void tinf_copy_match(unsigned char *dst, int offset, int length)
{
	if (offset == 1) {
		memset(dst, dst[-1], (size_t) length);
		return;
	}

	{
		int i;

		for (i = 0; i < length; ++i) {
			dst[i] = dst[i - offset];
		}
	}
}

/* Given a stream and two trees, inflate a block of data */
static int tinf_inflate_block_data(struct tinf_data *d, struct tinf_tree *lt,
                                   struct tinf_tree *dt)
{
	/* Extra bits and base tables for length codes */
	static const unsigned char length_bits[30] = {
		 0, 0, 0, 0, 0, 0, 0, 0, 1, 1,
		 1, 1, 2, 2, 2, 2, 3, 3, 3, 3,
		 4, 4, 4, 4, 5, 5, 5, 5, 0, 0
	};

	static const unsigned short length_base[30] = {
			  3,  4,  5,   6,   7,   8,   9,  10,  11,  13,
			 15, 17, 19,  23,  27,  31,  35,  43,  51,  59,
			 67, 83, 99, 115, 131, 163, 195, 227, 258,   0
	};

	/* Extra bits and base tables for distance codes */
	static const unsigned char dist_bits[30] = {
		 0, 0,  0,  0, 1,  1, 2,  2, 3,  3,
		 4, 4,  5,  5, 6,  6, 7,  7, 8,  8,
		 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
	};

	static const unsigned short dist_base[30] = {
			   1,    2,    3,    4,    5,    7,    9,    13,    17,    25,
			  33,   49,   65,   97,  129,  193,  257,   385,   513,   769,
			1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
	};

	for (;;) {
		int sym;
		int res = tinf_decode_symbol(d, lt, &sym);

		if (res != TINF_OK) {
			return res;
		}

		/* In the one-code special tree, the extra synthetic code is invalid */
		if (lt->single_code && sym != lt->max_sym) {
			return TINF_DATA_ERROR;
		}

		if (sym < 256) {
			if (d->dest == d->dest_end) {
				return TINF_BUF_ERROR;
			}
			*d->dest++ = (unsigned char) sym;
		}
		else {
			unsigned int length, offs;
			int length_idx, dist_sym;

			/* Check for end of block */
			if (sym == 256) {
				return TINF_OK;
			}

			/* Symbols 286 and 287 are reserved and invalid */
			if (sym > 285) {
				return TINF_DATA_ERROR;
			}

			length_idx = sym - 257;

			/* Possibly get more bits from length code */
			res = tinf_getbits_base(d, length_bits[length_idx],
			                       length_base[length_idx], &length);
			if (res != TINF_OK) {
				return res;
			}

			res = tinf_decode_symbol(d, dt, &dist_sym);
			if (res != TINF_OK) {
				return res;
			}

			/* In the one-code special distance tree, the synthetic code is invalid */
			if (dt->single_code && dist_sym != dt->max_sym) {
				return TINF_DATA_ERROR;
			}

			/* Distance codes 30 and 31 are reserved and invalid */
			if (dist_sym > 29) {
				return TINF_DATA_ERROR;
			}

			/* Possibly get more bits from distance code */
			res = tinf_getbits_base(d, dist_bits[dist_sym],
			                       dist_base[dist_sym], &offs);
			if (res != TINF_OK) {
				return res;
			}

			if (offs == 0 || offs > (unsigned int) (d->dest - d->dest_start)) {
				return TINF_DATA_ERROR;
			}

			if ((size_t) (d->dest_end - d->dest) < length) {
				return TINF_BUF_ERROR;
			}

			/* Copy match */
			tinf_copy_match(d->dest, (int) offs, (int) length);

			d->dest += length;
		}
	}
}

/* Inflate an uncompressed block of data */
static int tinf_inflate_uncompressed_block(struct tinf_data *d)
{
	unsigned int length, invlength;
	const unsigned char *aligned;
	int pad;

	/*
	 * The 3-bit block header may end in the middle of a byte, and the
	 * fast decoder may already have buffered (read ahead) whole bytes in
	 * d->tag.  Align the bit position to the next byte boundary and
	 * rewind the source pointer to that aligned byte.
	 */
	pad = d->bitcount & 7;
	if (pad != 0) {
		d->tag >>= pad;
		d->bitcount -= pad;
	}

	aligned = d->source - (d->bitcount >> 3);

	d->tag = 0;
	d->bitcount = 0;
	d->source = aligned;

	if ((size_t) (d->source_end - d->source) < 4) {
		return TINF_DATA_ERROR;
	}

	/* Get length */
	length = read_le16(d->source);

	/* Get one's complement of length */
	invlength = read_le16(d->source + 2);

	/* Check length */
	if (length != (~invlength & 0x0000FFFFU)) {
		return TINF_DATA_ERROR;
	}

	d->source += 4;

	if ((size_t) (d->source_end - d->source) < length) {
		return TINF_DATA_ERROR;
	}

	if ((size_t) (d->dest_end - d->dest) < length) {
		return TINF_BUF_ERROR;
	}

	/* Copy block */
	memcpy(d->dest, d->source, length);
	d->dest += length;
	d->source += length;

	return TINF_OK;
}

/* Inflate a block of data compressed with fixed Huffman trees */
static int tinf_inflate_fixed_block(struct tinf_data *d)
{
	/* Build fixed Huffman trees */
	tinf_build_fixed_trees(&d->ltree, &d->dtree);

	/* Decode block using fixed trees */
	return tinf_inflate_block_data(d, &d->ltree, &d->dtree);
}

/* Inflate a block of data compressed with dynamic Huffman trees */
static int tinf_inflate_dynamic_block(struct tinf_data *d)
{
	/* Decode trees from stream */
	int res = tinf_decode_trees(d, &d->ltree, &d->dtree);

	if (res != TINF_OK) {
		return res;
	}

	/* Decode block using decoded trees */
	return tinf_inflate_block_data(d, &d->ltree, &d->dtree);
}

/* -- Public functions -- */

/* Initialize global (static) data */
void tinf_init(void)
{
	return;
}

/* Inflate stream from source to dest */
int tinf_uncompress(void *dest, unsigned int *destLen,
                    const void *source, unsigned int sourceLen)
{
	struct tinf_data d;
	int bfinal;

	if (dest == NULL || destLen == NULL || source == NULL) {
		return TINF_DATA_ERROR;
	}

	/* Initialise data */
	d.source = (const unsigned char *) source;
	d.source_end = d.source + sourceLen;
	d.tag = 0;
	d.bitcount = 0;

	d.dest = (unsigned char *) dest;
	d.dest_start = d.dest;
	d.dest_end = d.dest + *destLen;

	do {
		unsigned int bfinal_bits, btype;
		int res;

		/* Read final block flag */
		res = tinf_getbits(&d, 1, &bfinal_bits);
		if (res != TINF_OK) {
			return res;
		}
		bfinal = (int) bfinal_bits;

		/* Read block type (2 bits) */
		res = tinf_getbits(&d, 2, &btype);
		if (res != TINF_OK) {
			return res;
		}

		/* Decompress block */
		switch (btype) {
		case 0:
			/* Decompress uncompressed block */
			res = tinf_inflate_uncompressed_block(&d);
			break;
		case 1:
			/* Decompress block with fixed Huffman trees */
			res = tinf_inflate_fixed_block(&d);
			break;
		case 2:
			/* Decompress block with dynamic Huffman trees */
			res = tinf_inflate_dynamic_block(&d);
			break;
		default:
			/* btype == 3 is reserved */
			res = TINF_DATA_ERROR;
			break;
		}

		if (res != TINF_OK) {
			return res;
		}
	} while (!bfinal);

	*destLen = (unsigned int) (d.dest - d.dest_start);

	return TINF_OK;
}

/* clang -g -O1 -fsanitize=fuzzer,address -DTINF_FUZZING tinflate.c */
#if defined(TINF_FUZZING)
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

unsigned char depacked[64 * 1024];

extern int
LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	unsigned int destLen = sizeof(depacked);
	tinf_uncompress(depacked, &destLen, data, (unsigned int) size);
	return 0;
}
#endif
