/*
   Safe LZ4-codeword block decoder for Lizard.

   Unlike the previous implementation this version never performs "wild"
   copies past the end of the input or output buffers: every literal run,
   offset and match length is validated against the exact stream and output
   bounds before the associated memory access.  Match copies that overlap
   already produced output are handled with defined semantics.

   The decoded output depends solely on the input streams; bytes already
   present in the destination buffer are never read.
*/

/* Read a Lengths_Stream extension (see doc/lizard_Block_format.md).
 * Returns 1 and advances *pp on success, 0 if the stream is truncated. */
FORCE_INLINE int Lizard_safeReadExt(const BYTE** pp, const BYTE* pend, U32* value)
{
    const BYTE* p = *pp;
    U32 b;
    if (p >= pend) return 0;
    b = *p++;
    if (b < 254) { *value = b; *pp = p; return 1; }
    if (b == 254) {
        if ((size_t)(pend - p) < 2) return 0;
        *value = MEM_readLE16(p);
        *pp = p + 2;
        return 1;
    }
    if ((size_t)(pend - p) < 3) return 0;
    *value = MEM_readLE24(p);
    *pp = p + 3;
    return 1;
}

/* Exact bounded copy of non-overlapping buffers: never touches a byte
 * beyond [src, src+n) / [dst, dst+n).  Constant-size tail operations compile
 * to single loads/stores, so short copies avoid libc call overhead. */
FORCE_INLINE void Lizard_safeCopy(BYTE* dst, const BYTE* src, size_t n)
{
    while (n >= 16) {
        Lizard_copy8(dst, src);
        Lizard_copy8(dst+8, src+8);
        dst += 16; src += 16; n -= 16;
    }
    if (n >= 8) { Lizard_copy8(dst, src); dst += 8; src += 8; n -= 8; }
    if (n >= 4) { memcpy(dst, src, 4); dst += 4; src += 4; n -= 4; }
    if (n >= 2) { memcpy(dst, src, 2); dst += 2; src += 2; n -= 2; }
    if (n) *dst = *src;
}

/* Fast literal copy: if both sides have at least WILDCOPYLENGTH bytes of
 * proven slack, the overshooting wild copy is safe and much faster;
 * otherwise fall back to the exact bounded copy. */
FORCE_INLINE void Lizard_copyLiterals(BYTE* dst, const BYTE* src, size_t n,
                                     const BYTE* dstEnd, const BYTE* srcEnd)
{
    if (n + WILDCOPYLENGTH <= (size_t)(dstEnd - dst) &&
        n + WILDCOPYLENGTH <= (size_t)(srcEnd - src)) {
        Lizard_wildCopy16(dst, src, dst + n);
    } else {
        Lizard_safeCopy(dst, src, n);
    }
}

/* Copy a match of length 'len' from 'match' into 'op'.
 * 'match' references already written output and may overlap 'op'
 * (repeated patterns).  Valid streams always use offsets >= 8, so the
 * chunked path is branch-predicted; the byte loop only serves malformed
 * input with tiny offsets.  All accesses stay within the ranges that the
 * caller has proved to be valid output memory. */
FORCE_INLINE void Lizard_copyMatch(BYTE* op, const BYTE* match, size_t len,
                                   const BYTE* oend)
{
    size_t const dist = (size_t)(op - match);
    if (likely(dist >= 8)) {
        if (len + WILDCOPYLENGTH <= (size_t)(oend - op)) {
            /* full 16-byte slack: use the same wild path as the old decoder */
            Lizard_copy8(op, match);
            Lizard_copy8(op+8, match+8);
            if (len > 16) Lizard_wildCopy16(op+16, match+16, op+len);
            return;
        }
        while (len >= 16) {
            Lizard_copy8(op, match);
            Lizard_copy8(op+8, match+8);
            op += 16; match += 16; len -= 16;
        }
        if (len >= 8) { Lizard_copy8(op, match); op += 8; match += 8; len -= 8; }
        if (len >= 4) { memcpy(op, match, 4); op += 4; match += 4; len -= 4; }
        if (len >= 2) { memcpy(op, match, 2); op += 2; match += 2; len -= 2; }
        if (len) *op = *match;
        return;
    }
    while (len--) *op++ = *match++;
}

/*! Lizard_decompress_LZ4_safe() :
 *  Bounds-checked decoder for the LZ4 family of codewords (levels 10-19, 30-39).
 *  Returns the number of output bytes produced, or a negative error code.
 */
