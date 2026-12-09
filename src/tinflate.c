/*
 * uzlib  -  tiny deflate/inflate library (deflate, gzip, zlib)
 *
 * Copyright (c) 2003 by Joergen Ibsen / Jibz
 * All Rights Reserved
 * http://www.ibsensoftware.com/
 *
 * Copyright (c) 2014-2018 by Paul Sokolovsky
 *
 * This software is provided 'as-is', without any express
 * or implied warranty.  In no event will the authors be
 * held liable for any damages arising from the use of
 * this software.
 *
 * Permission is granted to anyone to use this software
 * for any purpose, including commercial applications,
 * and to alter it and redistribute it freely, subject to
 * the following restrictions:
 *
 * 1. The origin of this software must not be
 *    misrepresented; you must not claim that you
 *    wrote the original software. If you use this
 *    software in a product, an acknowledgment in
 *    the product documentation would be appreciated
 *    but is not required.
 *
 * 2. Altered source versions must be plainly marked
 *    as such, and must not be misrepresented as
 *    being the original software.
 *
 * 3. This notice may not be removed or altered from
 *    any source distribution.
 */

#include <assert.h>
#include <string.h>
#include "tinf.h"

#define UZLIB_DUMP_ARRAY(heading, arr, size) \
    { \
        printf("%s", heading); \
        for (int i = 0; i < size; ++i) { \
            printf(" %d", (arr)[i]); \
        } \
        printf("\n"); \
    }

uint32_t tinf_get_le_uint32(TINF_DATA *d);
uint32_t tinf_get_be_uint32(TINF_DATA *d);

/* --------------------------------------------------- *
 * -- uninitialized global data (static structures) -- *
 * --------------------------------------------------- */

#ifdef RUNTIME_BITS_TABLES

/* extra bits and base tables for length codes */
unsigned char length_bits[30];
unsigned short length_base[30];

/* extra bits and base tables for distance codes */
unsigned char dist_bits[30];
unsigned short dist_base[30];

#else

const unsigned char length_bits[30] = {
   0, 0, 0, 0, 0, 0, 0, 0,
   1, 1, 1, 1, 2, 2, 2, 2,
   3, 3, 3, 3, 4, 4, 4, 4,
   5, 5, 5, 5
};
const unsigned short length_base[30] = {
   3, 4, 5, 6, 7, 8, 9, 10,
   11, 13, 15, 17, 19, 23, 27, 31,
   35, 43, 51, 59, 67, 83, 99, 115,
   131, 163, 195, 227, 258
};

const unsigned char dist_bits[30] = {
   0, 0, 0, 0, 1, 1, 2, 2,
   3, 3, 4, 4, 5, 5, 6, 6,
   7, 7, 8, 8, 9, 9, 10, 10,
   11, 11, 12, 12, 13, 13
};
const unsigned short dist_base[30] = {
   1, 2, 3, 4, 5, 7, 9, 13,
   17, 25, 33, 49, 65, 97, 129, 193,
   257, 385, 513, 769, 1025, 1537, 2049, 3073,
   4097, 6145, 8193, 12289, 16385, 24577
};

#endif

/* special ordering of code length codes */
const unsigned char clcidx[] = {
   16, 17, 18, 0, 8, 7, 9, 6,
   10, 5, 11, 4, 12, 3, 13, 2,
   14, 1, 15
};

static void tinf_build_fast_table(TINF_TREE *t);

/* ----------------------- *
 * -- utility functions -- *
 * ----------------------- */

#ifdef RUNTIME_BITS_TABLES
/* build extra bits and base tables */
static void tinf_build_bits_base(unsigned char *bits, unsigned short *base, int delta, int first)
{
   int i, sum;

   /* build bits table */
   for (i = 0; i < delta; ++i) bits[i] = 0;
   for (i = 0; i < 30 - delta; ++i) bits[i + delta] = i / delta;

   /* build base table */
   for (sum = first, i = 0; i < 30; ++i)
   {
      base[i] = sum;
      sum += 1 << bits[i];
   }
}
#endif

