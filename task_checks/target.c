/*
 * task_checks/target.c - work-budget decompression verification target.
 *
 * This file is linked with task_review/driver.c (which provides main() and
 * task_check()) and registers the "normal", "boundary", and "compatibility"
 * case groups through task_cases[]/task_case_count.
 *
 * The tests build small, legal DEFLATE vectors by hand (stored, fixed
 * Huffman, dynamic Huffman with precode/run-length code lengths, two
 * adjacent literals, and an overlapping offset==1 match), parse each one
 * with an independent phased reference model that emits the exact billing
 * event sequence specified for the budget API, and sweep every budget limit
 * against the library's report.  Library-generated ordinary data and
 * zlib/gzip wrappers are covered too, as is a test hook that forces the
 * generic template instantiation so it can be compared with the platform
 * dispatched optimized kernel.
 */

#include "task_review/check.h"
#include "libdeflate.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

/* Test-only dispatch hook implemented in lib/deflate_decompress.c. */
extern void libdeflate_test_force_generic_decompressor(int force_generic);

/* Wrapper builders used by the error and compatibility cases. */
static size_t wrap_zlib(const unsigned char *raw, size_t rawlen,
			const unsigned char *plain, size_t plen,
			unsigned char *out, size_t cap);
static size_t wrap_gzip(const unsigned char *raw, size_t rawlen,
			const unsigned char *plain, size_t plen,
			unsigned char *out, size_t cap);

#define T_OUT_CAP	16384u
#define T_CANARY	0x5Au
#define T_MAX_EVENTS	2048

/* ==========================================================================
 *                          Tiny LSB-first bit writer
 * ========================================================================== */

struct bitw {
	unsigned char *p;
	unsigned char *end;
	unsigned acc;
	int n;
};

static void bw_init(struct bitw *w, unsigned char *buf, size_t cap)
{
	w->p = buf;
	w->end = buf + cap;
	w->acc = 0;
	w->n = 0;
}

static size_t bw_used(const struct bitw *w, const unsigned char *base)
{
	return (size_t)(w->p - base);
}

static void bw_bits(struct bitw *w, unsigned value, int n)
{
	unsigned mask = (n >= 32) ? ~0u : ((1u << n) - 1u);
	w->acc |= (value & mask) << w->n;
	w->n += n;
	while (w->n >= 8) {
		*w->p++ = (unsigned char)w->acc;
		w->acc >>= 8;
		w->n -= 8;
	}
}

static void bw_align(struct bitw *w)
{
	while (w->n > 0) {
		*w->p++ = (unsigned char)w->acc;
		w->acc >>= 8;
		w->n -= 8;
	}
	w->n = 0;
	w->acc = 0;
}

static unsigned rev_bits(unsigned value, int n)
{
	unsigned result = 0;
	int i;
	for (i = 0; i < n; i++) {
		result = (result << 1) | (value & 1u);
		value >>= 1;
	}
	return result;
}

/* Fill the RFC 1951 fixed Huffman code lengths. */
static void fill_fixed_lens(unsigned char lit[288], unsigned char off[32])
{
	int i;
	for (i = 0; i < 144; i++) lit[i] = 8;
	for (; i < 256; i++) lit[i] = 9;
	for (; i < 280; i++) lit[i] = 7;
	for (; i < 288; i++) lit[i] = 8;
	for (i = 0; i < 32; i++) off[i] = 5;
}

/*
 * Return the on-the-wire (bit-reversed canonical) codeword value for 'sym'
 * given the codeword lengths 'lens'.  This is the encoding-side counterpart
 * of the reference decoder below; it follows the same canonical assignment
 * rule as RFC 1951 / libdeflate's table builder.
 */
static unsigned canon_wire(const unsigned char *lens, int nsym, int sym)
{
	int count[16];
	int code[16];
	int s, len;
	memset(count, 0, sizeof(count));
	for (s = 0; s < nsym; s++) {
		if (lens[s] > 0)
			count[lens[s]]++;
	}
	code[1] = 0;
	for (len = 2; len <= 15; len++)
		code[len] = (code[len - 1] + count[len - 1]) << 1;
	for (s = 0; s < sym; s++) {
		if (lens[s] > 0)
			code[lens[s]]++;
	}
	return rev_bits((unsigned)code[lens[sym]], lens[sym]);
}

static void bw_huff(struct bitw *w, const unsigned char *lens, int nsym, int sym)
{
	int len = lens[sym];
	bw_bits(w, canon_wire(lens, nsym, sym), len);
}

/*
 * Encode a complete code-length array (the literal/length followed by the
 * distance lengths) using the precode symbols in 'pre'.  Uses precode
 * symbols 16/17/18 for runs so the run-expansion billing paths are exercised.
 */
static void emit_cl_lens(struct bitw *w, const unsigned char *lens, int total,
			  const unsigned char *pre)
{
	int i = 0;
	while (i < total) {
		unsigned value = lens[i];
		int run = 1;
		while (i + run < total && lens[i + run] == value)
			run++;

		if (value == 0) {
			int z = run;
			while (z > 0) {
				if (z >= 11) {
					int rc = z < 138 ? z : 138;
					bw_huff(w, pre, 19, 18);
					bw_bits(w, rc - 11, 7);
					i += rc;
					z -= rc;
				} else if (z >= 3) {
					int rc = z < 10 ? z : 10;
					bw_huff(w, pre, 19, 17);
					bw_bits(w, rc - 3, 3);
					i += rc;
					z -= rc;
				} else {
					bw_huff(w, pre, 19, 0);
					i++;
					z--;
				}
			}
		} else {
			bw_huff(w, pre, 19, (int)value);
			i++;
			run--;
			while (run > 0) {
				if (run >= 3) {
					int rc = run < 6 ? run : 6;
					bw_huff(w, pre, 19, 16);
					bw_bits(w, rc - 3, 2);
					i += rc;
					run -= rc;
				} else {
					bw_huff(w, pre, 19, (int)value);
					i++;
					run--;
				}
			}
		}
	}
}

/* ==========================================================================
 *                     Independent phased reference model
 * ========================================================================== */

struct ref_event {
	unsigned phase;		/* enum libdeflate_budget_phase value */
	size_t prefix;		/* delivered output length before the event */
};

struct ref_model {
	struct ref_event ev[T_MAX_EVENTS];
	size_t nev;
	unsigned char out[T_OUT_CAP];
	size_t outlen;
	int ok;
};

struct ref_reader {
	const unsigned char *data;
	size_t nbytes;
	size_t bitpos;
	int err;
};

struct ref_ent {
	int len;
	unsigned wire;
	int sym;
};

static void ref_event_add(struct ref_model *m, unsigned phase)
{
	if (m->nev < T_MAX_EVENTS) {
		m->ev[m->nev].phase = phase;
		m->ev[m->nev].prefix = m->outlen;
		m->nev++;
	} else {
		m->ok = 0;
	}
}

static unsigned ref_read_at(const unsigned char *d, size_t nbytes,
			    size_t bitpos, int nbits)
{
	unsigned value = 0;
	int i;
	for (i = 0; i < nbits; i++) {
		size_t bp = bitpos + (size_t)i;
		if ((bp >> 3) >= nbytes)
			return value;
		if (d[bp >> 3] & (1u << (bp & 7)))
			value |= 1u << i;
	}
	return value;
}

static unsigned ref_get(struct ref_reader *r, int n)
{
	unsigned value = ref_read_at(r->data, r->nbytes, r->bitpos, n);
	if (((r->bitpos + (size_t)n + 7) >> 3) > r->nbytes)
		r->err = 1;
	r->bitpos += (size_t)n;
	return value;
}

static unsigned ref_peek(struct ref_reader *r, int n)
{
	return ref_read_at(r->data, r->nbytes, r->bitpos, n);
}

static void ref_align_byte(struct ref_reader *r)
{
	r->bitpos = (r->bitpos + 7u) & ~(size_t)7;
}

