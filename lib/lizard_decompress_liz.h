/*
   Safe LIZv1-codeword block decoder for Lizard.

   Token grammar (see doc/lizard_Block_format.md):
     [0_MMMM_LLL] (>= 32, bit7=0) : literals then a match using a new
                                    16-bit offset (MMMM 4..15+)
     [1_MMMM_LLL] (>= 32, bit7=1) : literals then a repeat match using the
                                    last offset (MMMM 0..15+); MMMM == 0 marks
                                    the placeholder of a following 24-bit
                                    offset token and produces no match itself
     0..30                         : 24-bit offset, match length 16..46,
                                    no literals
     31                            : 24-bit offset, match length 47+,
                                    no literals

   Every access is validated against the exact stream and output bounds, so
   arbitrary (malformed) input can never read or write out of range, take an
   unbounded amount of work, or leave stale destination bytes in the result.
*/

/*! Lizard_decompress_LIZv1_safe() :
 *  Bounds-checked decoder for the LIZv1 codewords (levels 20-29, 40-49).
 *  Returns the number of output bytes produced, or a negative error code.
 */
FORCE_INLINE int Lizard_decompress_LIZv1_safe(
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
    const BYTE* off16Ptr = ctx->offset16Ptr;
    const BYTE* const off16End = ctx->offset16End;
    const BYTE* off24Ptr = ctx->offset24Ptr;
    const BYTE* const off24End = ctx->offset24End;

    BYTE* op = dest;
    BYTE* const oend = op + outputSize;
    BYTE* const oexit = op + targetOutputSize;
    const BYTE* const lowLimit = lowPrefix - dictSize;
    const BYTE* const dictEnd = dictStart ? (const BYTE*)dictStart + dictSize : NULL;
    const int checkOffset = (dictSize < (int)(LIZARD_DICT_SIZE));

    intptr_t last_off = ctx->last_off;
    int haveLastOff = (last_off != 0);

    /* Empty output buffer: only a single zero token with no pending data is valid */
    if (outputSize == 0) {
        if ((flagsEnd - flagsPtr == 1) && (*flagsPtr == 0) && (litPtr == litEnd))
            return 0;
        return -1;
    }

    while (flagsPtr < flagsEnd) {
        unsigned const token = *flagsPtr++;
        size_t litLen = 0;
        size_t matchLen = 0;
        const BYTE* match;

        if (token >= 32) {
            /* ---- literals + 16-bit/new or repeat offset ---- */
            litLen = token & MAX_SHORT_LITLEN;
            if (litLen == MAX_SHORT_LITLEN) {
                U32 extra;
                if (unlikely(!Lizard_safeReadExt(&litPtr, litEnd, &extra))) goto _output_error;
                litLen += (size_t)extra;
            }
            if (unlikely(litLen > (size_t)(litEnd - litPtr) ||
                         litLen > (size_t)(oend - op))) goto _output_error;
            Lizard_copyLiterals(op, litPtr, litLen, oend, litEnd);
            op += litLen;
            litPtr += litLen;

            if ((partialDecoding) && (op >= oexit)) goto _partial_ok;

            if ((token >> ML_RUN_BITS) == 0) {
                /* bit7 = 0: new 16-bit offset */
                if (unlikely((size_t)(off16End - off16Ptr) < 2)) goto _output_error;
                {
                    U32 const off = MEM_readLE16(off16Ptr);
                    if (unlikely(off == 0)) goto _output_error;
                    last_off = -(intptr_t)off;
                }
                off16Ptr += 2;
                haveLastOff = 1;
            } else if (unlikely(!haveLastOff)) {
                /* bit7 = 1: repeat offset, but none has been established yet */
                goto _output_error;
            }
            /* bit7 = 1 with a valid offset: keep last_off */

            matchLen = (token >> RUN_BITS_LIZv1) & MAX_SHORT_MATCHLEN;
            if (matchLen == MAX_SHORT_MATCHLEN) {
                U32 extra;
                if (unlikely(!Lizard_safeReadExt(&litPtr, litEnd, &extra))) goto _output_error;
                matchLen += (size_t)extra;
            }

            if (matchLen == 0) {
                /* placeholder token of a 24-bit-offset pair: no match here,
                 * the following token performs the actual copy */
                continue;
            }
        }
        else if (token < LIZARD_LAST_LONG_OFF) {
            /* ---- 24-bit offset, fixed match length 16..46 ---- */
            U32 off;
            if (unlikely((size_t)(off24End - off24Ptr) < 3)) goto _output_error;
            off = MEM_readLE24(off24Ptr);
            if (unlikely(off == 0)) goto _output_error;
            off24Ptr += 3;
            last_off = -(intptr_t)off;
            haveLastOff = 1;
            matchLen = (size_t)token + MM_LONGOFF;
        }
        else {
            /* ---- token 31: 24-bit offset, match length 47+ ---- */
            U32 extra, off;
            if (unlikely(!Lizard_safeReadExt(&litPtr, litEnd, &extra))) goto _output_error;
            matchLen = (size_t)extra + LIZARD_LAST_LONG_OFF + MM_LONGOFF;
            if (unlikely((size_t)(off24End - off24Ptr) < 3)) goto _output_error;
            off = MEM_readLE24(off24Ptr);
            if (unlikely(off == 0)) goto _output_error;
            off24Ptr += 3;
            last_off = -(intptr_t)off;
            haveLastOff = 1;
        }

        if (unlikely(matchLen > (size_t)(oend - op))) goto _output_error;

        match = op + last_off;
        if ((checkOffset) &&
            (unlikely(((uintptr_t)(-(intptr_t)last_off) > (uintptr_t)(op - lowLimit)) ||
             (match < lowLimit)))) goto _output_error;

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

    ctx->flagsPtr = flagsPtr;
    ctx->literalsPtr = litPtr;
    ctx->offset16Ptr = off16Ptr;
    ctx->offset24Ptr = off24Ptr;
    ctx->last_off = last_off;
    return (int)(op - dest);

_partial_ok:
    ctx->flagsPtr = flagsPtr;
    ctx->literalsPtr = litPtr;
    ctx->offset16Ptr = off16Ptr;
    ctx->offset24Ptr = off24Ptr;
    ctx->last_off = last_off;
    return (int)(op - dest);

_output_error:
    return -1;
}