FORCE_INLINE int Lizard_decompress_LZ4_safe(
                 Lizard_dstream_t* ctx,
                 BYTE* const dest,
                 int outputSize,         /* exact remaining capacity of dest */

                 int partialDecoding,    /* full, partial */
                 int targetOutputSize,   /* only used if partialDecoding==partial */
                 int dict,               /* noDict, withPrefix64k, usingExtDict */
                 const BYTE* const lowPrefix,
                 const BYTE* const dictStart,
                 const size_t dictSize)
{
    const BYTE* flagsPtr = ctx->flagsPtr;
    const BYTE* const flagsEnd = ctx->flagsEnd;
    const BYTE* litPtr = ctx->literalsPtr;
    const BYTE* const litEnd = ctx->literalsEnd;
    BYTE* op = dest;
    BYTE* const oend = op + outputSize;
    BYTE* const oexit = op + targetOutputSize;
    const BYTE* const lowLimit = lowPrefix - dictSize;
    const BYTE* const dictEnd = dictStart ? (const BYTE*)dictStart + dictSize : NULL;
    const int checkOffset = (dictSize < (int)(LIZARD_DICT_SIZE));

    while (flagsPtr < flagsEnd) {
        unsigned const token = *flagsPtr++;
        size_t litLen, matchLen;
        size_t offset;
        const BYTE* match;

        /* literal length */
        litLen = token & RUN_MASK_LZ4;
        if (litLen == RUN_MASK_LZ4) {
            U32 extra;
            if (unlikely(!Lizard_safeReadExt(&litPtr, litEnd, &extra))) goto _output_error;
            litLen += (size_t)extra;
        }

        /* copy literals: exact bounds on both the literals stream and output */
        if (unlikely(litLen > (size_t)(litEnd - litPtr) ||
                     litLen > (size_t)(oend - op))) goto _output_error;
        Lizard_copyLiterals(op, litPtr, litLen, oend, litEnd);
        op += litLen;
        litPtr += litLen;

        if ((partialDecoding) && (op >= oexit)) goto _partial_ok;

        /* offset (stored in the literals stream) */
        if (unlikely((size_t)(litEnd - litPtr) < 2)) goto _output_error;
        offset = MEM_readLE16(litPtr);
        litPtr += 2;
        if (unlikely(offset == 0)) goto _output_error;
        match = op - offset;
        if ((checkOffset) && (unlikely(match < lowLimit))) goto _output_error;

        /* match length */
        matchLen = (token >> RUN_BITS_LZ4) & ML_MASK_LZ4;
        if (matchLen == ML_MASK_LZ4) {
            U32 extra;
            if (unlikely(!Lizard_safeReadExt(&litPtr, litEnd, &extra))) goto _output_error;
            matchLen += (size_t)extra;
        }
        matchLen += MINMATCH;
        if (unlikely(matchLen > (size_t)(oend - op))) goto _output_error;

        /* external dictionary path */
        if ((dict==usingExtDict) && (match < lowPrefix)) {
            size_t const copySize = (size_t)(lowPrefix - match);
            if (matchLen <= copySize) {
                memmove(op, dictEnd - copySize, matchLen);
                op += matchLen;
            } else {
                size_t restSize = matchLen - copySize;
                memcpy(op, dictEnd - copySize, copySize);
                op += copySize;
                if (restSize > (size_t)(op-lowPrefix)) {  /* overlapping part */
                    BYTE* const endOfMatch = op + restSize;
                    const BYTE* copyFrom = lowPrefix;
                    while (op < endOfMatch) *op++ = *copyFrom++;
                } else {
                    memcpy(op, lowPrefix, restSize);
                    op += restSize;
                }
            }
            if ((partialDecoding) && (op >= oexit)) goto _partial_ok;
            continue;
        }

        /* match referencing already produced output.  With noDict, lowLimit
         * equals dest, so any match at or before the output start is rejected
         * above.  Contiguous-prefix callers legitimately provide the memory
         * region before dest as a dictionary. */
        Lizard_copyMatch(op, match, matchLen, oend);
        op += matchLen;
        if ((partialDecoding) && (op >= oexit)) goto _partial_ok;
    }

    /* last literals: must consume the literals stream exactly */
    {
        size_t const lastLen = (size_t)(litEnd - litPtr);
        if (unlikely(lastLen > (size_t)(oend - op))) goto _output_error;
        Lizard_safeCopy(op, litPtr, lastLen);
        op += lastLen;
        litPtr = litEnd;
    }

    ctx->flagsPtr = flagsEnd;
    ctx->literalsPtr = litPtr;
    return (int)(op - dest);

_partial_ok:
    ctx->flagsPtr = flagsPtr;
    ctx->literalsPtr = litPtr;
    return (int)(op - dest);

_output_error:
    return -1;
}