static int ref_build_ents(const unsigned char *lens, int nsym, int maxlen,
			  struct ref_ent *ents, int maxents)
{
	int count[16];
	int code[16];
	int sym, len, nent = 0;
	memset(count, 0, sizeof(count));
	for (sym = 0; sym < nsym; sym++) {
		int l = lens[sym];
		if (l > 0) {
			if (l > maxlen)
				return -1;
			count[l]++;
		}
	}
	code[1] = 0;
	for (len = 2; len <= maxlen; len++)
		code[len] = (code[len - 1] + count[len - 1]) << 1;
	for (sym = 0; sym < nsym; sym++) {
		int l = lens[sym];
		if (l == 0)
			continue;
		if (nent >= maxents)
			return -1;
		ents[nent].len = l;
		ents[nent].wire = rev_bits((unsigned)code[l], l);
		ents[nent].sym = sym;
		nent++;
		code[l]++;
	}
	return nent;
}

static int ref_huff_decode(struct ref_reader *r, const struct ref_ent *ents,
			   int nent, int maxlen)
{
	int len;
	for (len = 1; len <= maxlen; len++) {
		unsigned wire = ref_peek(r, len);
		int i;
		for (i = 0; i < nent; i++) {
			if (ents[i].len == len && ents[i].wire == wire) {
				r->bitpos += (size_t)len;
				return ents[i].sym;
			}
		}
	}
	r->err = 1;
	return -1;
}

/* RFC 1951 length/distance base and extra-bit tables. */
static const unsigned short ref_len_base[29] = {
	3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
	35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
};
static const unsigned char ref_len_extra[29] = {
	0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
	3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
};
static const unsigned short ref_off_base[30] = {
	1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
	257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145,
	8193, 12289, 16385, 24577
};
static const unsigned char ref_off_extra[30] = {
	0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
	7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
};

static const unsigned char precode_perm[19] = {
	16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
};

/*
 * Parse a complete raw DEFLATE stream and produce the canonical billing event
 * timeline plus the decoded plaintext.  This is an independent implementation
 * used as the phased reference; it intentionally follows the billing rules in
 * the task spec rather than reusing libdeflate's decoder.
 */
static int ref_parse(const unsigned char *data, size_t dlen,
		     struct ref_model *m)
{
	struct ref_reader r = { data, dlen, 0, 0 };
	int final_block = 0;

	m->nev = 0;
	m->outlen = 0;
	m->ok = 1;

	while (!final_block) {
		ref_event_add(m, LIBDEFLATE_BUDGET_PHASE_BLOCK_HEADER);

		int bfinal = (int)ref_get(&r, 1);
		int btype = (int)ref_get(&r, 2);
		final_block = bfinal;
		if (r.err) {
			m->ok = 0;
			return 0;
		}

		if (btype == 0) {
			/* Stored block. */
			ref_align_byte(&r);
			unsigned len = ref_get(&r, 16);
			unsigned nlen = ref_get(&r, 16);
			if ((len ^ nlen) != 0xFFFFu) {
				m->ok = 0;
				return 0;
			}
			unsigned k;
			for (k = 0; k < len; k++) {
				ref_event_add(m, LIBDEFLATE_BUDGET_PHASE_OUTPUT_BYTE);
				unsigned b = ref_get(&r, 8);
				if (m->outlen >= sizeof(m->out)) {
					m->ok = 0;
					return 0;
				}
				m->out[m->outlen++] = (unsigned char)b;
			}
		} else if (btype == 1 || btype == 2) {
			unsigned char lit_lens[288];
			unsigned char off_lens[32];
			unsigned char pre_lens[19];
			unsigned char all_lens[320];
			int num_lit, num_off;
			struct ref_ent pre_ents[19];
			struct ref_ent lit_ents[288];
			struct ref_ent off_ents[32];
			int npre, nlit, noff;

			if (btype == 2) {
				int hlit = (int)ref_get(&r, 5);
				int hdist = (int)ref_get(&r, 5);
				int hclen = (int)ref_get(&r, 4);
				int num_pre = 4 + hclen;
				int j, i, total;

				num_lit = 257 + hlit;
				num_off = 1 + hdist;
				memset(pre_lens, 0, sizeof(pre_lens));
				for (j = 0; j < num_pre; j++) {
					ref_event_add(m,
					  LIBDEFLATE_BUDGET_PHASE_PRECODE_LENGTH);
					pre_lens[precode_perm[j]] =
						(unsigned char)ref_get(&r, 3);
				}
				npre = ref_build_ents(pre_lens, 19, 7,
						      pre_ents, 19);
				if (npre < 0) {
					m->ok = 0;
					return 0;
				}

				total = num_lit + num_off;
				i = 0;
				memset(all_lens, 0, sizeof(all_lens));
				while (i < total) {
					ref_event_add(m,
					  LIBDEFLATE_BUDGET_PHASE_CODE_LENGTH_SYMBOL);
					int ps = ref_huff_decode(&r, pre_ents,
								 npre, 7);
					if (ps < 0) {
						m->ok = 0;
						return 0;
					}
					if (ps < 16) {
						ref_event_add(m,
						  LIBDEFLATE_BUDGET_PHASE_CODE_LENGTH_SLOT);
						all_lens[i++] = (unsigned char)ps;
					} else if (ps == 16) {
						unsigned rc, k;
						if (i == 0) {
							m->ok = 0;
							return 0;
						}
						rc = 3 + ref_get(&r, 2);
						for (k = 0; k < rc; k++) {
							ref_event_add(m,
							  LIBDEFLATE_BUDGET_PHASE_CODE_LENGTH_SLOT);
							all_lens[i + k] = all_lens[i - 1];
						}
						i += (int)rc;
					} else if (ps == 17) {
						unsigned rc = 3 + ref_get(&r, 3);
						unsigned k;
						for (k = 0; k < rc; k++) {
							ref_event_add(m,
							  LIBDEFLATE_BUDGET_PHASE_CODE_LENGTH_SLOT);
							all_lens[i + k] = 0;
						}
						i += (int)rc;
					} else {
						unsigned rc = 11 + ref_get(&r, 7);
						unsigned k;
						for (k = 0; k < rc; k++) {
							ref_event_add(m,
							  LIBDEFLATE_BUDGET_PHASE_CODE_LENGTH_SLOT);
							all_lens[i + k] = 0;
						}
						i += (int)rc;
					}
					if (i > (int)sizeof(all_lens)) {
						m->ok = 0;
						return 0;
					}
				}
				if (i != total) {
					m->ok = 0;
					return 0;
				}
				memcpy(lit_lens, all_lens, (size_t)num_lit);
				memcpy(off_lens, all_lens + num_lit,
				       (size_t)num_off);
			} else {
				fill_fixed_lens(lit_lens, off_lens);
				num_lit = 288;
				num_off = 32;
			}

			nlit = ref_build_ents(lit_lens, num_lit, 15,
					      lit_ents, 288);
			noff = ref_build_ents(off_lens, num_off, 15,
					       off_ents, 32);
			if (nlit < 0 || noff < 0) {
				m->ok = 0;
				return 0;
			}

			for (;;) {
				int sym = ref_huff_decode(&r, lit_ents,
							  nlit, 15);
				if (sym < 0) {
					m->ok = 0;
					return 0;
				}
				if (sym < 256) {
					ref_event_add(m,
					  LIBDEFLATE_BUDGET_PHASE_LITERAL);
					ref_event_add(m,
					  LIBDEFLATE_BUDGET_PHASE_OUTPUT_BYTE);
					if (m->outlen >= sizeof(m->out)) {
						m->ok = 0;
						return 0;
					}
					m->out[m->outlen++] = (unsigned char)sym;
				} else if (sym == 256) {
					ref_event_add(m,
					  LIBDEFLATE_BUDGET_PHASE_END_OF_BLOCK);
					break;
				} else {
					int li = sym - 257;
					int osym;
					unsigned length, offset, k;
					if (li < 0 || li >= 29) {
						m->ok = 0;
						return 0;
					}
					ref_event_add(m,
					  LIBDEFLATE_BUDGET_PHASE_MATCH_GROUP);
					length = (unsigned)ref_len_base[li] +
						 ref_get(&r, ref_len_extra[li]);
					osym = ref_huff_decode(&r, off_ents,
								noff, 15);
					if (osym < 0 || osym >= 30) {
						m->ok = 0;
						return 0;
					}
					offset = (unsigned)ref_off_base[osym] +
						 ref_get(&r, ref_off_extra[osym]);
					if (offset > m->outlen ||
					    length > sizeof(m->out) - m->outlen) {
						m->ok = 0;
						return 0;
					}
					for (k = 0; k < length; k++) {
						ref_event_add(m,
						  LIBDEFLATE_BUDGET_PHASE_OUTPUT_BYTE);
						m->out[m->outlen] =
							m->out[m->outlen - offset];
						m->outlen++;
					}
				}
			}
		} else {
			/* Reserved block type 3. */
			m->ok = 0;
			return 0;
		}
	}
	return m->ok && !r.err;
}