/* build the fixed huffman trees */
static void tinf_build_fixed_trees(TINF_TREE *lt, TINF_TREE *dt)
{
   int i;

   /* build fixed length tree */
   for (i = 0; i < 7; ++i) lt->table[i] = 0;

   lt->table[7] = 24;
   lt->table[8] = 152;
   lt->table[9] = 112;

   for (i = 0; i < 24; ++i) lt->trans[i] = 256 + i;
   for (i = 0; i < 144; ++i) lt->trans[24 + i] = i;
   for (i = 0; i < 8; ++i) lt->trans[24 + 144 + i] = 280 + i;
   for (i = 0; i < 112; ++i) lt->trans[24 + 144 + 8 + i] = 144 + i;

   /* build fixed distance tree */
   for (i = 0; i < 5; ++i) dt->table[i] = 0;

   dt->table[5] = 32;

   for (i = 0; i < 32; ++i) dt->trans[i] = i;

   tinf_build_fast_table(lt);
   tinf_build_fast_table(dt);
}

/* Fill the fast decode table by LSB-first canonical decoding of every
   TINF_FAST_BITS-wide pattern. Patterns whose code is longer than
   TINF_FAST_BITS are left zero and handled by the bit-by-bit decoder. */
static void tinf_build_fast_table(TINF_TREE *t)
{
   unsigned int pat;

   memset(t->fast, 0, sizeof(t->fast));

   for (pat = 0; pat < (1u << TINF_FAST_BITS); ++pat) {
      int sum = 0, cur = 0, len = 0, idx;

      do {
         cur = cur * 2 + (int)((pat >> len) & 1u);
         ++len;
         if (len == 16) break;
         sum += t->table[len];
         cur -= t->table[len];
      } while (cur >= 0);

      if (len <= TINF_FAST_BITS) {
         idx = sum + cur;
         if (idx >= 0 && (unsigned int)idx < TINF_ARRAY_SIZE(t->trans)) {
            unsigned int sym = t->trans[idx];
            if (sym < 511u) {
               t->fast[pat] = (unsigned short)(((unsigned int)len << 9) | (sym + 1));
            }
         }
      }
   }
}

/* given an array of code lengths, build a tree.
   Returns TINF_DATA_ERROR if the lengths do not describe a complete,
   valid prefix code (over-subscribed or incomplete), which is what
   zlib rejects as "invalid code -- incomplete set" / bad block type. */
static int tinf_build_tree(TINF_TREE *t, const unsigned char *lengths, unsigned int num)
{
   unsigned short offs[16];
   unsigned int i, sum;

   /* clear code length count table */
   for (i = 0; i < 16; ++i) t->table[i] = 0;

   /* scan symbol lengths, and sum code length counts */
   for (i = 0; i < num; ++i) {
      if (lengths[i] > 15) return TINF_DATA_ERROR;
      t->table[lengths[i]]++;
   }

   /* In the lengths array, 0 means unused code. So, t->table[0] now contains
      number of unused codes. But table's purpose is to contain # of codes of
      particular length, and there're 0 codes of length 0. */
   t->table[0] = 0;

   /* Kraft inequality: a complete prefix code over a binary alphabet uses
      exactly the whole code space. Over-subscribed codes, and incomplete
      codes with more than one symbol, are rejected (this is what zlib
      calls "invalid code -- incomplete set"). A single-symbol code is
      valid at any length 1..15, matching zlib; an empty tree is left
      empty here and fails later only if a symbol is actually decoded. */
   {
      unsigned int code_space = 0, used_symbols = 0;
      for (i = 1; i < 16; ++i) {
         code_space += (unsigned int)t->table[i] << (15 - i);
         used_symbols += t->table[i];
      }
      if (used_symbols >= 2 && code_space != 0x8000U) {
         return TINF_DATA_ERROR;
      }
      if (code_space > 0x8000U) {
         return TINF_DATA_ERROR;
      }
   }

   /* compute offset table for distribution sort */
   for (sum = 0, i = 0; i < 16; ++i)
   {
      offs[i] = sum;
      sum += t->table[i];
   }

   #if UZLIB_CONF_DEBUG_LOG >= 2
   UZLIB_DUMP_ARRAY("codelen offsets:", offs, TINF_ARRAY_SIZE(offs));
   #endif

   /* create code->symbol translation table (symbols sorted by code) */
   for (i = 0; i < num; ++i)
   {
      if (lengths[i]) t->trans[offs[lengths[i]]++] = i;
   }

   tinf_build_fast_table(t);

   return TINF_OK;
}

/* ---------------------- *
 * -- decode functions -- *
 * ---------------------- */

