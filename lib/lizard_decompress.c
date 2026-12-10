/*
   Lizard - Fast LZ compression algorithm
   Copyright (C) 2011-2016, Yann Collet
   Copyright (C) 2016-2017, Przemyslaw Skibinski <inikep@gmail.com>

   BSD 2-Clause License (http://www.opensource.org/licenses/bsd-license.php)

   Redistribution and use in source and binary forms, with or without
   modification, are permitted provided that the following conditions are
   met:

       * Redistributions of source code must retain the above copyright
   notice, this list of conditions and the following disclaimer.
       * Redistributions in binary form must reproduce the above
   copyright notice, this list of conditions and the following disclaimer
   in the documentation and/or other materials provided with the
   distribution.

   THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
   "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
   LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
   A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
   OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
   SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
   LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
   DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
   THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
   (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
   OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

   You can contact the author at :
    - Lizard source repository : https://github.com/inikep/lizard
*/


/**************************************
*  Includes
**************************************/
//#define LIZARD_STATS 1 // 0=simple stats, 1=more, 2=full
#ifdef LIZARD_STATS
    #include "test/lizard_stats.h"
#endif
#include "lizard_compress.h"
#include "lizard_decompress.h"
#include "lizard_common.h"
#include <stdio.h> // printf
#include <stdint.h> // intptr_t


/*-************************************
*  Local Structures and types
**************************************/
typedef enum { noDict = 0, withPrefix64k, usingExtDict } dict_directive;
typedef enum { full = 0, partial = 1 } earlyEnd_directive;

#include "lizard_decompress_lz4.h"
#ifndef USE_LZ4_ONLY
    #ifdef LIZARD_USE_TEST
        #include "test/lizard_common_test.h"
        #include "test/lizard_decompress_test.h"
    #else
        #include "lizard_decompress_liz.h"
    #endif
#endif
#include "entropy/huf.h"

/* Streams larger than this (only possible for Huffman-coded streams, which
 * the compressor never produces for sub-1KB blocks) are served from the heap.
 * The buffer is small on purpose: it is a per-call stack buffer, not a static
 * or thread-local one, and typical small records need no heap allocation. */
#define LIZARD_SMALL_SCRATCH_SIZE 1024

/* A per-block stream is at most one block worth of data. */
#define LIZARD_MAX_STREAM_LEN LIZARD_BLOCK_SIZE


/*-*****************************
*  Stream parsing
*******************************/

/* Read a 24-bit little-endian length with 'nbBytes' (3 or 6) readable bytes. */
FORCE_INLINE int Lizard_readLE24Checked(const BYTE* p, const BYTE* iend, U32* value)
{
    if ((size_t)(iend - p) < 3) return 0;
    *value = MEM_readLE24(p);
    return 1;
}

/*
 * Lizard_prepareStream():
 * Parses one of the four offset/token/literal streams at *ipp.
 * Raw streams are referenced directly inside the input buffer (no copy).
 * Huffman streams are decoded into the scratch arena.
 * Returns 1 on success, 0 on any malformed/truncated input.
 */
FORCE_INLINE int Lizard_prepareStream(int huffman,
                                      const BYTE** ipp, const BYTE* const iend,
                                      const BYTE** streamPtr, const BYTE** streamEnd,
                                      BYTE** scratchPos, BYTE* scratchEnd,
                                      int streamFlag)
{
    const BYTE* ip = *ipp;
    U32 streamLen;

    if (!huffman) {
        if (!Lizard_readLE24Checked(ip, iend, &streamLen)) return 0;
        ip += 3;
        if (streamLen > LIZARD_MAX_STREAM_LEN) return 0;
        if ((size_t)(iend - ip) < streamLen) return 0;
        *streamPtr = ip;
        *streamEnd = ip + streamLen;
        *ipp = ip + streamLen;
#ifdef LIZARD_STATS
        uncompr_stream[streamFlag] += streamLen + 3;
#else
        (void)streamFlag;
#endif
        return 1;
    }

#ifndef LIZARD_NO_HUFFMAN
    {
        U32 comprStreamLen;
        size_t res;
        BYTE* dst;

        if ((size_t)(iend - ip) < 6) return 0;
        streamLen = MEM_readLE24(ip);
        comprStreamLen = MEM_readLE24(ip + 3);
        if (streamLen == 0 || streamLen > LIZARD_MAX_STREAM_LEN) return 0;
        if (comprStreamLen == 0 || comprStreamLen > streamLen) return 0;
        ip += 6;
        if ((size_t)(iend - ip) < comprStreamLen) return 0;

        dst = *scratchPos;
        if ((size_t)(scratchEnd - dst) < streamLen) return 0;  /* arena exhausted */
        res = HUF_decompress(dst, streamLen, ip, comprStreamLen);
        if (HUF_isError(res) || (res != streamLen)) return 0;

        *streamPtr = dst;
        *streamEnd = dst + streamLen;
        *scratchPos = dst + streamLen;
        *ipp = ip + comprStreamLen;
#ifdef LIZARD_STATS
        compr_stream[streamFlag] += comprStreamLen + 6;
        decompr_stream[streamFlag] += streamLen;
#endif
        return 1;
    }
#else
    (void)streamPtr; (void)streamEnd; (void)scratchPos; (void)scratchEnd;
    (void)streamFlag;
    fprintf(stderr, "compiled with LIZARD_NO_HUFFMAN\n");
    return 0;
#endif
}