/* ==========================================================================
 *                              The five vectors
 * ========================================================================== */

struct vec {
	const char *name;
	unsigned char data[2048];	/* raw input passed to the API */
	size_t stream_len;		/* actual DEFLATE stream length */
	size_t total_len;		/* data length actually passed (may add pad) */
	unsigned char plain[2048];
	size_t plainlen;
};

static struct vec g_v[5];

/* V1: a zero-length non-final stored block followed by a final stored block. */
static void build_v1_stored(struct vec *v)
{
	struct bitw w;
	const char *msg = "STORED!";
	size_t mlen = strlen(msg);
	size_t i;

	bw_init(&w, v->data, sizeof(v->data));
	bw_bits(&w, 0, 1);	/* BFINAL = 0 */
	bw_bits(&w, 0, 2);	/* BTYPE = 0 (stored) */
	bw_align(&w);
	bw_bits(&w, 0, 16);	/* LEN = 0 */
	bw_bits(&w, 0xFFFF, 16);/* NLEN = ~0 */

	bw_bits(&w, 1, 1);	/* BFINAL = 1 */
	bw_bits(&w, 0, 2);	/* BTYPE = 0 */
	bw_align(&w);
	bw_bits(&w, (unsigned)mlen, 16);
	bw_bits(&w, (unsigned)(~mlen & 0xFFFFu), 16);
	for (i = 0; i < mlen; i++)
		bw_bits(&w, (unsigned char)msg[i], 8);
	bw_align(&w);

	v->stream_len = bw_used(&w, v->data);
	v->total_len = v->stream_len;
	memcpy(v->plain, msg, mlen);
	v->plainlen = mlen;
	v->name = "stored";
}

/* V2: a fixed-Huffman block with two adjacent literals "HI" and EOB. */
static void build_v2_fixed(struct vec *v)
{
	struct bitw w;
	unsigned char fl[288], fo[32];
	fill_fixed_lens(fl, fo);

	bw_init(&w, v->data, sizeof(v->data));
	bw_bits(&w, 1, 1);	/* BFINAL */
	bw_bits(&w, 1, 2);	/* BTYPE = 1 (fixed) */
	bw_huff(&w, fl, 288, (int)'H');
	bw_huff(&w, fl, 288, (int)'I');
	bw_huff(&w, fl, 288, 256);
	bw_align(&w);

	v->stream_len = bw_used(&w, v->data);
	v->total_len = v->stream_len;
	memcpy(v->plain, "HI", 2);
	v->plainlen = 2;
	v->name = "fixed-two-literals";
}

/* V3: a dynamic block whose code lengths mirror the fixed layout, so the
 * precode CL stream exercises explicit precode lengths plus many presym-16
 * repeated-slot expansions; body is the seven literals "DYNAMIC". */
static void build_v3_dynamic(struct vec *v)
{
	struct bitw w;
	unsigned char lens[320];
	unsigned char pre[19];
	unsigned char lit[288];
	const char *msg = "DYNAMIC";
	size_t i;

	fill_fixed_lens(lens, lens + 288);
	memset(pre, 0, sizeof(pre));
	/* Complete precode: one len-1 symbol (16) and four len-3 symbols
	 * (5,7,8,9) -- Kraft 1/2 + 4/8 = 1. */
	pre[16] = 1;
	pre[5] = 3;
	pre[7] = 3;
	pre[8] = 3;
	pre[9] = 3;

	bw_init(&w, v->data, sizeof(v->data));
	bw_bits(&w, 1, 1);	/* BFINAL */
	bw_bits(&w, 2, 2);	/* BTYPE = 2 (dynamic) */
	bw_bits(&w, 31, 5);	/* HLIT = 31 -> 288 litlen syms */
	bw_bits(&w, 31, 5);	/* HDIST = 31 -> 32 distance syms */
	bw_bits(&w, 15, 4);	/* HCLEN = 15 -> 19 explicit precode lengths */
	for (i = 0; i < 19; i++)
		bw_bits(&w, pre[precode_perm[i]], 3);

	emit_cl_lens(&w, lens, 320, pre);

	memcpy(lit, lens, 288);
	for (i = 0; msg[i]; i++)
		bw_huff(&w, lit, 288, (unsigned char)msg[i]);
	bw_huff(&w, lit, 288, 256);
	bw_align(&w);

	v->stream_len = bw_used(&w, v->data);
	v->total_len = v->stream_len;
	memcpy(v->plain, msg, strlen(msg));
	v->plainlen = strlen(msg);
	v->name = "dynamic-cl-runs";
}

/* V4: a small dynamic block with two adjacent short-code literals "CD",
 * followed by an offset==1 length-3 match (overlapping), then EOB.  The
 * lens choose four len-2 litlen symbols (C, D, EOB, length sym 257) so
 * compound (double-literal / fused literal+length) table entries are
 * possible when the decoder builds them; trailing zero bytes and a large
 * output buffer request compound generation.  The reference timeline is
 * unaffected by the trailing bytes. */
static void build_v4_two_literal_combo(struct vec *v)
{
	struct bitw w;
	unsigned char lens[297];	/* 265 litlen + 32 distance */
	unsigned char pre[19];
	unsigned char lit[265];
	unsigned char off[32];
	size_t slen;
	int i;

	memset(lens, 0, sizeof(lens));
	/* Litlen code: four len-2 symbols, a complete code (4 * 1/4). */
	lens[67] = 2;		/* 'C' */
	lens[68] = 2;		/* 'D' */
	lens[256] = 2;		/* end of block */
	lens[257] = 2;		/* length symbol 3 (base 3, no extra bits) */
	/* lens[258..264] stay zero: a 7-slot zero run -> precode sym 17. */
	/* Distance code: only offset symbol 0 (length 1, the allowed single
	 * incomplete codeword case); the other 31 are zero. */
	lens[265] = 1;		/* distance symbol 0 -> offset 1 */

	memset(pre, 0, sizeof(pre));
	/* Complete precode: sym 18 len 1; syms 0,1,2,17 len 3. */
	pre[18] = 1;
	pre[0] = 3;
	pre[1] = 3;
	pre[2] = 3;
	pre[17] = 3;

	bw_init(&w, v->data, sizeof(v->data));
	bw_bits(&w, 1, 1);
	bw_bits(&w, 2, 2);	/* dynamic */
	bw_bits(&w, 8, 5);	/* HLIT = 8 -> 265 litlen syms */
	bw_bits(&w, 31, 5);	/* HDIST = 31 -> 32 distance syms */
	bw_bits(&w, 14, 4);	/* HCLEN = 14 -> 18 explicit precode lengths
				 * (permutation indices 0..17 cover syms
				 * 16,17,18,0,2,1) */
	for (i = 0; i < 18; i++)
		bw_bits(&w, pre[precode_perm[i]], 3);

	emit_cl_lens(&w, lens, 297, pre);

	memcpy(lit, lens, 265);
	memcpy(off, lens + 265, 32);

	bw_huff(&w, lit, 265, (int)'C');
	bw_huff(&w, lit, 265, (int)'D');
	bw_huff(&w, lit, 265, 257);	/* length 3 */
	bw_huff(&w, off, 32, 0);	/* offset 1 */
	bw_huff(&w, lit, 265, 256);	/* EOB */
	bw_align(&w);

	slen = bw_used(&w, v->data);
	v->stream_len = slen;
	/* Append harmless trailing bytes so the decoder's compound-entry
	 * heuristic sees enough input remaining; the final block ends before
	 * these bytes and the billing reference parses only stream_len. */
	memset(v->data + slen, 0, 48);
	v->total_len = slen + 48;

	memcpy(v->plain, "CDDDD", 5);	/* C D + three overlapping D copies */
	v->plainlen = 5;
	v->name = "two-literal-combo-overlap";
}