unsigned char uzlib_get_byte(TINF_DATA *d)
{
    /* If end of source buffer is not reached, return next byte from source
       buffer. */
    if (d->source < d->source_limit) {
        return *d->source++;
    }

    /* Otherwise if there's callback and we haven't seen EOF yet, try to
       read next byte using it. (Note: the callback can also update ->source
       and ->source_limit). */
    if (d->readSource && !d->eof) {
        int val = d->readSource(d);
        if (val >= 0) {
            return (unsigned char)val;
        }
    }

    /* Otherwise, we hit EOF (either from ->readSource() or from exhaustion
       of the buffer), and it will be "sticky", i.e. further calls to this
       function will end up here too. */
    d->eof = true;

    return 0;
}

/* Like uzlib_get_byte(), but reports EOF to the caller instead of returning
   a zero byte. Used for framing (gzip/zlib headers and stream trailers),
   where silently reading zeros makes truncated files look valid. */
int tinf_get_byte_check(TINF_DATA *d)
{
    if (d->source < d->source_limit) {
        return *d->source++;
    }
    if (d->readSource && !d->eof) {
        int val = d->readSource(d);
        if (val >= 0) {
            return val;
        }
    }
    d->eof = true;
    return -1;
}

uint32_t tinf_get_le_uint32(TINF_DATA *d)
{
    uint32_t val = 0;
    int i;
    for (i = 4; i--;) {
        val = val >> 8 | ((uint32_t)uzlib_get_byte(d)) << 24;
    }
    return val;
}

uint32_t tinf_get_be_uint32(TINF_DATA *d)
{
    uint32_t val = 0;
    int i;
    for (i = 4; i--;) {
        val = val << 8 | uzlib_get_byte(d);
    }
    return val;
}

/* Read one byte on a byte boundary after the end of a deflate stream.
   The batched bit reservoir may still hold whole bytes that were loaded
   ahead of the final symbols; those must be consumed before falling back
   to the byte-oriented source reader, otherwise the gzip/zlib trailer is
   misread. Returns -1 on EOF. */
static int tinf_get_aligned_byte(TINF_DATA *d)
{
    /* discard padding bits left in the current partially consumed byte */
    unsigned int rem = d->bitcount & 7u;

    d->tag >>= rem;
    d->bitcount -= rem;

    if (d->bitcount >= 8) {
        int b = (int)(d->tag & 0xffu);
        d->tag >>= 8;
        d->bitcount -= 8;
        return b;
    }

    /* nothing usable left in the reservoir; future reads are byte-wise */
    d->tag = 0;
    d->bitcount = 0;
    return tinf_get_byte_check(d);
}

static int tinf_get_aligned_le32(TINF_DATA *d, uint32_t *out)
{
    uint32_t val = 0;
    int i;
    for (i = 4; i--;) {
        int b = tinf_get_aligned_byte(d);
        if (b < 0) return TINF_DATA_ERROR;
        val = val >> 8 | ((uint32_t)b << 24);
    }
    *out = val;
    return TINF_OK;
}

static int tinf_get_aligned_be32(TINF_DATA *d, uint32_t *out)
{
    uint32_t val = 0;
    int i;
    for (i = 4; i--;) {
        int b = tinf_get_aligned_byte(d);
        if (b < 0) return TINF_DATA_ERROR;
        val = (val << 8) | (uint32_t)b;
    }
    *out = val;
    return TINF_OK;
}

/* Make sure at least n (n <= 25) valid bits are accumulated in the
   LSB-first bit reservoir. Returns TINF_DATA_ERROR on premature EOF. */
static inline int tinf_ensure_bits(TINF_DATA *d, unsigned int n)
{
    while (d->bitcount < n) {
        int b = tinf_get_byte_check(d);
        if (b < 0) return TINF_DATA_ERROR;
        d->tag |= (unsigned int)b << d->bitcount;
        d->bitcount += 8;
    }
    return TINF_OK;
}

/* get one bit from source stream.
   Returns TINF_DATA_ERROR on EOF instead of fabricating zero bits. */
static inline int tinf_getbit(TINF_DATA *d)
{
   int bit;

   /* check if tag is empty */
   if (d->bitcount == 0)
   {
      int b = tinf_get_byte_check(d);
      if (b < 0) return TINF_DATA_ERROR;
      /* load next tag */
      d->tag = (unsigned int)b;
      d->bitcount = 8;
   }

   /* shift bit out of tag */
   bit = d->tag & 0x01;
   d->tag >>= 1;
   d->bitcount--;

   return bit;
}

