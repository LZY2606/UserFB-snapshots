/*
 * libsais16_fast.h - bounded-memory fast paths for short 16-bit strings.
 *
 * This file is included once by src/libsais16.c and provides exact,
 * self-contained implementations of the observable libsais16 semantics
 * for inputs up to LIBSAIS16_FAST_MAX_N code units:
 *
 *   - libsais16_fast_sa: suffix array plus the 65536-entry symbol
 *     frequency table.  The suffix order is the ordinary lexicographic
 *     order of uint16 code units with the end of string smaller than
 *     every code unit (a shorter suffix that is a prefix sorts first),
 *     which is exactly the order produced by the SA-IS core below.
 *   - libsais16_fast_bwt: the BWT string and primary index using the same
 *     convention as libsais16_bwt(): if q is the SA row holding 0, the
 *     returned index is q + 1 and U = [T[n-1]] followed by the predecessor
 *     code units of every SA row except q in SA row order.
 *   - libsais16_fast_unbwt: inverse BWT for that convention, a compact
 *     bounded-memory port of the single-block libsais16_unbwt decode.
 *
 * The algorithms are O(n log n) / O(n + 65536) with small working storage
 * (at most about 152 KiB for the largest supported n), which removes the
 * fixed ~2 MiB bucket allocation and the alphabet-sized setup that dominate
 * the cost for messages of a few dozen to a few thousand code units.
 *
 * On allocation failure every helper returns -2 and the caller falls back
 * to the full implementation, so behavior and return codes are preserved.
 *
 * All symbols here are static and are never exported; the public API in
 * include/libsais16.h is unchanged.
 *
 * SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
 */

#ifndef LIBSAIS16_FAST_H
#define LIBSAIS16_FAST_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define LIBSAIS16_FAST_MAX_N    12288
#define LIBSAIS16_FAST_ALPHABET 65536

/*
 * Exact suffix array and symbol histogram for 2 <= n <= LIBSAIS16_FAST_MAX_N.
 * SA[0..n-1] receives the suffix starts; when freq is non-NULL all 65536
 * entries are written with the per-symbol counts.
 * Returns 0 on success, -2 if temporary memory could not be allocated.
 */