/* V5: fixed block: literal 'X', then length 20 (sym 269, 2 extra bits = 1)
 * with offset 1 (overlapping RLE), then EOB -> 21 'X' bytes. */
static void build_v5_overlap_match(struct vec *v)
{
	struct bitw w;
	unsigned char fl[288], fo[32];
	unsigned char expected[21];

	fill_fixed_lens(fl, fo);
	memset(expected, 'X', sizeof(expected));

	bw_init(&w, v->data, sizeof(v->data));
	bw_bits(&w, 1, 1);
	bw_bits(&w, 1, 2);	/* fixed */
	bw_huff(&w, fl, 288, (int)'X');
	bw_huff(&w, fl, 288, 269);	/* length base 19 + extra */
	bw_bits(&w, 1, 2);	/* extra value 1 -> length 20 */
	bw_huff(&w, fo, 32, 0);	/* distance sym 0 -> offset 1 */
	bw_huff(&w, fl, 288, 256);	/* EOB */
	bw_align(&w);

	v->stream_len = bw_used(&w, v->data);
	v->total_len = v->stream_len;
	memcpy(v->plain, expected, sizeof(expected));
	v->plainlen = sizeof(expected);
	v->name = "overlapping-match-offset-1";
}

static void build_all_vectors(void)
{
	build_v1_stored(&g_v[0]);
	build_v2_fixed(&g_v[1]);
	build_v3_dynamic(&g_v[2]);
	build_v4_two_literal_combo(&g_v[3]);
	build_v5_overlap_match(&g_v[4]);
}

/* ==========================================================================
 *                              Test helpers
 * ========================================================================== */

static int budget_call(struct libdeflate_decompressor *d,
		       const unsigned char *in, size_t inlen,
		       unsigned char *out, size_t outcap, size_t *outlen,
		       uint64_t limit, struct libdeflate_work_budget *b)
{
	memset(b, 0, sizeof(*b));
	b->limit = limit;
	return (int)libdeflate_deflate_decompress_budget(
		d, in, inlen, out, outcap, outlen, b);
}

static int canary_tail_intact(const unsigned char *out, size_t cap,
			       size_t prefix)
{
	size_t j;
	for (j = prefix; j < cap; j++) {
		if (out[j] != T_CANARY)
			return 0;
	}
	return 1;
}

/*
 * Exhaustive phased sweep for one vector: every budget limit from 0 through
 * the reference total T is checked against the independent event timeline.
 * Also verifies the exact-one-unit-short stop and legacy-API reuse on the
 * same decompressor instance.  Returns 0 iff every TASK_CHECK passed.
 */
static int run_phased_sweep(const struct vec *v)
{
	struct libdeflate_decompressor *d = libdeflate_alloc_decompressor();
	struct ref_model ref;
	struct libdeflate_work_budget b;
	unsigned char *out;
	size_t outlen;
	size_t L;
	int r;

	TASK_CHECK(d != NULL);
	out = malloc(T_OUT_CAP);
	TASK_CHECK(out != NULL);

	TASK_CHECK(ref_parse(v->data, v->stream_len, &ref));
	TASK_CHECK(ref.ok);
	TASK_CHECK(ref.outlen == v->plainlen);
	TASK_CHECK(!memcmp(ref.out, v->plain, v->plainlen));
	printf("  vector=%-28s stream=%zu events=%zu plain=%zu\n",
	       v->name, v->stream_len, ref.nev, v->plainlen);

	/* Generous budget: library count must equal the reference timeline. */
	memset(out, T_CANARY, T_OUT_CAP);
	outlen = 0;
	r = budget_call(d, v->data, v->total_len, out, T_OUT_CAP, &outlen,
			UINT64_MAX, &b);
	TASK_CHECK(r == LIBDEFLATE_SUCCESS);
	TASK_CHECK(outlen == v->plainlen);
	TASK_CHECK(!memcmp(out, v->plain, v->plainlen));
	TASK_CHECK(b.used == ref.nev);

	/* Every limit: the first rejected charge is event[L] (0-based). */
	for (L = 0; L <= ref.nev; L++) {
		memset(out, T_CANARY, T_OUT_CAP);
		outlen = 0;
		r = budget_call(d, v->data, v->total_len, out, T_OUT_CAP,
				 &outlen, (uint64_t)L, &b);
		if (L < ref.nev) {
			TASK_CHECK(r == LIBDEFLATE_BUDGET_EXHAUSTED);
			TASK_CHECK(b.used == (uint64_t)L);
			TASK_CHECK(b.phase == ref.ev[L].phase);
			TASK_CHECK(b.output_prefix == ref.ev[L].prefix);
			TASK_CHECK(b.output_prefix <= v->plainlen);
			TASK_CHECK(!memcmp(out, v->plain, b.output_prefix));
			TASK_CHECK(canary_tail_intact(out, T_OUT_CAP,
						      b.output_prefix));
		} else {
			TASK_CHECK(r == LIBDEFLATE_SUCCESS);
			TASK_CHECK(b.used == ref.nev);
			TASK_CHECK(outlen == v->plainlen);
			TASK_CHECK(!memcmp(out, v->plain, v->plainlen));
		}
	}

	/* Explicit "budget exactly one unit short" evidence. */
	{
		size_t T = ref.nev;
		memset(out, T_CANARY, T_OUT_CAP);
		outlen = 0;
		r = budget_call(d, v->data, v->total_len, out, T_OUT_CAP,
				&outlen, T - 1, &b);
		TASK_CHECK(r == LIBDEFLATE_BUDGET_EXHAUSTED);
		TASK_CHECK(b.used == T - 1);
		TASK_CHECK(b.phase == ref.ev[T - 1].phase);
		TASK_CHECK(b.output_prefix == ref.ev[T - 1].prefix);
		TASK_CHECK(canary_tail_intact(out, T_OUT_CAP,
					      b.output_prefix));

		/* Same decompressor instance: legacy entry still works. */
		{
			size_t oldlen = 0;
			r = (int)libdeflate_deflate_decompress(
				d, v->data, v->total_len, out, T_OUT_CAP,
				&oldlen);
			TASK_CHECK(r == LIBDEFLATE_SUCCESS);
			TASK_CHECK(oldlen == v->plainlen);
			TASK_CHECK(!memcmp(out, v->plain, v->plainlen));
		}

		/* Same instance again with a fresh generous budget: the old
		 * ledger must not be inherited. */
		memset(out, T_CANARY, T_OUT_CAP);
		outlen = 0;
		r = budget_call(d, v->data, v->total_len, out, T_OUT_CAP,
				&outlen, T + 100, &b);
		TASK_CHECK(r == LIBDEFLATE_SUCCESS);
		TASK_CHECK(b.used == T);
		TASK_CHECK(outlen == v->plainlen);
		TASK_CHECK(!memcmp(out, v->plain, v->plainlen));
	}

	free(out);
	libdeflate_free_decompressor(d);
	return 0;
}

/* ==========================================================================
 *                              Case: normal group
 * ========================================================================== */

static int case_normal_stored(void)
{
	build_all_vectors();
	return run_phased_sweep(&g_v[0]);
}

static int case_normal_fixed(void)
{
	build_all_vectors();
	return run_phased_sweep(&g_v[1]);
}

static int case_normal_dynamic(void)
{
	build_all_vectors();
	return run_phased_sweep(&g_v[2]);
}

static int case_normal_two_literals(void)
{
	build_all_vectors();
	return run_phased_sweep(&g_v[3]);
}

/* Library-generated ordinary data: budgeted results must match the legacy
 * interface exactly whenever the budget is not exhausted, and coarse limit
 * sweeps must stay consistent with the produced plaintext.  The same raw
 * DEFLATE payload is embedded by the zlib/gzip compressors, so the unlimited
 * charge count is identical across the three formats. */