/* read a num bit value from a stream and add base */
static inline int tinf_read_bits(TINF_DATA *d, int num, int base)
{
   unsigned int val = 0;

   /* read num bits */
   if (num)
   {
      if (tinf_ensure_bits(d, (unsigned int)num) != TINF_OK) {
         return TINF_DATA_ERROR;
      }
      val = d->tag & ((1u << num) - 1u);
      d->tag >>= num;
      d->bitcount -= num;
   }

   return (int)val + base;
}

/* given a data stream and a tree, decode a symbol.
   Negative return values are error codes (TINF_DATA_ERROR); valid symbols
   are always non-negative, so callers can test with `if (sym < 0)`. */
static inline int tinf_decode_symbol(TINF_DATA *d, TINF_TREE *t)
{
   /* fast path: one table lookup for codes no longer than TINF_FAST_BITS.
      If 10 bits cannot be accumulated (near a stream end) fall through to
      the bit-by-bit decoder, which handles codes in the remaining bits. */
   if (tinf_ensure_bits(d, TINF_FAST_BITS) == TINF_OK) {
      unsigned int entry = t->fast[d->tag & ((1u << TINF_FAST_BITS) - 1u)];
      if (entry) {
         unsigned int len = entry >> 9;
         d->tag >>= len;
         d->bitcount -= len;
         return (int)((entry & 0x1ff) - 1u);
      }
   }

   {
      int sum = 0, cur = 0, len = 0;

      /* get more bits while code value is above sum */
      do {
         int bit = tinf_getbit(d);
         if (bit < 0) return TINF_DATA_ERROR;

         cur = 2*cur + bit;

         if (++len == TINF_ARRAY_SIZE(t->table)) {
            return TINF_DATA_ERROR;
         }

         sum += t->table[len];
         cur -= t->table[len];

      } while (cur >= 0);

      sum += cur;
      if (sum < 0 || (unsigned int)sum >= TINF_ARRAY_SIZE(t->trans)) {
         return TINF_DATA_ERROR;
      }

      return t->trans[sum];
   }
}

/* given a data stream, decode dynamic trees from it */
static int tinf_decode_trees(TINF_DATA *d, TINF_TREE *lt, TINF_TREE *dt)
{
   /* code lengths for 288 literal/len symbols and 32 dist symbols */
   unsigned char lengths[288+32];
   unsigned int hlit, hdist, hclen, hlimit;
   unsigned int i, num, length;
   int res, val;

   /* get 5 bits HLIT (257-286) */
   val = tinf_read_bits(d, 5, 257);
   if (val < 0) return TINF_DATA_ERROR;
   hlit = (unsigned int)val;

   /* get 5 bits HDIST (1-32) */
   val = tinf_read_bits(d, 5, 1);
   if (val < 0) return TINF_DATA_ERROR;
   hdist = (unsigned int)val;

   /* get 4 bits HCLEN (4-19) */
   val = tinf_read_bits(d, 4, 4);
   if (val < 0) return TINF_DATA_ERROR;
   hclen = (unsigned int)val;

   /* RFC1951: HLIT in 257..286, HDIST in 1..32, HCLEN in 4..19. The
      additions above cannot overflow these bounds, but check the results
      against the translation table sizes anyway. */
   if (hlit > 286 || hdist > 32 || hclen > 19) return TINF_DATA_ERROR;

   for (i = 0; i < 19; ++i) lengths[i] = 0;

   /* read code lengths for code length alphabet */
   for (i = 0; i < hclen; ++i)
   {
      /* get 3 bits code length (0-7) */
      int clen = tinf_read_bits(d, 3, 0);
      if (clen < 0) return TINF_DATA_ERROR;

      lengths[clcidx[i]] = (unsigned char)clen;
   }

   /* build code length tree, temporarily use length tree */
   res = tinf_build_tree(lt, lengths, 19);
   if (res != TINF_OK) return res;

   /* decode code lengths for the dynamic trees */
   hlimit = hlit + hdist;
   for (num = 0; num < hlimit; )
   {
      int sym = tinf_decode_symbol(d, lt);
      unsigned char fill_value = 0;
      int lbits, lbase = 3;

      /* error decoding */
      if (sym < 0) return sym;

      switch (sym)
      {
      case 16:
         /* copy previous code length 3-6 times (read 2 bits) */
         if (num == 0) return TINF_DATA_ERROR;
         fill_value = lengths[num - 1];
         lbits = 2;
         break;
      case 17:
         /* repeat code length 0 for 3-10 times (read 3 bits) */
         lbits = 3;
         break;
      case 18:
         /* repeat code length 0 for 11-138 times (read 7 bits) */
         lbits = 7;
         lbase = 11;
         break;
      default:
         /* values 0-15 represent the actual code lengths */
         if (sym > 15) return TINF_DATA_ERROR;
         lengths[num++] = (unsigned char)sym;
         /* continue the for loop */
         continue;
      }

      /* special code length 16-18 are handled here */
      {
         int lval = tinf_read_bits(d, lbits, lbase);
         if (lval < 0) return TINF_DATA_ERROR;
         length = (unsigned int)lval;
      }
      if (num + length > hlimit) return TINF_DATA_ERROR;
      for (; length; --length)
      {
         lengths[num++] = fill_value;
      }
   }

   #if UZLIB_CONF_DEBUG_LOG >= 2
   printf("lit code lengths (%d):", hlit);
   UZLIB_DUMP_ARRAY("", lengths, hlit);
   printf("dist code lengths (%d):", hdist);
   UZLIB_DUMP_ARRAY("", lengths + hlit, hdist);
   #endif

   /* Check that there's an "end of block" symbol in the literal tree. */
   if (lengths[256] == 0) {
      return TINF_DATA_ERROR;
   }

   /* build dynamic trees */
   res = tinf_build_tree(lt, lengths, hlit);
   if (res != TINF_OK) return res;
   res = tinf_build_tree(dt, lengths + hlit, hdist);
   if (res != TINF_OK) return res;

   return TINF_OK;
}