static int32_t libsais16_fast_sa(const uint16_t * T, int32_t * SA, int n, int32_t * freq)
{
    /*
     * Single work block:
     *   int32_t tmp[n]                  : radix / doubling sort destination
     *   uint16_t rk[n]                  : compact rank per suffix start
     *                                     (number of classes <= n <= 12288)
     *   int32_t cnt[max(256, n + 2)]    : counting offsets; the first 256
     *                                     entries serve the byte radix passes
     */
    size_t tmp_bytes = (size_t)n * sizeof(int32_t);
    size_t rk_bytes  = (size_t)n * sizeof(uint16_t);
    int32_t cnt_entries = n + 2 > 256 ? n + 2 : 256;
    size_t cnt_bytes = (size_t)cnt_entries * sizeof(int32_t);

    unsigned char * block = (unsigned char *)malloc(tmp_bytes + rk_bytes + cnt_bytes);
    if (block == NULL) { return -2; }

    int32_t * tmp = (int32_t *)block;
    uint16_t * rk = (uint16_t *)(block + tmp_bytes);
    int32_t * cnt = (int32_t *)(block + tmp_bytes + rk_bytes);

    /* Initial order by the full 16-bit symbol: two stable LSD radix
       passes (low byte then high byte) with 256 counters each. */
    memset(cnt, 0, 256 * sizeof(int32_t));
    for (int i = 0; i < n; ++i) { cnt[T[i] & 0xFF]++; }
    {
        int32_t sum = 0;
        for (int c = 0; c < 256; ++c) { int32_t t = cnt[c]; cnt[c] = sum; sum += t; }
    }
    for (int i = 0; i < n; ++i) { tmp[cnt[T[i] & 0xFF]++] = i; }

    memset(cnt, 0, 256 * sizeof(int32_t));
    for (int j = 0; j < n; ++j) { cnt[T[tmp[j]] >> 8]++; }
    {
        int32_t sum = 0;
        for (int c = 0; c < 256; ++c) { int32_t t = cnt[c]; cnt[c] = sum; sum += t; }
    }
    for (int j = 0; j < n; ++j)
    {
        int i = tmp[j];
        SA[cnt[T[i] >> 8]++] = i;
    }

    /* Compact initial ranks, one class per distinct 16-bit symbol. */
    int32_t classes = 1;
    rk[SA[0]] = 0;
    for (int j = 1; j < n; ++j)
    {
        if (T[SA[j]] != T[SA[j - 1]]) { classes++; }
        rk[SA[j]] = (uint16_t)(classes - 1);
    }

    /* Prefix doubling, two stable counting sorts per round.  The second
       half-key is shifted by one so that 0 marks "past the end": the
       implicit terminator is smaller than every uint16 code unit. */
    for (int32_t k = 1; k < n && classes < n; k <<= 1)
    {
        memset(cnt, 0, (size_t)(classes + 1) * sizeof(int32_t));
        for (int i = 0; i < n; ++i)
        {
            int32_t key = (i + k < n) ? (int32_t)rk[i + k] + 1 : 0;
            cnt[key]++;
        }
        {
            int32_t sum = 0;
            for (int c = 0; c <= classes; ++c) { int32_t t = cnt[c]; cnt[c] = sum; sum += t; }
        }
        for (int i = 0; i < n; ++i)
        {
            int32_t key = (i + k < n) ? (int32_t)rk[i + k] + 1 : 0;
            tmp[cnt[key]++] = i;
        }

        memset(cnt, 0, (size_t)(classes + 1) * sizeof(int32_t));
        for (int j = 0; j < n; ++j) { int i = tmp[j]; cnt[(int32_t)rk[i] + 1]++; }
        {
            int32_t sum = 0;
            for (int c = 0; c <= classes; ++c) { int32_t t = cnt[c]; cnt[c] = sum; sum += t; }
        }
        for (int j = 0; j < n; ++j)
        {
            int i = tmp[j];
            SA[cnt[(int32_t)rk[i] + 1]++] = i;
        }

        /* Re-rank.  The permutation in tmp is dead once SA is built, so
           tmp is reused as the new-rank table indexed by suffix start. */
        int32_t new_classes = 1;
        tmp[SA[0]] = 0;
        for (int j = 1; j < n; ++j)
        {
            int a = SA[j - 1];
            int b = SA[j];
            int32_t a2 = (a + k < n) ? (int32_t)rk[a + k] : -1;
            int32_t b2 = (b + k < n) ? (int32_t)rk[b + k] : -1;
            if (rk[a] != rk[b] || a2 != b2) { new_classes++; }
            tmp[b] = new_classes - 1;
        }
        for (int i = 0; i < n; ++i) { rk[i] = (uint16_t)tmp[i]; }
        classes = new_classes;
    }

    if (freq != NULL)
    {
        memset(freq, 0, (size_t)LIBSAIS16_FAST_ALPHABET * sizeof(int32_t));
        for (int i = 0; i < n; ++i) { freq[T[i]]++; }
    }

    free(block);
    return 0;
}

/*
 * Exact BWT and primary index for 2 <= n <= LIBSAIS16_FAST_MAX_N.
 * SA is the caller's n+1 int32 temporary array (the same role as A in
 * libsais16_bwt); U may alias T.  Returns the primary index in [1,n],
 * or -2 on allocation failure.
 */
static int32_t libsais16_fast_bwt(const uint16_t * T, uint16_t * U, int32_t * SA,
                                  int n, int32_t * freq)
{
    int32_t rc = libsais16_fast_sa(T, SA, n, freq);
    if (rc != 0) { return rc; }

    int q = -1;
    for (int k = 0; k < n; ++k)
    {
        if (SA[k] == 0) { q = k; break; }
    }
    if (q < 0) { return -2; }

    /* Build the result in a private buffer first so U may safely alias T. */
    uint16_t * B = (uint16_t *)malloc((size_t)n * sizeof(uint16_t));
    if (B == NULL) { return -2; }

    /* libsais16_bwt layout: the row q whose suffix starts at 0 is omitted
       from its SA position and its cyclic predecessor T[n-1] is prepended. */
    B[0] = T[n - 1];
    int j = 1;
    for (int k = 0; k < n; ++k)
    {
        if (k == q) { continue; }
        int p = SA[k];
        B[j++] = T[p - 1];
    }

    memcpy(U, B, (size_t)n * sizeof(uint16_t));
    free(B);
    return (int32_t)(q + 1);
}