static int case_normal_generated(void)
{
	struct libdeflate_compressor *c = libdeflate_alloc_compressor(6);
	struct libdeflate_decompressor *d = libdeflate_alloc_decompressor();
	unsigned char *plain;
	unsigned char *comp;
	unsigned char *out_old;
	unsigned char *out_budget;
	size_t cap = 65536;
	static const char sentence[] =
		"the quick brown fox jumps over the lazy dog while the "
		"offline importer counts every decode unit carefully. ";
	struct {
		unsigned char *buf;
		size_t len;
	} samples[6];
	unsigned char s0[1], s_rep[8192], s_rle[4096], s_rnd[20000],
		s_txt[4096], s_empty[1];
	unsigned seed = 12345u;
	size_t i, si;
	int level;

	TASK_CHECK(c != NULL && d != NULL);
	plain = malloc(cap);
	comp = malloc(cap);
	out_old = malloc(cap);
	out_budget = malloc(cap);
	TASK_CHECK(plain && comp && out_old && out_budget);

	samples[0].buf = s_empty; samples[0].len = 0;
	samples[1].buf = s0;       samples[1].len = 1; s0[0] = 'A';
	for (i = 0; i < sizeof(s_rep); i++)
		s_rep[i] = (unsigned char)("ABCDEFGH"[i & 7]);
	samples[2].buf = s_rep; samples[2].len = sizeof(s_rep);
	memset(s_rle, 'Z', sizeof(s_rle));
	samples[3].buf = s_rle; samples[3].len = sizeof(s_rle);
	for (i = 0; i < sizeof(s_rnd); i++) {
		seed = seed * 1103515245u + 12345u;
		s_rnd[i] = (unsigned char)((seed >> 16) & 0xffu);
	}
	samples[4].buf = s_rnd; samples[4].len = sizeof(s_rnd);
	for (i = 0; i < sizeof(s_txt); i++)
		s_txt[i] = (unsigned char)sentence[i % (sizeof(sentence) - 1)];
	samples[5].buf = s_txt; samples[5].len = sizeof(s_txt);

	for (si = 0; si < sizeof(samples) / sizeof(samples[0]); si++) {
		const unsigned char *src = samples[si].buf;
		size_t srclen = samples[si].len;
		size_t bound = libdeflate_deflate_compress_bound(c, srclen);
		size_t cs;
		size_t oldlen = 0, blen = 0;
		struct libdeflate_work_budget b;
		uint64_t T;
		static const uint64_t fractions[] = {0, 1, 2, 1, 4, 1, 2, 3, 4};
		size_t fi;

		TASK_CHECK(bound <= cap);

		/* Raw library-generated stream, legacy result. */
		cs = libdeflate_deflate_compress(c, src, srclen, comp, cap);
		TASK_CHECK(cs > 0);
		memset(out_old, 0, cap);
		TASK_CHECK(libdeflate_deflate_decompress(d, comp, cs, out_old,
							 cap, &oldlen) ==
			   LIBDEFLATE_SUCCESS);
		TASK_CHECK(oldlen == srclen);
		TASK_CHECK(!memcmp(out_old, src, srclen));

		/* Unlimited budget: identical output and a finite count. */
		memset(out_budget, T_CANARY, cap);
		blen = 0;
		TASK_CHECK(budget_call(d, comp, cs, out_budget, cap, &blen,
					UINT64_MAX, &b) == LIBDEFLATE_SUCCESS);
		TASK_CHECK(blen == srclen);
		TASK_CHECK(!memcmp(out_budget, out_old, srclen));
		TASK_CHECK(b.used >= 1);
		T = b.used;

		/* Coarse limit sweep: classification, count, prefix, canary. */
		for (fi = 0; fi < sizeof(fractions) / sizeof(fractions[0]); fi++) {
			uint64_t L;
			if (fractions[fi] == 0)
				L = 0;
			else if (fractions[fi] == 1)
				L = 1;
			else if (fractions[fi] == 2)
				L = T - 1;
			else if (fractions[fi] == 3)
				L = T;
			else
				L = T / 2;
			if (L > T)
				continue;
			memset(out_budget, T_CANARY, cap);
			blen = 0;
			{
				int r = budget_call(d, comp, cs, out_budget, cap,
						     &blen, L, &b);
				if (L < T) {
					TASK_CHECK(r == LIBDEFLATE_BUDGET_EXHAUSTED);
					TASK_CHECK(b.used == L);
					TASK_CHECK(b.output_prefix <= srclen);
					TASK_CHECK(!memcmp(out_budget, src,
							   b.output_prefix));
					TASK_CHECK(canary_tail_intact(
						out_budget, cap,
						b.output_prefix));
				} else {
					TASK_CHECK(r == LIBDEFLATE_SUCCESS);
					TASK_CHECK(b.used == T);
					TASK_CHECK(blen == srclen);
					TASK_CHECK(!memcmp(out_budget, src, srclen));
				}
			}
		}

		/* zlib and gzip wrappers embed the same raw payload; the
		 * unlimited billing count must therefore be identical. */
		for (level = 0; level < 2; level++) {
			size_t zs, gs;
			size_t zlen = 0, glen = 0;
			struct libdeflate_work_budget bz, bg;
			bz.limit = UINT64_MAX;
			bg.limit = UINT64_MAX;
			zs = libdeflate_zlib_compress(c, src, srclen, comp, cap);
			TASK_CHECK(zs > 0);
			TASK_CHECK(libdeflate_zlib_decompress(d, comp, zs,
						out_old, cap, &oldlen) ==
				   LIBDEFLATE_SUCCESS);
			TASK_CHECK(oldlen == srclen);
			TASK_CHECK(libdeflate_zlib_decompress_budget(
					d, comp, zs, out_budget, cap, &zlen,
					&bz) == LIBDEFLATE_SUCCESS);
			TASK_CHECK(zlen == srclen && bz.used == T);
			TASK_CHECK(!memcmp(out_budget, src, srclen));

			gs = libdeflate_gzip_compress(c, src, srclen, comp, cap);
			TASK_CHECK(gs > 0);
			TASK_CHECK(libdeflate_gzip_decompress(d, comp, gs,
						out_old, cap, &oldlen) ==
				   LIBDEFLATE_SUCCESS);
			TASK_CHECK(oldlen == srclen);
			TASK_CHECK(libdeflate_gzip_decompress_budget(
					d, comp, gs, out_budget, cap, &glen,
					&bg) == LIBDEFLATE_SUCCESS);
			TASK_CHECK(glen == srclen && bg.used == T);
			TASK_CHECK(!memcmp(out_budget, src, srclen));
		}
	}

	free(plain);
	free(comp);
	free(out_old);
	free(out_budget);
	libdeflate_free_compressor(c);
	libdeflate_free_decompressor(d);
	return 0;
}

/* ==========================================================================
 *                             Case: boundary group
 * ========================================================================== */

/* V5 gets its own boundary case with hard assertions on the exact known
 * counts (T=25, limit T-1 rejects at EOB with the full 21-byte prefix). */