/* ----------------------------- *
 * -- block inflate functions -- *
 * ----------------------------- */

/* Emit one byte into the destination buffer and the sliding dictionary.
   Returns TINF_OK on success and TINF_DATA_ERROR when the destination
   buffer is full (caller drains it and retries). */
static inline int tinf_put_byte(TINF_DATA *d, unsigned char c)
{
    if (d->dest >= d->dest_limit) return TINF_DATA_ERROR;
    *d->dest++ = c;
    d->total_out++;
    if (d->dict_ring) {
        d->dict_ring[d->dict_idx++] = c;
        if (d->dict_idx == d->dict_size) d->dict_idx = 0;
    }
    return TINF_OK;
}

/* given a stream and two trees, inflate next chunk of output (a byte or more) */
static int tinf_inflate_block_data(TINF_DATA *d, TINF_TREE *lt, TINF_TREE *dt)
{
    if (d->curlen == 0) {
        unsigned int offs;
        int dist;
        int sym;

        /* no room for even one output byte: ask the caller to drain */
        if (d->dest >= d->dest_limit) return TINF_OK;

        sym = tinf_decode_symbol(d, lt);

        if (sym < 0) return sym;

        /* literal byte */
        if (sym < 256) {
            return tinf_put_byte(d, (unsigned char)sym);
        }

        /* end of block */
        if (sym == 256) {
            return TINF_DONE;
        }

        /* substring from sliding dictionary */
        sym -= 257;
        if (sym < 0 || sym >= 29) {
            return TINF_DATA_ERROR;
        }

        /* possibly get more bits from length code */
        {
            int lval = tinf_read_bits(d, length_bits[sym], length_base[sym]);
            if (lval < 0) return TINF_DATA_ERROR;
            d->curlen = (unsigned int)lval;
        }

        dist = tinf_decode_symbol(d, dt);
        if (dist < 0 || dist >= 30) {
            return TINF_DATA_ERROR;
        }

        /* possibly get more bits from distance code */
        {
            int dval = tinf_read_bits(d, dist_bits[dist], dist_base[dist]);
            if (dval < 0) return TINF_DATA_ERROR;
            offs = (unsigned int)dval;
        }

        /* calculate and validate actual LZ offset to use */
        if (d->dict_ring) {
            if (offs == 0 || offs > d->dict_size || offs > d->total_out) {
                /* distance pointing before the start of the stream, or
                   beyond the 32 KiB window, is invalid */
                return TINF_DATA_ERROR;
            }

            d->lzOff = (int)d->dict_idx - (int)offs;
            if (d->lzOff < 0) {
                d->lzOff += (int)d->dict_size;
            }
        } else {
            /* catch trying to point before the start of dest buffer */
            if (offs > d->total_out) {
                return TINF_DATA_ERROR;
            }
            d->lzOff = -(int)offs;
        }
    }

    /* copy bytes from the dictionary substring */
    if (d->dict_ring) {
        /* copy as much as the remaining match and the free dest space allow */
        unsigned int room = (unsigned int)(d->dest_limit - d->dest);
        unsigned int n = d->curlen < room ? d->curlen : room;
        unsigned int k;

        if (n == 0) return TINF_OK; /* dest buffer full; retry after drain */

        for (k = 0; k < n; ++k) {
            unsigned char c = d->dict_ring[d->lzOff];
            *d->dest++ = c;
            d->dict_ring[d->dict_idx++] = c;
            if (d->dict_idx == d->dict_size) d->dict_idx = 0;
            if ((unsigned int)++d->lzOff == d->dict_size) d->lzOff = 0;
        }
        d->total_out += n;
        d->curlen -= n;
    } else {
        #if UZLIB_CONF_USE_MEMCPY
        /* copy as much as possible, in one memcpy() call */
        unsigned int to_copy = d->curlen, dest_len = d->dest_limit - d->dest;
        if (to_copy > dest_len) {
            to_copy = dest_len;
        }
        if (to_copy == 0) return TINF_OK; /* dest buffer full; retry after drain */
        memcpy(d->dest, d->dest + d->lzOff, to_copy);
        d->dest += to_copy;
        d->total_out += to_copy;
        d->curlen -= to_copy;
        #else
        if (d->dest >= d->dest_limit) return TINF_OK; /* drain and retry */
        tinf_put_byte(d, d->dest[d->lzOff]);
        d->curlen--;
        #endif
    }
    return TINF_OK;
}