/*
 * Compact inverse BWT for small n (<= LIBSAIS16_FAST_COMPACT_UNBWT_MAX):
 * same shifted P construction and LF chain as the reference decode, but
 * the 65536-entry tables are replaced by sorted distinct symbols with
 * cumulative boundaries and binary-search resolution.  At these lengths
 * the O(n log D) lookups are far cheaper than touching the alphabet-sized
 * tables; the working set is only a few KiB.  Returns 0 / -2.
 */
static int32_t libsais16_fast_unbwt_compact(const uint16_t * W, uint16_t * Out, int32_t * Pbuf,
                                           int n, const int32_t * freq, int32_t i)
{
    (void)freq;

    int index = i;
    if (index < 1 || index > n) { return -2; }

    /*
     * Work block:
     *   uint16_t S[n]  : sorted copy of W, then compacted distinct symbols
     *   int32_t end[n] : shifted (1-based) exclusive boundary per symbol
     *   int32_t cur[n] : per-symbol placement cursor (start offset)
     * The caller Pbuf (n+1 int32) is borrowed as the u16 radix destination
     * during sorting and then becomes the LF permutation P[0..n].
     */
    int32_t cur_entries = n > 256 ? n : 256;
    size_t bytes = (size_t)n * sizeof(uint16_t) + (size_t)n * sizeof(int32_t)
                   + (size_t)cur_entries * sizeof(int32_t);
    unsigned char * mem = (unsigned char *)malloc(bytes);
    if (mem == NULL) { return -2; }

    uint16_t * S = (uint16_t *)mem;
    int32_t * end = (int32_t *)(mem + (size_t)n * sizeof(uint16_t));
    int32_t * cur = end + n;
    uint16_t * tmp16 = (uint16_t *)Pbuf;

    /* Sort a copy of W by symbol with two stable LSD radix passes. */
    memcpy(S, W, (size_t)n * sizeof(uint16_t));

    memset(cur, 0, 256 * sizeof(int32_t));
    for (int k = 0; k < n; ++k) { cur[S[k] & 0xFF]++; }
    {
        int32_t sum = 0;
        for (int c = 0; c < 256; ++c) { int32_t t = cur[c]; cur[c] = sum; sum += t; }
    }
    for (int k = 0; k < n; ++k) { tmp16[cur[S[k] & 0xFF]++] = S[k]; }

    memset(cur, 0, 256 * sizeof(int32_t));
    for (int k = 0; k < n; ++k) { cur[tmp16[k] >> 8]++; }
    {
        int32_t sum = 0;
        for (int c = 0; c < 256; ++c) { int32_t t = cur[c]; cur[c] = sum; sum += t; }
    }
    for (int k = 0; k < n; ++k) { uint16_t c = tmp16[k]; S[cur[c >> 8]++] = c; }

    /* Run-length scan: compact distinct symbols into S[0..D-1]; end[d] is
       the shifted exclusive boundary used by the reference bucket. */
    int D = 0;
    int32_t cum = 1; /* reference bucket offsets start at 1 */
    for (int k = 0; k < n; )
    {
        uint16_t c = S[k];
        int j = k + 1;
        while (j < n && S[j] == c) { ++j; }
        int32_t count = (int32_t)(j - k);
        cum += count;
        end[D] = cum;
        cur[D] = cum - count;
        ++D;
        k = j;
    }
    int Dwrite = 0;
    for (int k = 0; k < n; ++k)
    {
        if (k == 0 || S[k] != S[Dwrite - 1]) { S[Dwrite++] = S[k]; }
    }

    /*
     * libsais16_unbwt_calculate_P with compact cursors.  The split around
     * index and the shifted second segment (value pos + 1) are preserved
     * exactly; P[0] is the dummy entry.
     */
    {
        int first_end = index < n ? index : n;
        for (int k = 0; k < first_end; ++k)
        {
            uint16_t c = W[k];
            int lo = 0, hi = D;
            while (lo < hi) { int m = (lo + hi) >> 1; if (S[m] < c) { lo = m + 1; } else { hi = m; } }
            Pbuf[cur[lo]++] = k;
        }
        for (int pos = index; pos < n; ++pos)
        {
            uint16_t c = W[pos];
            int lo = 0, hi = D;
            while (lo < hi) { int m = (lo + hi) >> 1; if (S[m] < c) { lo = m + 1; } else { hi = m; } }
            Pbuf[cur[lo]++] = pos + 1;
        }
        Pbuf[0] = 0;
    }

    /* libsais16_unbwt_decode_1 chain (shift == 0); resolve the symbol of
       pointer p by the first cumulative end strictly greater than p. */
    {
        int p0 = index;
        for (int step = 0; step < n; ++step)
        {
            int lo = 0, hi = D;
            while (lo < hi)
            {
                int m = (lo + hi) >> 1;
                if (end[m] > p0) { hi = m; } else { lo = m + 1; }
            }
            Out[step] = S[lo];
            p0 = Pbuf[p0];
        }
    }

    free(mem);
    return 0;
}

