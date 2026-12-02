/***************************************************************************************************

  Zyan Disassembler Library (Zydis)

  Original Author : Florian Bernd

 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.

***************************************************************************************************/

/**
 * @file
 * Offline software fault isolation (SFI) validation.
 *
 * This validator proves (or rejects) a tiny x86-64 SFI sandbox model. It never executes guest
 * code. The trusted host setup is assumed to supply R14 = code base and R15 = data base; both
 * ranges are disjoint, do not wrap and the data window is readable and writable. Every 32-byte
 * bundle start may be entered through an external indirect jump, so all other registers are
 * unconstrained at every bundle start.
 *
 * A rejection means that safety cannot be proven within the documented abstract model; it does
 * not claim the code is concretely exploitable.
 */

#ifndef ZYDIS_SFI_H
#define ZYDIS_SFI_H

#include <Zycore/Types.h>
#include <Zydis/Defines.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================================== */
/* Enums and types                                                                                */
/* ============================================================================================== */

/**
 * Defines the reason of an SFI validation result.
 */
typedef enum ZydisSfiReason_
{
    /**
     * The code could be proven safe under the SFI model.
     */
    ZYDIS_SFI_SAFE,
    /**
     * A byte sequence could not be decoded.
     */
    ZYDIS_SFI_DECODE,
    /**
     * An instruction crosses a 32-byte bundle, a branch leaves the code or lands inside another
     * instruction, or execution falls through the last byte.
     */
    ZYDIS_SFI_BOUNDARY,
    /**
     * An instruction or operand form is not part of the supported SFI instruction set.
     */
    ZYDIS_SFI_UNSUPPORTED,
    /**
     * R14/R15 (or one of their architectural aliases) is written.
     */
    ZYDIS_SFI_RESERVED_WRITE,
    /**
     * A memory access cannot be proven to stay inside the data window.
     */
    ZYDIS_SFI_DATA_WINDOW,
    /**
     * An indirect jump cannot be proven to target a 32-byte aligned instruction start.
     */
    ZYDIS_SFI_INDIRECT_TARGET,

    /**
     * Maximum value of this enum.
     */
    ZYDIS_SFI_MAX_VALUE = ZYDIS_SFI_INDIRECT_TARGET,
    /**
     * The minimum number of bits required to represent all values of this enum.
     */
    ZYDIS_SFI_REQUIRED_BITS = ZYAN_BITS_TO_REPRESENT(ZYDIS_SFI_INDIRECT_TARGET)
} ZydisSfiReason;

/**
 * Describes the result of an SFI validation run.
 *
 * The report is owned by the caller and must be released with @ref ZydisSfiFree. It never
 * borrows the input code bytes.
 */
typedef struct ZydisSfiReport_
{
    /**
     * `ZYAN_TRUE` if the code was proven safe, `ZYAN_FALSE` otherwise.
     */
    ZyanBool safe;
    /**
     * The offset of the first instruction responsible for the result. Always zero for safe
     * reports.
     */
    ZyanUSize offset;
    /**
     * The detailed reason of the result.
     */
    ZydisSfiReason reason;
    /**
     * The number of instructions successfully decoded before the first undecodable byte, or the
     * total number of instructions when decoding completed.
     */
    ZyanUSize instruction_count;
} ZydisSfiReport;

/* ============================================================================================== */
/* Exported functions                                                                             */
/* ============================================================================================== */

/**
 * Validates a contiguous block of x86-64 code under the offline SFI model.
 *
 * @param   code        Pointer to the guest code bytes. Must not be `ZYAN_NULL`.
 * @param   length      Code length in bytes. A power of two in the range `[32, 65536]`.
 * @param   data_size   The data window size in bytes. A power of two in the range
 *                      `[32, 1073741824]`.
 * @param   report      Receives a heap-allocated, owned report. On invalid arguments or
 *                      allocation failure it is set to `ZYAN_NULL`.
 *
 * @return  `ZYAN_STATUS_INVALID_ARGUMENT` for null arguments or invalid sizes,
 *          `ZYAN_STATUS_NOT_ENOUGH_MEMORY` on allocation failure, or `ZYAN_STATUS_SUCCESS` with
 *          an owned report. A completed analysis, including unsafe or malformed guest code,
 *          returns `ZYAN_STATUS_SUCCESS`.
 */
ZYDIS_EXPORT ZyanStatus ZydisSfiValidate(const ZyanU8* code, ZyanUSize length,
    ZyanU64 data_size, ZydisSfiReport** report);

/**
 * Frees an SFI report. Accepts `ZYAN_NULL`.
 *
 * @param   report  The report to free, or `ZYAN_NULL`.
 */
ZYDIS_EXPORT void ZydisSfiFree(ZydisSfiReport* report);

/* ============================================================================================== */

#ifdef __cplusplus
}
#endif

#endif /* ZYDIS_SFI_H */