/* inflate next byte from uncompressed block of data */
static int tinf_inflate_uncompressed_block(TINF_DATA *d)
{
    if (d->curlen == 0) {
        int b0, b1, b2, b3;
        unsigned int length, invlength;

        /* get length */
        b0 = tinf_get_byte_check(d);
        b1 = tinf_get_byte_check(d);
        if (b0 < 0 || b1 < 0) return TINF_DATA_ERROR;
        length = (unsigned int)b0 + 256u * (unsigned int)b1;
        /* get one's complement of length */
        b2 = tinf_get_byte_check(d);
        b3 = tinf_get_byte_check(d);
        if (b2 < 0 || b3 < 0) return TINF_DATA_ERROR;
        invlength = (unsigned int)b2 + 256u * (unsigned int)b3;
        /* check length */
        if (length != (~invlength & 0x0000ffff)) return TINF_DATA_ERROR;

        /* increment length to properly return TINF_DONE below, without
           producing data at the same time */
        d->curlen = length + 1;

        /* make sure we start next block on a byte boundary. Clear the
           reservoir as well: padding bits in ->tag would otherwise be
           OR-ed together with the next freshly loaded byte. */
        d->bitcount = 0;
        d->tag = 0;
    }

    if (d->dest >= d->dest_limit) {
        /* buffer full: leave curlen untouched so this byte is read
           again after the caller drains the destination buffer */
        return TINF_OK;
    }

    if (--d->curlen == 0) {
        return TINF_DONE;
    }

    {
        int c = tinf_get_byte_check(d);
        if (c < 0) return TINF_DATA_ERROR;
        return tinf_put_byte(d, (unsigned char)c);
    }
}

/* ---------------------- *
 * -- public functions -- *
 * ---------------------- */

/* initialize global (static) data */
void uzlib_init(void)
{
#ifdef RUNTIME_BITS_TABLES
   /* build extra bits and base tables */
   tinf_build_bits_base(length_bits, length_base, 4, 3);
   tinf_build_bits_base(dist_bits, dist_base, 2, 1);

   /* fix a special case */
   length_bits[28] = 0;
   length_base[28] = 258;
#endif
}

/* initialize decompression structure */
void uzlib_uncompress_init(TINF_DATA *d, void *dict, unsigned int dictLen)
{
   d->eof = 0;
   d->bitcount = 0;
   d->tag = 0;
   d->bfinal = 0;
   d->btype = -1;
   d->dict_size = dictLen;
   d->dict_ring = dict;
   d->dict_idx = 0;
   d->curlen = 0;
   d->lzOff = 0;
   d->checksum = 0;
   d->checksum_type = TINF_CHKSUM_NONE;
   d->total_out = 0;
}