/*
 * Direct-table inverse BWT for larger short strings: a faithful, bounded
 * port of libsais16_unbwt's single-block decode (shift == 0 for
 * n <= LIBSAIS16_FAST_MAX_N).  The 65536-entry uint16 bucket and the
 * n+1 fastbits table stay O(alphabet + n); this is faster than the
 * binary-search compact variant once n grows past a thousand code units,
 * and its peak working set is at most about 152 KiB.
 */
static int32_t libsais16_fast_unbwt_port(const uint16_t * W, uint16_t * Out, int32_t * Pbuf,
                                        int n, const int32_t * freq, int32_t i)
{
    size_t bucket_bytes = (size_t)LIBSAIS16_FAST_ALPHABET * sizeof(uint16_t);
    size_t fb_bytes = (size_t)(n + 1) * sizeof(uint16_t);
    uint16_t * work = (uint16_t *)malloc(bucket_bytes + fb_bytes);
    if (work == NULL) { return -2; }

    uint16_t * bucket = work;                          /* cumulative boundaries */
    uint16_t * fb = work + LIBSAIS16_FAST_ALPHABET;   /* [n+1] symbol lookup */
    uint32_t * P = (uint32_t *)Pbuf;

    if (freq != NULL)
    {
        for (int c = 0; c < LIBSAIS16_FAST_ALPHABET; ++c) { bucket[c] = (uint16_t)freq[c]; }
    }
    else
    {
        memset(bucket, 0, bucket_bytes);
        for (int k = 0; k < n; ++k) { bucket[W[k]]++; }
    }

    /* libsais16_unbwt_calculate_fastbits with shift == 0. */
    {
        uint32_t v = 0;
        uint32_t sum = 1;
        for (int w = 0; w < LIBSAIS16_FAST_ALPHABET; ++w)
        {
            uint32_t prev = sum;
            sum += bucket[w];
            bucket[w] = (uint16_t)prev;
            if (prev != sum)
            {
                for (; v <= sum - 1; ++v) { fb[v] = (uint16_t)w; }
            }
        }
    }

    /* P construction with the split around index and the reference's
       shifted second segment (W[pos] placed with value pos + 1). */
    {
        int index = i;
        int first_end = index < n ? index : n;
        for (int k = 0; k < first_end; ++k)
        {
            uint16_t c = W[k];
            P[bucket[c]++] = (uint32_t)k;
        }
        for (int pos = index; pos < n; ++pos)
        {
            uint16_t c = W[pos];
            P[bucket[c]++] = (uint32_t)(pos + 1);
        }
        P[0] = 0;
    }

    /* libsais16_unbwt_decode_1 for r == n, k == n, shift == 0. */
    {
        size_t p0 = (size_t)i;
        for (int step = 0; step < n; ++step)
        {
            uint16_t c = fb[p0];
            if ((uint32_t)bucket[c] <= p0)
            {
                do { ++c; } while ((uint32_t)bucket[c] <= p0);
            }
            p0 = P[p0];
            Out[step] = c;
        }
    }

    free(work);
    return 0;
}

/* Below this length the compact binary-search inverse is cheaper; above it
   the direct-table port has the lower constant factor.  Both implement the
   same observable transform and are byte-for-byte equivalent to the
   reference libsais16_unbwt output. */
#define LIBSAIS16_FAST_COMPACT_UNBWT_MAX 1024

static int32_t libsais16_fast_unbwt(const uint16_t * W, uint16_t * Out, int32_t * Pbuf,
                                   int n, const int32_t * freq, int32_t i)
{
    if (n <= LIBSAIS16_FAST_COMPACT_UNBWT_MAX)
    {
        return libsais16_fast_unbwt_compact(W, Out, Pbuf, n, freq, i);
    }
    return libsais16_fast_unbwt_port(W, Out, Pbuf, n, freq, i);
}

#endif /* LIBSAIS16_FAST_H */