static int case_boundary_overlap(void)
{
	struct libdeflate_decompressor *d = libdeflate_alloc_decompressor();
	struct ref_model ref;
	struct libdeflate_work_budget b;
	unsigned char *out = malloc(T_OUT_CAP);
	size_t outlen;
	int r;

	build_all_vectors();
	TASK_CHECK(d && out);
	TASK_CHECK(ref_parse(g_v[4].data, g_v[4].stream_len, &ref));
	TASK_CHECK(ref.ok);
	TASK_CHECK(ref.nev == 25);
	TASK_CHECK(ref.outlen == 21);

	/* Limit exactly one short: 24 units pay for header + literal pair +
	 * match group + all 20 match bytes; the 25th event (EOB) is rejected. */
	memset(out, T_CANARY, T_OUT_CAP);
	r = budget_call(d, g_v[4].data, g_v[4].total_len, out, T_OUT_CAP,
			&outlen, 24, &b);
	TASK_CHECK(r == LIBDEFLATE_BUDGET_EXHAUSTED);
	TASK_CHECK(b.used == 24);
	TASK_CHECK(b.phase == LIBDEFLATE_BUDGET_PHASE_END_OF_BLOCK);
	TASK_CHECK(b.output_prefix == 21);
	TASK_CHECK(canary_tail_intact(out, T_OUT_CAP, 21));
	TASK_CHECK(!memcmp(out, g_v[4].plain, 21));

	/* Limit exactly T: full success. */
	memset(out, T_CANARY, T_OUT_CAP);
	r = budget_call(d, g_v[4].data, g_v[4].total_len, out, T_OUT_CAP,
			&outlen, 25, &b);
	TASK_CHECK(r == LIBDEFLATE_SUCCESS);
	TASK_CHECK(b.used == 25);
	TASK_CHECK(outlen == 21);
	TASK_CHECK(!memcmp(out, g_v[4].plain, 21));

	/* Limit 0 rejects at the block header for every vector. */
	{
		unsigned vi;
		for (vi = 0; vi < 5; vi++) {
			memset(out, T_CANARY, T_OUT_CAP);
			r = budget_call(d, g_v[vi].data, g_v[vi].total_len,
					out, T_OUT_CAP, &outlen, 0, &b);
			TASK_CHECK(r == LIBDEFLATE_BUDGET_EXHAUSTED);
			TASK_CHECK(b.used == 0);
			TASK_CHECK(b.phase ==
				   LIBDEFLATE_BUDGET_PHASE_BLOCK_HEADER);
			TASK_CHECK(b.output_prefix == 0);
			TASK_CHECK(canary_tail_intact(out, T_OUT_CAP, 0));
		}
	}

	/* One decompressor instance, mixed abort/legacy/budget calls: the
	 * ledger is reset per call and never accumulates. */
	{
		int k;
		for (k = 0; k < 3; k++) {
			r = budget_call(d, g_v[4].data, g_v[4].total_len, out,
					T_OUT_CAP, &outlen, 3, &b);
			TASK_CHECK(r == LIBDEFLATE_BUDGET_EXHAUSTED);
			TASK_CHECK(b.used == 3);
			TASK_CHECK(b.phase ==
				   LIBDEFLATE_BUDGET_PHASE_MATCH_GROUP);
		}
		r = (int)libdeflate_deflate_decompress(d, g_v[0].data,
				g_v[0].total_len, out, T_OUT_CAP, &outlen);
		TASK_CHECK(r == LIBDEFLATE_SUCCESS && outlen == g_v[0].plainlen);
		r = budget_call(d, g_v[4].data, g_v[4].total_len, out,
				T_OUT_CAP, &outlen, UINT64_MAX, &b);
		TASK_CHECK(r == LIBDEFLATE_SUCCESS && b.used == 25);
	}

	free(out);
	libdeflate_free_decompressor(d);
	return 0;
}

/* Tight output buffer for the stored vector: the one-unit-short stop happens
 * at the final stored byte, so the last output position must keep its
 * pre-call canary contents. */
static int case_boundary_tight_output(void)
{
	struct libdeflate_decompressor *d = libdeflate_alloc_decompressor();
	struct ref_model ref;
	struct libdeflate_work_budget b;
	unsigned char *out;
	size_t outlen;
	int r;

	build_all_vectors();
	TASK_CHECK(d != NULL);
	TASK_CHECK(ref_parse(g_v[0].data, g_v[0].stream_len, &ref));
	TASK_CHECK(ref.ok);
	TASK_CHECK(ref.nev == 9);	/* 2 block headers + 7 stored bytes */

	out = malloc(g_v[0].plainlen);
	TASK_CHECK(out != NULL);
	memset(out, T_CANARY, g_v[0].plainlen);

	/* T-1 = 8: charges are header1(1), header2(2), six stored bytes
	 * (events 3..8); the 9th event is the 7th stored byte and is
	 * rejected before writing it. */
	r = budget_call(d, g_v[0].data, g_v[0].total_len, out,
			g_v[0].plainlen, &outlen, 8, &b);
	TASK_CHECK(r == LIBDEFLATE_BUDGET_EXHAUSTED);
	TASK_CHECK(b.used == 8);
	TASK_CHECK(b.phase == LIBDEFLATE_BUDGET_PHASE_OUTPUT_BYTE);
	TASK_CHECK(b.output_prefix == 6);
	TASK_CHECK(!memcmp(out, g_v[0].plain, 6));
	TASK_CHECK(out[6] == T_CANARY);	/* unpaid position untouched */

	/* With limit 9 the full 7 bytes fit and the call succeeds even though
	 * the buffer is exactly the plaintext size. */
	memset(out, T_CANARY, g_v[0].plainlen);
	r = budget_call(d, g_v[0].data, g_v[0].total_len, out,
			g_v[0].plainlen, &outlen, 9, &b);
	TASK_CHECK(r == LIBDEFLATE_SUCCESS);
	TASK_CHECK(b.used == 9);
	TASK_CHECK(outlen == 7);
	TASK_CHECK(!memcmp(out, g_v[0].plain, 7));

	free(out);
	libdeflate_free_decompressor(d);
	return 0;
}

/* Corrupted/truncated inputs and wrapper checksum failures must keep their
 * original failure category even with a large budget; the budget entry must
 * never turn them into success, and its outcome must match the legacy entry. */
static int case_boundary_errors(void)
{
	struct libdeflate_decompressor *d = libdeflate_alloc_decompressor();
	unsigned char *inbuf = malloc(2048);
	unsigned char *out = malloc(T_OUT_CAP);
	unsigned char zw[1200], gw[1400];
	size_t zlen, glen;
	struct libdeflate_work_budget b;
	unsigned vi;

	TASK_CHECK(d && inbuf && out);
	build_all_vectors();

	/* Truncated raw streams: generous budget must agree with the legacy
	 * entry and must not succeed. */
	for (vi = 0; vi < 5; vi++) {
		size_t slen = g_v[vi].stream_len;
		size_t cut = slen > 2 ? slen - 1 : 1;
		size_t oldlen = 0, blen = 0;
		int rold, rbud;

		memcpy(inbuf, g_v[vi].data, cut);
		memset(out, 0, T_OUT_CAP);
		rold = (int)libdeflate_deflate_decompress(d, inbuf, cut, out,
							T_OUT_CAP, &oldlen);
		rbud = budget_call(d, inbuf, cut, out, T_OUT_CAP, &blen,
				   UINT64_MAX, &b);
		TASK_CHECK(rbud == rold);
		TASK_CHECK(rbud != LIBDEFLATE_SUCCESS);

		/* A tiny budget stops at the header instead. */
		rbud = budget_call(d, inbuf, cut, out, T_OUT_CAP, &blen, 0, &b);
		TASK_CHECK(rbud == LIBDEFLATE_BUDGET_EXHAUSTED);
	}

	/* Half-length truncation of each vector as well. */
	for (vi = 0; vi < 5; vi++) {
		size_t cut = g_v[vi].stream_len / 2;
		size_t oldlen = 0, blen = 0;
		int rold, rbud;
		if (cut == 0)
			cut = 1;
		memcpy(inbuf, g_v[vi].data, cut);
		rold = (int)libdeflate_deflate_decompress(d, inbuf, cut, out,
							T_OUT_CAP, &oldlen);
		rbud = budget_call(d, inbuf, cut, out, T_OUT_CAP, &blen,
				   UINT64_MAX, &b);
		TASK_CHECK(rbud == rold);
		TASK_CHECK(rbud != LIBDEFLATE_SUCCESS);
	}

	/* Build legal zlib/gzip wrappers around the stored vector and corrupt
	 * their checksums / truncate their footers. */
	zlen = wrap_zlib(g_v[0].data, g_v[0].stream_len,
			 g_v[0].plain, g_v[0].plainlen, zw, sizeof(zw));
	glen = wrap_gzip(g_v[0].data, g_v[0].stream_len,
			 g_v[0].plain, g_v[0].plainlen, gw, sizeof(gw));
	TASK_CHECK(zlen > 6 && glen > 18);

	/* Sanity: the wrapped vectors are legal via the legacy APIs. */
	{
		size_t n = 0;
		TASK_CHECK(libdeflate_zlib_decompress(d, zw, zlen, out,
					T_OUT_CAP, &n) == LIBDEFLATE_SUCCESS);
		TASK_CHECK(n == g_v[0].plainlen);
		n = 0;
		TASK_CHECK(libdeflate_gzip_decompress(d, gw, glen, out,
					T_OUT_CAP, &n) == LIBDEFLATE_SUCCESS);
		TASK_CHECK(n == g_v[0].plainlen);
	}

	/* Corrupt the zlib Adler footer.  Pass a real output-length pointer
	 * so the wrapper verifies the checksum over the actual payload rather
	 * than the full (oversized) output buffer. */
	b.limit = UINT64_MAX;
	{
		size_t wn = 0;
		zw[zlen - 1] ^= 0xFF;
		TASK_CHECK(libdeflate_zlib_decompress_budget(d, zw, zlen, out,
					T_OUT_CAP, &wn, &b) == LIBDEFLATE_BAD_DATA);
		zw[zlen - 1] ^= 0xFF;	/* restore */
	}

	/* Corrupt the gzip CRC footer. */
	{
		size_t wn = 0;
		gw[glen - 8] ^= 0xFF;	/* first CRC byte */
		TASK_CHECK(libdeflate_gzip_decompress_budget(d, gw, glen, out,
					T_OUT_CAP, &wn, &b) == LIBDEFLATE_BAD_DATA);
		gw[glen - 8] ^= 0xFF;
	}

	/* Flip a payload bit in the gzip member: the CRC/ISIZE checks must
	 * still reject it under a large budget. */
	{
		size_t wn = 0;
		gw[10] ^= 0x01;
		TASK_CHECK(libdeflate_gzip_decompress_budget(d, gw, glen, out,
					T_OUT_CAP, &wn, &b) == LIBDEFLATE_BAD_DATA);
		gw[10] ^= 0x01;
	}

	/* Truncate the wrapper footers: both legacy and budget reject. */
	TASK_CHECK(libdeflate_zlib_decompress(d, zw, zlen - 3, out,
				T_OUT_CAP, NULL) != LIBDEFLATE_SUCCESS);
	TASK_CHECK(libdeflate_zlib_decompress_budget(d, zw, zlen - 3, out,
				T_OUT_CAP, NULL, &b) != LIBDEFLATE_SUCCESS);
	TASK_CHECK(libdeflate_gzip_decompress(d, gw, glen - 3, out,
				T_OUT_CAP, NULL) != LIBDEFLATE_SUCCESS);
	TASK_CHECK(libdeflate_gzip_decompress_budget(d, gw, glen - 3, out,
				T_OUT_CAP, NULL, &b) != LIBDEFLATE_SUCCESS);

	free(inbuf);
	free(out);
	libdeflate_free_decompressor(d);
	return 0;
}