/* inflate next output bytes from compressed stream.
   Produces bytes up to d->dest_limit. Returns TINF_OK while more data may
   follow, TINF_DONE at the end of the final deflate block, or a negative
   TINF_* error code. Truncated or malformed streams always yield an error,
   never a silent EOF filled with zero bits. */
int uzlib_uncompress(TINF_DATA *d)
{
    do {
        int res;

        /* start a new block */
        if (d->btype == -1) {
            int old_btype;
            int bfinal_bit, btype_val;
next_blk:
            old_btype = d->btype;
            /* read final block flag */
            bfinal_bit = tinf_getbit(d);
            if (bfinal_bit < 0) return TINF_DATA_ERROR;
            d->bfinal = bfinal_bit;
            /* read block type (2 bits) */
            btype_val = tinf_read_bits(d, 2, 0);
            if (btype_val < 0) return TINF_DATA_ERROR;
            d->btype = btype_val;

            #if UZLIB_CONF_DEBUG_LOG >= 1
            printf("Started new block: type=%d final=%d\n", d->btype, d->bfinal);
            #endif

            if (d->btype == 1 && old_btype != 1) {
                /* build fixed huffman trees */
                tinf_build_fixed_trees(&d->ltree, &d->dtree);
            } else if (d->btype == 2) {
                /* decode trees from stream */
                res = tinf_decode_trees(d, &d->ltree, &d->dtree);
                if (res != TINF_OK) {
                    return res;
                }
            } else if (d->btype != 0 && d->btype != 1) {
                /* reserved block type 3 */
                return TINF_DATA_ERROR;
            }
        }

        /* process current block */
        switch (d->btype)
        {
        case 0:
            /* decompress uncompressed block */
            res = tinf_inflate_uncompressed_block(d);
            break;
        case 1:
        case 2:
            /* decompress block with fixed/dynamic huffman trees */
            /* trees were decoded previously, so it's the same routine for both */
            res = tinf_inflate_block_data(d, &d->ltree, &d->dtree);
            break;
        default:
            return TINF_DATA_ERROR;
        }

        if (res == TINF_DONE && !d->bfinal) {
            /* the block has ended (without producing more data), but we
               can't return without data, so start procesing next block */
            d->btype = -1;
            goto next_blk;
        }

        if (res != TINF_OK) {
            return res;
        }

    } while (d->dest < d->dest_limit);

    return TINF_OK;
}

/* inflate next output bytes from compressed stream, updating
   checksum, and at the end of stream, verify it */
int uzlib_uncompress_chksum(TINF_DATA *d)
{
    int res;
    unsigned char *data = d->dest;

    res = uzlib_uncompress(d);

    if (res < 0) return res;

    switch (d->checksum_type) {

    case TINF_CHKSUM_ADLER:
        d->checksum = uzlib_adler32(data, d->dest - data, d->checksum);
        break;

    case TINF_CHKSUM_CRC:
        d->checksum = uzlib_crc32(data, d->dest - data, d->checksum);
        break;
    }

    if (res == TINF_DONE) {
        unsigned int val;

        /* The framing trailer must be fully present; a truncated trailer
           is a data error, not an implicit zero checksum. Trailer bytes
           are taken through the bit reservoir because whole bytes may have
           been buffered there while decoding the final symbols. */
        switch (d->checksum_type) {

        case TINF_CHKSUM_ADLER:
            if (tinf_get_aligned_be32(d, &val) != TINF_OK) return TINF_DATA_ERROR;
            if (d->checksum != val) {
                return TINF_CHKSUM_ERROR;
            }
            break;

        case TINF_CHKSUM_CRC:
            if (tinf_get_aligned_le32(d, &val) != TINF_OK) return TINF_DATA_ERROR;
            if (~d->checksum != val) {
                return TINF_CHKSUM_ERROR;
            }
            /* uncompressed size (modulo 2^32) */
            if (tinf_get_aligned_le32(d, &val) != TINF_OK) return TINF_DATA_ERROR;
            if (val != (d->total_out & 0xffffffffU)) {
                return TINF_CHKSUM_ERROR;
            }
            break;

        default:
            /* raw deflate with no framing checksum: nothing to verify */
            break;
        }
    }

    return res;
}