/*-*****************************
*  Decompression functions
*******************************/

FORCE_INLINE int Lizard_decompress_generic(
                 const char* source,
                 char* const dest,
                 int inputSize,
                 int outputSize,         /* this value is the max size of Output Buffer. */
                 int partialDecoding,    /* full, partial */
                 int targetOutputSize,   /* only used if partialDecoding==partial */
                 int dict,               /* noDict, withPrefix64k, usingExtDict */
                 const BYTE* const lowPrefix,  /* == dest if dict == noDict */
                 const BYTE* const dictStart,  /* only if dict==usingExtDict */
                 const size_t dictSize         /* note : = 0 if noDict */
                 )
{
    /* Local Variables */
    const BYTE* ip = (const BYTE*) source;
    const BYTE* const iend = ip + inputSize;
    BYTE* op = (BYTE*) dest;
    BYTE* const oend = op + outputSize;
    BYTE* const oexit = op + targetOutputSize;
    Lizard_parameters params;
    Lizard_dstream_t ctx;
    int res, compressionLevel;
    BYTE smallScratch[LIZARD_SMALL_SCRATCH_SIZE];
    BYTE* scratchBase = smallScratch;
    BYTE* scratchPos = smallScratch;
    BYTE* scratchEnd = smallScratch + LIZARD_SMALL_SCRATCH_SIZE;
    size_t scratchCap = LIZARD_SMALL_SCRATCH_SIZE;

    if (inputSize <= 0) {
        LIZARD_LOG_DECOMPRESS("inputSize=%d outputSize=%d targetOutputSize=%d partialDecoding=%d\n", inputSize, outputSize, targetOutputSize, partialDecoding);
        return -1;   /* a valid block always starts with a level byte */
    }
    if ((source == NULL) || (dest == NULL) || (outputSize < 0) ||
        (dictSize != 0 && (dictStart == NULL || lowPrefix == NULL))) return -1;

    compressionLevel = *ip++;

    if (compressionLevel < LIZARD_MIN_CLEVEL || compressionLevel > LIZARD_MAX_CLEVEL) {
        LIZARD_LOG_DECOMPRESS("ERROR Lizard_decompress_generic inputSize=%d compressionLevel=%d\n", inputSize, compressionLevel);
        return -1;
    }

    LIZARD_LOG_DECOMPRESS("Lizard_decompress_generic ip=%p inputSize=%d targetOutputSize=%d dest=%p outputSize=%d cLevel=%d dict=%d dictSize=%d dictStart=%p partialDecoding=%d\n", ip, inputSize, targetOutputSize, dest, outputSize, compressionLevel, dict, (int)dictSize, dictStart, partialDecoding);

#ifdef LIZARD_STATS
    init_stats();
#endif

    while (ip < iend)
    {
        int const hdr = *ip++;
        if (hdr == LIZARD_FLAG_UNCOMPRESSED) /* uncompressed block */
        {
            U32 length;
            if (!Lizard_readLE24Checked(ip, iend, &length)) goto _output_error;
            ip += 3;
            if (length == 0) goto _output_error;   /* never present in a valid block */
            if (length > (U32)(iend - ip)) goto _output_error;
            if (length > (U32)(oend - op)) goto _output_error;
            memcpy(op, ip, length);
            op += length;
            ip += length;
            if ((partialDecoding) && (op >= oexit)) break;
#ifdef LIZARD_STATS
            uncompr_stream[LIZARD_STREAM_UNCOMPRESSED] += length;
#endif
            continue;
        }

        if (hdr & LIZARD_FLAG_LEN) {   /* Lengths stream is never Huffman coded */
            LIZARD_LOG_DECOMPRESS("hdr=%d\n", hdr);
            goto _output_error;
        }

        {
            U32 lenLen;
            const BYTE* lenPtr;
            int const huffmanHeader = hdr & (LIZARD_FLAG_OFFSET16 | LIZARD_FLAG_OFFSET24 |
                                             LIZARD_FLAG_FLAGS | LIZARD_FLAG_LITERALS);
            static const int huffBits[4] = { LIZARD_FLAG_OFFSET16, LIZARD_FLAG_OFFSET24,
                                             LIZARD_FLAG_FLAGS, LIZARD_FLAG_LITERALS };

            /* ---- Lengths_Stream (always stored raw) ---- */
            if (!Lizard_readLE24Checked(ip, iend, &lenLen)) goto _output_error;
            lenPtr = ip + 3;
            if (lenLen > LIZARD_MAX_STREAM_LEN) goto _output_error;
            if ((size_t)(iend - lenPtr) < lenLen) goto _output_error;
            ctx.lenPtr = lenPtr;
            ctx.lenEnd = lenPtr + lenLen;
#ifdef LIZARD_STATS
            uncompr_stream[LIZARD_STREAM_LEN] += lenLen + 3;
#endif
            ip = lenPtr + lenLen;

            if (!huffmanHeader) {
                /* fast path: every stream is stored raw, so they reference the
                 * input directly - no copy, no scratch, no heap allocation */
                if (!Lizard_prepareStream(0, &ip, iend,
                                          &ctx.offset16Ptr, &ctx.offset16End,
                                          &scratchPos, scratchEnd, LIZARD_STREAM_OFFSET16))
                    goto _output_error;
                if (!Lizard_prepareStream(0, &ip, iend,
                                          &ctx.offset24Ptr, &ctx.offset24End,
                                          &scratchPos, scratchEnd, LIZARD_STREAM_OFFSET24))
                    goto _output_error;
                if (!Lizard_prepareStream(0, &ip, iend,
                                          &ctx.flagsPtr, &ctx.flagsEnd,
                                          &scratchPos, scratchEnd, LIZARD_STREAM_FLAGS))
                    goto _output_error;
                if (!Lizard_prepareStream(0, &ip, iend,
                                          &ctx.literalsPtr, &ctx.literalsEnd,
                                          &scratchPos, scratchEnd, LIZARD_STREAM_LITERALS))
                    goto _output_error;
            } else {
                size_t huffTotal = 0;
                const BYTE* probe = ip;
                int k;

                /* ---- first pass: validate headers and size the scratch arena ---- */
                for (k = 0; k < 4; k++) {
                    if (hdr & huffBits[k]) {
                        U32 streamLen, comprStreamLen;
                        if ((size_t)(iend - probe) < 6) goto _output_error;
                        streamLen = MEM_readLE24(probe);
                        comprStreamLen = MEM_readLE24(probe + 3);
                        if (streamLen == 0 || streamLen > LIZARD_MAX_STREAM_LEN) goto _output_error;
                        if (comprStreamLen == 0 || comprStreamLen > streamLen) goto _output_error;
                        if ((size_t)(iend - probe - 6) < comprStreamLen) goto _output_error;
                        probe += 6 + comprStreamLen;
                        huffTotal += streamLen;
                    } else {
                        U32 streamLen;
                        if (!Lizard_readLE24Checked(probe, iend, &streamLen)) goto _output_error;
                        probe += 3;
                        if (streamLen > LIZARD_MAX_STREAM_LEN) goto _output_error;
                        if ((size_t)(iend - probe) < streamLen) goto _output_error;
                        probe += streamLen;
                    }
                }

                /* ---- (re)allocate the scratch arena for Huffman streams ---- */
                if (huffTotal > scratchCap) {
                    BYTE* bigger = (BYTE*)malloc(huffTotal);
                    if (!bigger) goto _output_error;
                    if (scratchBase != smallScratch) free(scratchBase);
                    scratchBase = bigger;
                    scratchCap = huffTotal;
                }
                scratchPos = scratchBase;
                scratchEnd = scratchBase + scratchCap;

                /* ---- second pass: materialize the four streams ---- */
                if (!Lizard_prepareStream(hdr & LIZARD_FLAG_OFFSET16, &ip, iend,
                                          &ctx.offset16Ptr, &ctx.offset16End,
                                          &scratchPos, scratchEnd, LIZARD_STREAM_OFFSET16))
                    goto _output_error;
                if (!Lizard_prepareStream(hdr & LIZARD_FLAG_OFFSET24, &ip, iend,
                                          &ctx.offset24Ptr, &ctx.offset24End,
                                          &scratchPos, scratchEnd, LIZARD_STREAM_OFFSET24))
                    goto _output_error;
                if (!Lizard_prepareStream(hdr & LIZARD_FLAG_FLAGS, &ip, iend,
                                          &ctx.flagsPtr, &ctx.flagsEnd,
                                          &scratchPos, scratchEnd, LIZARD_STREAM_FLAGS))
                    goto _output_error;
                if (!Lizard_prepareStream(hdr & LIZARD_FLAG_LITERALS, &ip, iend,
                                          &ctx.literalsPtr, &ctx.literalsEnd,
                                          &scratchPos, scratchEnd, LIZARD_STREAM_LITERALS))
                    goto _output_error;

                if (ip != probe) goto _output_error;
            }

            if (ip > iend) goto _output_error;
        }

        ctx.last_off = -LIZARD_INIT_LAST_OFFSET;
        params = Lizard_defaultParameters[compressionLevel - LIZARD_MIN_CLEVEL];
        {
            /* inner target is relative to the current block's output start */
            int const innerTarget = partialDecoding ? (int)(oexit - op) : 0;
            if (params.decompressType == Lizard_coderwords_LZ4)
                res = Lizard_decompress_LZ4_safe(&ctx, op, (int)(oend - op), partialDecoding, innerTarget,
                                                 dict, lowPrefix, dictStart, dictSize);
            else
#ifdef USE_LZ4_ONLY
                res = Lizard_decompress_LZ4_safe(&ctx, op, (int)(oend - op), partialDecoding, innerTarget,
                                                 dict, lowPrefix, dictStart, dictSize);
#else
                res = Lizard_decompress_LIZv1_safe(&ctx, op, (int)(oend - op), partialDecoding, innerTarget,
                                                   dict, lowPrefix, dictStart, dictSize);
#endif
        }
        LIZARD_LOG_DECOMPRESS("Lizard_decompress_generic res=%d\n", res);

        if (res < 0) goto _output_error;
        if (res == 0) {
            /* partial decoding may legitimately stop before producing a byte
             * only when the target has already been reached; otherwise a
             * block that emits nothing cannot make progress and is invalid */
            if (partialDecoding && (op >= oexit)) break;
            goto _output_error;
        }

        /* full decoding must consume every stream exactly */
        if (!partialDecoding) {
            if (ctx.flagsPtr != ctx.flagsEnd) goto _output_error;
            if (ctx.literalsPtr != ctx.literalsEnd) goto _output_error;
            if (ctx.offset16Ptr != ctx.offset16End) goto _output_error;
            if (ctx.offset24Ptr != ctx.offset24End) goto _output_error;
        }

        op += res;
        if ((partialDecoding) && (op >= oexit)) break;
    }

    /* partial decoding stops as soon as the requested target is reached,
     * which may leave input unconsumed by design */
    if (partialDecoding && (op >= oexit)) {
        if (scratchBase != smallScratch) free(scratchBase);
        return (int)(op-(BYTE*)dest);
    }

    /* full decoding: all input must be consumed */
    if (ip != iend) goto _output_error;

#ifdef LIZARD_STATS
    print_stats();
#endif

    LIZARD_LOG_DECOMPRESS("Lizard_decompress_generic total=%d\n", (int)(op-(BYTE*)dest));
    if (scratchBase != smallScratch) free(scratchBase);
    return (int)(op-(BYTE*)dest);

_output_error:
    LIZARD_LOG_DECOMPRESS("Lizard_decompress_generic ERROR ip=%p iend=%p\n", ip, iend);
    if (scratchBase != smallScratch) free(scratchBase);
    return -1;
}