/* ==========================================================================
 *                          Case: compatibility group
 * ========================================================================== */

/* Wrapper builders (prototypes near the top of the file). */

static size_t wrap_zlib(const unsigned char *raw, size_t rawlen,
			const unsigned char *plain, size_t plen,
			unsigned char *out, size_t cap)
{
	unsigned char *p = out;
	uint32_t adler;
	if (cap < 2 + rawlen + 4)
		return 0;
	/* CMF=0x78 (CM=8, CINFO=7), FLG=0x9c: (0x789c % 31) == 0. */
	*p++ = 0x78;
	*p++ = 0x9c;
	memcpy(p, raw, rawlen);
	p += rawlen;
	adler = libdeflate_adler32(1, plain, plen);
	*p++ = (unsigned char)(adler >> 24);
	*p++ = (unsigned char)(adler >> 16);
	*p++ = (unsigned char)(adler >> 8);
	*p++ = (unsigned char)adler;
	return (size_t)(p - out);
}

static size_t wrap_gzip(const unsigned char *raw, size_t rawlen,
			const unsigned char *plain, size_t plen,
			unsigned char *out, size_t cap)
{
	unsigned char *p = out;
	uint32_t crc, isize;
	if (cap < 10 + rawlen + 8)
		return 0;
	*p++ = 0x1f;	/* ID1 */
	*p++ = 0x8b;	/* ID2 */
	*p++ = 0x08;	/* CM = deflate */
	*p++ = 0x00;	/* FLG */
	*p++ = 0; *p++ = 0; *p++ = 0; *p++ = 0;	/* MTIME */
	*p++ = 0x00;	/* XFL */
	*p++ = 0xff;	/* OS = unknown */
	memcpy(p, raw, rawlen);
	p += rawlen;
	crc = libdeflate_crc32(0, plain, plen);
	*p++ = (unsigned char)crc;
	*p++ = (unsigned char)(crc >> 8);
	*p++ = (unsigned char)(crc >> 16);
	*p++ = (unsigned char)(crc >> 24);
	isize = (uint32_t)plen;
	*p++ = (unsigned char)isize;
	*p++ = (unsigned char)(isize >> 8);
	*p++ = (unsigned char)(isize >> 16);
	*p++ = (unsigned char)(isize >> 24);
	return (size_t)(p - out);
}

/* zlib/gzip single-member budget entries must report the same DEFLATE
 * billing timeline as the raw vector and preserve wrapper validation. */
static int case_compat_wrappers(void)
{
	struct libdeflate_decompressor *d = libdeflate_alloc_decompressor();
	unsigned char *out = malloc(T_OUT_CAP);
	unsigned char zw[1200], gw[1400];
	struct ref_model ref;
	struct libdeflate_work_budget b;
	unsigned vi;
	int r;

	TASK_CHECK(d && out);
	build_all_vectors();

	for (vi = 0; vi < 5; vi++) {
		const struct vec *v = &g_v[vi];
		size_t zlen = wrap_zlib(v->data, v->stream_len, v->plain,
					v->plainlen, zw, sizeof(zw));
		size_t glen = wrap_gzip(v->data, v->stream_len, v->plain,
					v->plainlen, gw, sizeof(gw));
		size_t outlen;
		size_t Ls[4];
		int li;

		TASK_CHECK(zlen > 6 && glen > 18);
		TASK_CHECK(ref_parse(v->data, v->stream_len, &ref));
		TASK_CHECK(ref.ok);

		Ls[0] = 0;
		Ls[1] = ref.nev / 2;
		Ls[2] = ref.nev - 1;
		Ls[3] = ref.nev;

		for (li = 0; li < 4; li++) {
			size_t L = Ls[li];
			/* zlib budget entry. */
			memset(out, T_CANARY, T_OUT_CAP);
			outlen = 0;
			memset(&b, 0, sizeof(b));
			b.limit = (uint64_t)L;
			r = (int)libdeflate_zlib_decompress_budget(
				d, zw, zlen, out, T_OUT_CAP, &outlen, &b);
			if (L < ref.nev) {
				TASK_CHECK(r == LIBDEFLATE_BUDGET_EXHAUSTED);
				TASK_CHECK(b.used == L);
				TASK_CHECK(b.phase == ref.ev[L].phase);
				TASK_CHECK(b.output_prefix == ref.ev[L].prefix);
				TASK_CHECK(!memcmp(out, v->plain,
						  b.output_prefix));
				TASK_CHECK(canary_tail_intact(out, T_OUT_CAP,
							      b.output_prefix));
			} else {
				TASK_CHECK(r == LIBDEFLATE_SUCCESS);
				TASK_CHECK(b.used == ref.nev);
				TASK_CHECK(outlen == v->plainlen);
				TASK_CHECK(!memcmp(out, v->plain, v->plainlen));
			}

			/* gzip budget entry. */
			memset(out, T_CANARY, T_OUT_CAP);
			outlen = 0;
			memset(&b, 0, sizeof(b));
			b.limit = (uint64_t)L;
			r = (int)libdeflate_gzip_decompress_budget(
				d, gw, glen, out, T_OUT_CAP, &outlen, &b);
			if (L < ref.nev) {
				TASK_CHECK(r == LIBDEFLATE_BUDGET_EXHAUSTED);
				TASK_CHECK(b.used == L);
				TASK_CHECK(b.phase == ref.ev[L].phase);
				TASK_CHECK(b.output_prefix == ref.ev[L].prefix);
				TASK_CHECK(!memcmp(out, v->plain,
						  b.output_prefix));
				TASK_CHECK(canary_tail_intact(out, T_OUT_CAP,
							      b.output_prefix));
			} else {
				TASK_CHECK(r == LIBDEFLATE_SUCCESS);
				TASK_CHECK(b.used == ref.nev);
				TASK_CHECK(outlen == v->plainlen);
				TASK_CHECK(!memcmp(out, v->plain, v->plainlen));
			}
		}

		/* Unlimited wrapper budget agrees with the legacy wrapper. */
		{
			size_t nlegacy = 0, nbudget = 0;
			TASK_CHECK(libdeflate_zlib_decompress(d, zw, zlen, out,
					T_OUT_CAP, &nlegacy) == LIBDEFLATE_SUCCESS);
			TASK_CHECK(libdeflate_zlib_decompress_budget(d, zw, zlen,
					out, T_OUT_CAP, &nbudget, &b) ==
				   LIBDEFLATE_SUCCESS);
			TASK_CHECK(nlegacy == nbudget &&
				   nbudget == v->plainlen);
			TASK_CHECK(libdeflate_gzip_decompress(d, gw, glen, out,
					T_OUT_CAP, &nlegacy) == LIBDEFLATE_SUCCESS);
			TASK_CHECK(libdeflate_gzip_decompress_budget(d, gw, glen,
					out, T_OUT_CAP, &nbudget, &b) ==
				   LIBDEFLATE_SUCCESS);
			TASK_CHECK(nlegacy == nbudget &&
				   nbudget == v->plainlen);
		}
	}

	free(out);
	libdeflate_free_decompressor(d);
	return 0;
}

