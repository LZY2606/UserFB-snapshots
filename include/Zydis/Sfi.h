/***************************************************************************************************

  Zyan Disassembler Library (Zydis)

  Offline Software Fault Isolation (SFI) verification interface.

  This header exposes a small, deliberately conservative static verifier for short
  x86-64 generator output. The verifier never executes the guest code: it decodes it
  with the real Zydis decoder, builds the intra-code control-flow graph and evaluates
  an abstract register-mask model.

  The runtime premises (supplied by the trusted caller) are:
    - R14 holds the code base address, R15 holds the data window base address;
    - the two ranges are disjoint and do not wrap;
    - the data window of `data_size` bytes is readable and writable.
  These are preconditions of this API, not defects reported by it.

  A `ZYDIS_SFI_SAFE` report means that, within the abstract model defined in
  `task_support/contract.md`, every data access stays inside the data window and every
  indirect jump targets a proven 32-byte-aligned instruction start inside the code.
  A rejection means "cannot be proven safe under this model"; it is not a claim that
  the code is necessarily exploitable.

***************************************************************************************************/

#ifndef ZYDIS_SFI_H
#define ZYDIS_SFI_H

#include <Zycore/Defines.h>
#include <Zycore/Types.h>
#include <Zycore/Status.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================================== */
/* Types                                                                                          */
/* ============================================================================================== */

/**
 * The reason why a verification did not return `ZYDIS_SFI_SAFE`.
 *
 * The enumeration order is part of the contract: when several preflight problems are
 * observed at the same instruction offset, the smallest numeric reason is reported
 * (`DECODE` before `BOUNDARY` before `UNSUPPORTED` before `RESERVED_WRITE`).
 */
typedef enum ZydisSfiReason_
{
    /**
     * The code passed every check of the model.
     */
    ZYDIS_SFI_SAFE = 0,
    /**
     * The linear decode could not consume a byte (undecodable instruction).
     */
    ZYDIS_SFI_DECODE,
    /**
     * A 32-byte bundle boundary is crossed, a direct branch/fallthrough leaves the
     * code range or does not land on a real instruction start, or a bundle start is
     * not an instruction boundary.
     */
    ZYDIS_SFI_BOUNDARY,
    /**
     * The instruction (or one of its operands/prefixes) is outside the small allowed
     * instruction/operand set.
     */
    ZYDIS_SFI_UNSUPPORTED,
    /**
     * Guest code writes (including hidden writes) to R14/R15 or any of their aliases.
     */
    ZYDIS_SFI_RESERVED_WRITE,
    /**
     * A MOV/MOVZX memory access cannot be proven to stay within the data window using
     * the real access width and the abstract index mask.
     */
    ZYDIS_SFI_DATA_WINDOW,
    /**
     * An indirect JMP uses a register that does not carry the special proven code
     * pointer identity with the required offset bounds and 32-byte alignment.
     */
    ZYDIS_SFI_INDIRECT_TARGET
} ZydisSfiReason;

/**
 * Owned result of a `ZydisSfiValidate` call.
 *
 * The struct itself is allocated by the library and must be released with
 * `ZydisSfiFree`. It never references the caller-provided code buffer.
 */
typedef struct ZydisSfiReport_
{
    /**
     * `ZYAN_TRUE` iff the code was proven safe.
     */
    ZyanBool safe;
    /**
     * The first relevant instruction offset (relative to `code`) for the reported
     * reason. Always zero for `ZYDIS_SFI_SAFE`.
     */
    ZyanUSize offset;
    /**
     * The verdict reason.
     */
    ZydisSfiReason reason;
    /**
     * Number of instructions successfully decoded: the count before the first
     * undecodable byte on a `DECODE` failure, otherwise the total number of decoded
     * instructions.
     */
    ZyanUSize instruction_count;
} ZydisSfiReport;

/* ============================================================================================== */
/* Exported functions                                                                              */
/* ============================================================================================== */

/**
 * Validates a contiguous code window against the offline SFI model.
 *
 * @param   code        The guest code bytes. Must not be `ZYAN_NULL`.
 * @param   length      Code length in bytes. Must be a power of two in
 *                      `[32, 65536]`.
 * @param   data_size   Data window size in bytes. Must be a power of two in
 *                      `[32, 1073741824]` (1 GiB).
 * @param   report      Receives an owned report on success. Must not be `ZYAN_NULL`;
 *                      on invalid arguments or allocation failure the pointed-to value
 *                      is set to `ZYAN_NULL`.
 *
 * @return  `ZYAN_STATUS_SUCCESS` when the analysis completed (including unsafe or
 *          malformed guest code; inspect `report->reason`).
 *          `ZYAN_STATUS_INVALID_ARGUMENT` for null arguments or invalid sizes.
 *          `ZYAN_STATUS_NOT_ENOUGH_MEMORY` if an allocation failed.
 */
ZyanStatus ZydisSfiValidate(const ZyanU8* code, ZyanUSize length,
    ZyanU64 data_size, ZydisSfiReport** report);

/**
 * Releases a report previously returned by `ZydisSfiValidate`.
 *
 * Accepts `ZYAN_NULL`.
 *
 * @param   report  The report to free, or `ZYAN_NULL`.
 */
void ZydisSfiFree(ZydisSfiReport* report);

#ifdef __cplusplus
}
#endif

#endif /* ZYDIS_SFI_H */