int Lizard_decompress_safe(const char* source, char* dest, int compressedSize, int maxDecompressedSize)
{
    return Lizard_decompress_generic(source, dest, compressedSize, maxDecompressedSize, full, 0, noDict, (BYTE*)dest, NULL, 0);
}

int Lizard_decompress_safe_partial(const char* source, char* dest, int compressedSize, int targetOutputSize, int maxDecompressedSize)
{
    return Lizard_decompress_generic(source, dest, compressedSize, maxDecompressedSize, partial, targetOutputSize, noDict, (BYTE*)dest, NULL, 0);
}


/*===== streaming decompression functions =====*/


/*
 * If you prefer dynamic allocation methods,
 * Lizard_createStreamDecode()
 * provides a pointer (void*) towards an initialized Lizard_streamDecode_t structure.
 */
Lizard_streamDecode_t* Lizard_createStreamDecode(void)
{
    Lizard_streamDecode_t* lizards = (Lizard_streamDecode_t*) ALLOCATOR(1, sizeof(Lizard_streamDecode_t));
    return lizards;
}

int Lizard_freeStreamDecode (Lizard_streamDecode_t* Lizard_stream)
{
    FREEMEM(Lizard_stream);
    return 0;
}

/*!
 * Lizard_setStreamDecode() :
 * Use this function to instruct where to find the dictionary.
 * This function is not necessary if previous data is still available where it was decoded.
 * Loading a size of 0 is allowed (same effect as no dictionary).
 * Return : 1 if OK, 0 if error
 */