/*
 * Force the generic template instantiation via the test hook and compare
 * classification, counts, phase, prefix and output against the platform
 * dispatched optimized kernel for the same inputs and budgets.  On this
 * arm64 review build the default kernel is the NEON instantiation; on x86
 * it is the BMI2/SSSE3 instantiation when available.
 */
static int case_compat_dispatch(void)
{
	struct libdeflate_decompressor *d_opt = libdeflate_alloc_decompressor();
	struct libdeflate_decompressor *d_gen = libdeflate_alloc_decompressor();
	unsigned char *out_opt = malloc(T_OUT_CAP);
	unsigned char *out_gen = malloc(T_OUT_CAP);
	struct ref_model ref;
	struct libdeflate_work_budget bo, bg;
	unsigned vi;
	int restore_ok = 1;

	TASK_CHECK(d_opt && d_gen && out_opt && out_gen);
	build_all_vectors();

	/* Default dispatch: whatever the platform selected. */
	for (vi = 0; vi < 5; vi++) {
		const struct vec *v = &g_v[vi];
		size_t Ls[5];
		int li;
		TASK_CHECK(ref_parse(v->data, v->stream_len, &ref));
		TASK_CHECK(ref.ok);
		Ls[0] = 0;
		Ls[1] = 1;
		Ls[2] = ref.nev / 2;
		Ls[3] = ref.nev - 1;
		Ls[4] = ref.nev;
		for (li = 0; li < 5; li++) {
			size_t L = Ls[li];
			size_t n = 0;
			int ro;
			memset(out_opt, T_CANARY, T_OUT_CAP);
			ro = budget_call(d_opt, v->data, v->total_len,
					 out_opt, T_OUT_CAP, &n,
					 (uint64_t)L, &bo);
			/* Stash the reference-independent expectation too. */
			TASK_CHECK(ro == (L < ref.nev ?
					  LIBDEFLATE_BUDGET_EXHAUSTED :
					  LIBDEFLATE_SUCCESS));
			if (L < ref.nev) {
				TASK_CHECK(bo.used == L);
				TASK_CHECK(bo.phase == ref.ev[L].phase);
				TASK_CHECK(bo.output_prefix ==
					   ref.ev[L].prefix);
			} else {
				TASK_CHECK(bo.used == ref.nev);
			}
		}
	}

	/* Switch the global dispatch to the generic instantiation. */
	libdeflate_test_force_generic_decompressor(1);
	for (vi = 0; vi < 5; vi++) {
		const struct vec *v = &g_v[vi];
		size_t Ls[5];
		int li;
		TASK_CHECK(ref_parse(v->data, v->stream_len, &ref));
		TASK_CHECK(ref.ok);
		Ls[0] = 0;
		Ls[1] = 1;
		Ls[2] = ref.nev / 2;
		Ls[3] = ref.nev - 1;
		Ls[4] = ref.nev;
		for (li = 0; li < 5; li++) {
			size_t L = Ls[li];
			size_t n = 0;
			int rg;
			memset(out_gen, T_CANARY, T_OUT_CAP);
			rg = budget_call(d_gen, v->data, v->total_len,
					 out_gen, T_OUT_CAP, &n,
					 (uint64_t)L, &bg);
			TASK_CHECK(rg == (L < ref.nev ?
					  LIBDEFLATE_BUDGET_EXHAUSTED :
					  LIBDEFLATE_SUCCESS));
			TASK_CHECK(bg.used == (L < ref.nev ? L : ref.nev));
			TASK_CHECK(bg.phase ==
				   (L < ref.nev ? ref.ev[L].phase
						: ref.ev[ref.nev - 1].phase));
			TASK_CHECK(bg.output_prefix ==
				   (L < ref.nev ? ref.ev[L].prefix
						: v->plainlen));
			/* Compare against the optimized run at the same limit
			 * by re-running the optimized side into a fresh buffer
			 * (the hook is global now, so use the ex core via the
			 * already-cached? Instead compare with the values
			 * captured below in the second pass). */
		}
	}

	/* Restore platform dispatch and do a direct side-by-side replay for
	 * every vector/limit, comparing the two kernels' reports and outputs. */
	libdeflate_test_force_generic_decompressor(0);
	for (vi = 0; vi < 5; vi++) {
		const struct vec *v = &g_v[vi];
		size_t Ls[5];
		int li;
		TASK_CHECK(ref_parse(v->data, v->stream_len, &ref));
		TASK_CHECK(ref.ok);
		Ls[0] = 0;
		Ls[1] = 1;
		Ls[2] = ref.nev / 2;
		Ls[3] = ref.nev - 1;
		Ls[4] = ref.nev;
		for (li = 0; li < 5; li++) {
			size_t L = Ls[li];
			size_t no = 0, ng = 0;
			int ro, rg;

			memset(out_opt, T_CANARY, T_OUT_CAP);
			ro = budget_call(d_opt, v->data, v->total_len,
					 out_opt, T_OUT_CAP, &no,
					 (uint64_t)L, &bo);

			libdeflate_test_force_generic_decompressor(1);
			memset(out_gen, T_CANARY, T_OUT_CAP);
			rg = budget_call(d_gen, v->data, v->total_len,
					 out_gen, T_OUT_CAP, &ng,
					 (uint64_t)L, &bg);
			libdeflate_test_force_generic_decompressor(0);

			TASK_CHECK(ro == rg);
			TASK_CHECK(bo.used == bg.used);
			TASK_CHECK(bo.phase == bg.phase);
			TASK_CHECK(bo.output_prefix == bg.output_prefix);
			TASK_CHECK(no == ng ||
				   ro == LIBDEFLATE_BUDGET_EXHAUSTED);
			TASK_CHECK(!memcmp(out_opt, out_gen, T_OUT_CAP));
		}
	}

	/* Restored dispatch still serves the legacy entry normally. */
	{
		size_t n = 0;
		restore_ok = (libdeflate_deflate_decompress(
			d_opt, g_v[4].data, g_v[4].total_len, out_opt,
			T_OUT_CAP, &n) == LIBDEFLATE_SUCCESS && n == 21);
		TASK_CHECK(restore_ok);
	}

	free(out_opt);
	free(out_gen);
	libdeflate_free_decompressor(d_opt);
	libdeflate_free_decompressor(d_gen);
	return 0;
}

/* ==========================================================================
 *                         Case registration (driver.c main)
 * ========================================================================== */

const struct task_case task_cases[] = {
	{ "normal", "stored_block_phased_reference",
	  case_normal_stored },
	{ "normal", "fixed_block_phased_reference",
	  case_normal_fixed },
	{ "normal", "dynamic_block_phased_reference",
	  case_normal_dynamic },
	{ "normal", "two_literal_combo_phased_reference",
	  case_normal_two_literals },
	{ "normal", "library_generated_ordinary_data",
	  case_normal_generated },

	{ "boundary", "overlapping_match_exact_one_short",
	  case_boundary_overlap },
	{ "boundary", "tight_output_unpaid_byte_preserved",
	  case_boundary_tight_output },
	{ "boundary", "truncation_and_checksum_failures",
	  case_boundary_errors },

	{ "compatibility", "zlib_gzip_single_member_budget",
	  case_compat_wrappers },
	{ "compatibility", "generic_vs_platform_optimized_kernel",
	  case_compat_dispatch },
};

const size_t task_case_count =
	sizeof(task_cases) / sizeof(task_cases[0]);