int Lizard_setStreamDecode (Lizard_streamDecode_t* Lizard_streamDecode, const char* dictionary, int dictSize)
{
    Lizard_streamDecode_t* lizardsd = (Lizard_streamDecode_t*) Lizard_streamDecode;
    lizardsd->prefixSize = (size_t) dictSize;
    lizardsd->prefixEnd = (const BYTE*) dictionary + dictSize;
    lizardsd->externalDict = NULL;
    lizardsd->extDictSize  = 0;
    return 1;
}

/*
*_continue() :
    These decoding functions allow decompression of multiple blocks in "streaming" mode.
    Previously decoded blocks must still be available at the memory position where they were decoded.
    If it's not possible, save the relevant part of decoded data into a safe buffer,
    and indicate where it stands using Lizard_setStreamDecode()
*/
int Lizard_decompress_safe_continue (Lizard_streamDecode_t* Lizard_streamDecode, const char* source, char* dest, int compressedSize, int maxOutputSize)
{
    Lizard_streamDecode_t* lizardsd = (Lizard_streamDecode_t*) Lizard_streamDecode;
    int result;

    if (lizardsd->prefixEnd == (BYTE*)dest) {
        result = Lizard_decompress_generic(source, dest, compressedSize, maxOutputSize,
                                        full, 0, usingExtDict, lizardsd->prefixEnd - lizardsd->prefixSize, lizardsd->externalDict, lizardsd->extDictSize);
        if (result <= 0) return result;
        lizardsd->prefixSize += result;
        lizardsd->prefixEnd  += result;
    } else {
        lizardsd->extDictSize = lizardsd->prefixSize;
        lizardsd->externalDict = lizardsd->prefixEnd - lizardsd->extDictSize;
        result = Lizard_decompress_generic(source, dest, compressedSize, maxOutputSize,
                                        full, 0, usingExtDict, (BYTE*)dest, lizardsd->externalDict, lizardsd->extDictSize);
        if (result <= 0) return result;
        lizardsd->prefixSize = result;
        lizardsd->prefixEnd  = (BYTE*)dest + result;
    }

    return result;
}


/*
Advanced decoding functions :
*_usingDict() :
    These decoding functions work the same as "_continue" ones,
    the dictionary must be explicitly provided within parameters
*/

int Lizard_decompress_safe_usingDict(const char* source, char* dest, int compressedSize, int maxOutputSize, const char* dictStart, int dictSize)
{
    if (dictSize==0)
        return Lizard_decompress_generic(source, dest, compressedSize, maxOutputSize, full, 0, noDict, (BYTE*)dest, NULL, 0);
    if (dictStart+dictSize == dest)
    {
        if (dictSize >= (int)(LIZARD_DICT_SIZE - 1))
            return Lizard_decompress_generic(source, dest, compressedSize, maxOutputSize, full, 0, withPrefix64k, (BYTE*)dest-LIZARD_DICT_SIZE, NULL, 0);
        return Lizard_decompress_generic(source, dest, compressedSize, maxOutputSize, full, 0, noDict, (BYTE*)dest-dictSize, NULL, 0);
    }
    return Lizard_decompress_generic(source, dest, compressedSize, maxOutputSize, full, 0, usingExtDict, (BYTE*)dest, (const BYTE*)dictStart, dictSize);
}

/* debug function */
int Lizard_decompress_safe_forceExtDict(const char* source, char* dest, int compressedSize, int maxOutputSize, const char* dictStart, int dictSize)
{
    return Lizard_decompress_generic(source, dest, compressedSize, maxOutputSize, full, 0, usingExtDict, (BYTE*)dest, (const BYTE*)dictStart, dictSize);
}
