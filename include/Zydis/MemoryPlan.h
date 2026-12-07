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
 * Offline hardware data-watchpoint planning.
 *
 * This module turns a set of execution records (instruction bytes plus the GPR values that were
 * live before the instruction executed) and a set of byte ranges that should be observed into a
 * deterministic plan of hardware data-watchpoint slots.
 *
 * The module never executes instructions and never touches debug registers. It uses the regular
 * Zydis decoder for instruction decoding and its own checked address evaluation for effective
 * addresses. Callers can therefore not bypass the instruction path by supplying a pre-computed
 * access table.
 *
 * Semantics
 * ---------
 *
 * - Only 64-bit mode (`ZYDIS_MACHINE_MODE_LONG_64`) is supported.
 * - The instruction set deliberately restricted to scalar instructions with an explicit memory
 *   operand: scalar `MOV` (including `MOVZX`, `MOVSX`, `MOVSXD`, `MOVBE`, `MOVNTI`), integer
 *   arithmetic/logic/shift instructions and `XCHG`. Operand widths must be 1, 2, 4 or 8 bytes.
 *   `LEA` performs address generation only and does not count as a memory access.
 * - Every memory operand is classified as `READ`, `WRITE` or `READWRITE`. Conditional
 *   read/write operand actions are treated as their unconditional counterparts.
 * - RIP/EIP-relative operands are evaluated relative to the next instruction address
 *   (`instruction_address + decoded instruction length`).
 * - 32-bit address-width operands wrap the offset modulo `2^32` and are then zero-extended.
 *   Absolute `disp32` addresses are likewise zero-extended (never sign-extended), while absolute
 *   `disp64` addresses use their full bit pattern. A 64-bit address computation that overflows or
 *   underflows is rejected instead of wrapped.
 * - A watchpoint range is valid as long as every one of its bytes is representable; a range may
 *   end at the very last byte of the address space without being rejected. Only a range whose
 *   final byte would lie beyond `2^64 - 1` is an address overflow.
 * - Instructions with implicit memory operands, repeated string operations, unsupported memory
 *   operand kinds, unknown base/index registers or unresolved FS/GS segment bases are reported
 *   as unsupported *positions*. They are never silently treated as access-free.
 *
 * A slot is `(address, length, trigger)` with `length` in {1, 2, 4, 8} where `address` is aligned
 * to `length`. The trigger category is either `WRITE` or `READWRITE`; read-only triggers cannot
 * be expressed by hardware data-watchpoints and are rejected.
 *
 * The planner minimizes the number of distinct execution records that are falsely triggered
 * (noise). A record that triggers several slots still counts once. A record that accesses any
 * target byte is a genuine target access and never counts as noise, regardless of the access
 * category. All target bytes and all requested access categories must be covered by the plan.
 * Ties are broken by fewer slots, then fewer total watched bytes, then the lexicographic order
 * of the slots sorted by address, length and trigger category.
 */

#ifndef ZYDIS_MEMORYPLAN_H
#define ZYDIS_MEMORYPLAN_H

#include <Zycore/Types.h>
#include <Zydis/DecoderTypes.h>
#include <Zydis/Register.h>
#include <Zydis/Status.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================================== */
/* Constants                                                                                      */
/* ============================================================================================== */

/**
 * The maximum number of watchpoint slots a single plan may contain (x86-64 hardware limit).
 */
#define ZYDIS_MEMORY_PLAN_MAX_SLOTS 4u

/**
 * The maximum number of distinct target bytes supported by the planner.
 */
#define ZYDIS_MEMORY_PLAN_MAX_TARGET_BYTES 24u

/**
 * The maximum number of execution records supported by the planner.
 */
#define ZYDIS_MEMORY_PLAN_MAX_RECORDS 128u

/**
 * The maximum number of target ranges accepted by the planner.
 */
#define ZYDIS_MEMORY_PLAN_MAX_TARGET_RANGES 24u

/**
 * The maximum number of memory accesses modelled for a single execution record.
 */
#define ZYDIS_MEMORY_PLAN_MAX_ACCESSES 4u

/**
 * The maximum number of unsupported-position diagnostics stored in a plan result.
 */
#define ZYDIS_MEMORY_PLAN_MAX_DIAGNOSTICS 64u

/**
 * Sentinel value for an unused array index.
 */
#define ZYDIS_MEMORY_PLAN_INDEX_NONE 0xFFFFFFFFu

/**
 * Sentinel value for an unused operand index.
 */
#define ZYDIS_MEMORY_PLAN_OPERAND_NONE 0xFFu

/**
 * The number of GPRs tracked by an execution record (`RAX` .. `R15`).
 */
#define ZYDIS_MEMORY_PLAN_GPR_COUNT 16u

/* ============================================================================================== */
/* Enums and types                                                                                */
/* ============================================================================================== */

/**
 * Defines the `ZydisMemoryPlanAccess` data-type.
 *
 * The values intentionally match the `ZydisOperandAction` read/write bits.
 */
typedef enum ZydisMemoryPlanAccess_
{
    ZYDIS_MEMORY_PLAN_ACCESS_NONE      = 0x00,
    /**
     * The access (or target) covers reads only.
     */
    ZYDIS_MEMORY_PLAN_ACCESS_READ      = 0x01,
    /**
     * The access (or target) covers writes only.
     */
    ZYDIS_MEMORY_PLAN_ACCESS_WRITE     = 0x02,
    /**
     * The access (or target) covers both reads and writes.
     */
    ZYDIS_MEMORY_PLAN_ACCESS_READWRITE = 0x03,

    /**
     * Maximum value of this enum.
     */
    ZYDIS_MEMORY_PLAN_ACCESS_MAX_VALUE = ZYDIS_MEMORY_PLAN_ACCESS_READWRITE,
    /**
     * The minimum number of bits required to represent all values of this enum.
     */
    ZYDIS_MEMORY_PLAN_ACCESS_REQUIRED_BITS =
        ZYAN_BITS_TO_REPRESENT(ZYDIS_MEMORY_PLAN_ACCESS_MAX_VALUE)
} ZydisMemoryPlanAccess;

/**
 * Defines the `ZydisMemoryPlanUnsupportedReason` enum.
 */
typedef enum ZydisMemoryPlanUnsupportedReason_
{
    ZYDIS_MEMORY_PLAN_UNSUPPORTED_NONE,
    /**
     * The instruction bytes could not be decoded in 64-bit mode.
     */
    ZYDIS_MEMORY_PLAN_UNSUPPORTED_DECODE_ERROR,
    /**
     * The instruction is not part of the supported scalar instruction set.
     */
    ZYDIS_MEMORY_PLAN_UNSUPPORTED_INSTRUCTION,
    /**
     * A repeated string instruction was encountered.
     */
    ZYDIS_MEMORY_PLAN_UNSUPPORTED_STRING_REPEAT,
    /**
     * The instruction has a memory operand that is not explicit (implicit stack/string access).
     */
    ZYDIS_MEMORY_PLAN_UNSUPPORTED_IMPLICIT_MEMORY,
    /**
     * The memory operand kind (`MIB`, `VSIB`, ...) cannot be modelled as a single address range.
     */
    ZYDIS_MEMORY_PLAN_UNSUPPORTED_MEMORY_TYPE,
    /**
     * A non-default (FS/GS) segment base is required but was not provided by the record.
     */
    ZYDIS_MEMORY_PLAN_UNSUPPORTED_SEGMENT_BASE,
    /**
     * A base or index register used by the instruction is unknown to the record.
     */
    ZYDIS_MEMORY_PLAN_UNSUPPORTED_UNKNOWN_REGISTER,
    /**
     * The memory operand width is not 1, 2, 4 or 8 bytes.
     */
    ZYDIS_MEMORY_PLAN_UNSUPPORTED_WIDTH,
    /**
     * The record does not describe a 64-bit mode instruction.
     */
    ZYDIS_MEMORY_PLAN_UNSUPPORTED_MACHINE_MODE,
    /**
     * An address computation for this position would overflow the 64-bit address space.
     */
    ZYDIS_MEMORY_PLAN_UNSUPPORTED_ADDRESS_OVERFLOW,

    /**
     * Maximum value of this enum.
     */
    ZYDIS_MEMORY_PLAN_UNSUPPORTED_MAX_VALUE = ZYDIS_MEMORY_PLAN_UNSUPPORTED_ADDRESS_OVERFLOW,
    /**
     * The minimum number of bits required to represent all values of this enum.
     */
    ZYDIS_MEMORY_PLAN_UNSUPPORTED_REQUIRED_BITS =
        ZYAN_BITS_TO_REPRESENT(ZYDIS_MEMORY_PLAN_UNSUPPORTED_MAX_VALUE)
} ZydisMemoryPlanUnsupportedReason;

/**
 * Defines the `ZydisMemoryPlanTarget` struct.
 *
 * A byte range that should be observed. `length` is the number of bytes in the range and must be
 * at least one. The requested `access` category is applied to every byte in the range.
 */
typedef struct ZydisMemoryPlanTarget_
{
    /**
     * The first byte of the target range.
     */
    ZyanU64 address;
    /**
     * The length of the target range in bytes.
     */
    ZyanU32 length;
    /**
     * The requested access category (`READ`, `WRITE` or `READWRITE`).
     */
    ZydisMemoryPlanAccess access;
} ZydisMemoryPlanTarget;

/**
 * Defines the `ZydisMemoryPlanRecord` struct.
 *
 * A single execution record. The record provides the real instruction bytes and the GPR values
 * that were live before the instruction executed. No pre-computed memory access table is
 * accepted: the planner decodes the instruction itself.
 */
typedef struct ZydisMemoryPlanRecord_
{
    /**
     * The runtime address of the instruction (the address of its first byte).
     */
    ZyanU64 instruction_address;
    /**
     * A pointer to the instruction bytes.
     */
    const void* instruction_bytes;
    /**
     * The number of bytes available at `instruction_bytes`.
     */
    ZyanU16 instruction_length;
    /**
     * A bitmap of valid GPR values. Bit `i` corresponds to `RAX + i` (0 = `RAX`, 15 = `R15`).
     * Registers whose bit is clear are considered unknown and cause unsupported diagnostics if
     * the instruction uses them for address computation.
     */
    ZyanU16 gpr_valid;
    /**
     * The 64-bit GPR values before the instruction executed (`RAX` .. `R15`).
     */
    ZyanU64 gpr[ZYDIS_MEMORY_PLAN_GPR_COUNT];
    /**
     * A bitmap of valid segment bases. Bit 0 = `FS`, bit 1 = `GS`.
     */
    ZyanU8 segment_valid;
    /**
     * The `FS` segment base (value of `IA32_FS_BASE`).
     */
    ZyanU64 fs_base;
    /**
     * The `GS` segment base (value of `IA32_GS_BASE`).
     */
    ZyanU64 gs_base;
} ZydisMemoryPlanRecord;

/**
 * Defines the `ZydisMemoryPlanSlot` struct.
 */
typedef struct ZydisMemoryPlanSlot_
{
    /**
     * The first byte watched by the slot. Must be aligned to `length`.
     */
    ZyanU64 address;
    /**
     * The slot length in bytes (1, 2, 4 or 8).
     */
    ZyanU8 length;
    /**
     * The trigger category (`WRITE` or `READWRITE`).
     */
    ZydisMemoryPlanAccess trigger;
} ZydisMemoryPlanSlot;

/**
 * Defines the `ZydisMemoryPlanCoverage` struct.
 *
 * Explains how a single target byte is covered by the plan.
 */
typedef struct ZydisMemoryPlanCoverage_
{
    /**
     * The target byte address.
     */
    ZyanU64 address;
    /**
     * The union of all access categories requested for this byte.
     */
    ZydisMemoryPlanAccess access;
    /**
     * The number of slots that cover the byte with a compatible trigger category.
     */
    ZyanU8 slot_count;
    /**
     * The indices of the covering slots (indices into `ZydisMemoryPlan.slots`).
     */
    ZyanU8 slot_indices[ZYDIS_MEMORY_PLAN_MAX_SLOTS];
} ZydisMemoryPlanCoverage;

/**
 * Defines the `ZydisMemoryPlanNoise` struct.
 *
 * Explains why a single execution record is counted as noise. The representative access is the
 * first access of the record that triggered at least one slot.
 */
typedef struct ZydisMemoryPlanNoise_
{
    /**
     * The index of the noise record.
     */
    ZyanU32 record_index;
    /**
     * The first access of the record that triggered one or more slots.
     */
    ZyanU64 access_address;
    /**
     * The length of the triggering access in bytes.
     */
    ZyanU8 access_length;
    /**
     * The category of the triggering access.
     */
    ZydisMemoryPlanAccess access_action;
    /**
     * A bitmap of slots triggered by this record. Bit `i` corresponds to slot index `i`.
     */
    ZyanU8 slot_mask;
} ZydisMemoryPlanNoise;

/**
 * Defines the `ZydisMemoryPlanDiagnostic` struct.
 *
 * Describes an unsupported instruction position or an address-arithmetic overflow.
 */
typedef struct ZydisMemoryPlanDiagnostic_
{
    /**
     * The execution record index, or `ZYDIS_MEMORY_PLAN_INDEX_NONE`.
     */
    ZyanU32 record_index;
    /**
     * The target range index, or `ZYDIS_MEMORY_PLAN_INDEX_NONE`.
     */
    ZyanU32 target_index;
    /**
     * The instruction operand index, or `ZYDIS_MEMORY_PLAN_OPERAND_NONE`.
     */
    ZyanU8 operand_index;
    /**
     * The reason for the diagnostic.
     */
    ZydisMemoryPlanUnsupportedReason reason;
} ZydisMemoryPlanDiagnostic;

/**
 * Defines the `ZydisMemoryPlan` struct.
 *
 * The complete planning result, including the plan itself and all evidence needed to explain it.
 */
typedef struct ZydisMemoryPlan_
{
    /**
     * The planned slots, sorted by address, length and trigger category.
     */
    ZydisMemoryPlanSlot slots[ZYDIS_MEMORY_PLAN_MAX_SLOTS];
    /**
     * The number of slots in the plan.
     */
    ZyanU8 slot_count;
    /**
     * The number of distinct target bytes.
     */
    ZyanU8 target_byte_count;
    /**
     * Per-target-byte coverage explanation.
     */
    ZydisMemoryPlanCoverage coverage[ZYDIS_MEMORY_PLAN_MAX_TARGET_BYTES];
    /**
     * The number of distinct execution records that are falsely triggered.
     */
    ZyanU32 noise_record_count;
    /**
     * Per-noise-record explanations, ordered by record index.
     */
    ZydisMemoryPlanNoise noise[ZYDIS_MEMORY_PLAN_MAX_RECORDS];
    /**
     * The number of diagnostics collected (unsupported positions or overflows).
     */
    ZyanU32 diagnostic_count;
    /**
     * The collected diagnostics.
     */
    ZydisMemoryPlanDiagnostic diagnostics[ZYDIS_MEMORY_PLAN_MAX_DIAGNOSTICS];
    /**
     * The number of execution records that were analysed.
     */
    ZyanU32 record_count;
    /**
     * The number of memory accesses that were modelled.
     */
    ZyanU32 access_count;
    /**
     * The number of bytes covered by all slots (the sum of all slot lengths).
     */
    ZyanU32 watched_byte_count;
} ZydisMemoryPlan;

/* ============================================================================================== */
/* Exported functions                                                                             */
/* ============================================================================================== */

/**
 * @addtogroup memoryplan Memory plan
 * Offline hardware data-watchpoint planning.
 * @{
 */

/**
 * Builds an optimal memory-watchpoint plan.
 *
 * The function decodes every execution record, evaluates all effective addresses, enumerates all
 * naturally aligned candidate slots that contain at least one target byte and searches for the
 * plan that covers every target byte while minimizing the number of distinct falsely triggered
 * records. Ties are broken by fewer slots, then fewer total watched bytes, then the
 * lexicographic order of the slots sorted by address, length and trigger category.
 *
 * @param   records         A pointer to an array of execution records.
 * @param   record_count    The number of execution records (at most
 *                          `ZYDIS_MEMORY_PLAN_MAX_RECORDS`).
 * @param   targets         A pointer to an array of target ranges.
 * @param   target_count    The number of target ranges (at most
 *                          `ZYDIS_MEMORY_PLAN_MAX_TARGET_RANGES`). The number of distinct
 *                          target bytes must not exceed `ZYDIS_MEMORY_PLAN_MAX_TARGET_BYTES`.
 * @param   max_slots       The maximum number of slots the caller allows (1 to
 *                          `ZYDIS_MEMORY_PLAN_MAX_SLOTS`). If zero is passed, an empty target
 *                          set yields an empty plan, otherwise the result is
 *                          `ZYDIS_STATUS_MEMORY_PLAN_NO_SOLUTION`.
 * @param   result          A pointer to the plan result that receives the plan and its evidence.
 *
 * @return  A zyan status code.
 *
 * The function returns `ZYAN_STATUS_SUCCESS` with a complete plan, or one of the following
 * failure codes:
 *
 * - `ZYAN_STATUS_INVALID_ARGUMENT` if an argument is missing or out of range.
 * - `ZYDIS_STATUS_MEMORY_PLAN_UNSUPPORTED` if an instruction position cannot be modelled. The
 *   offending positions are described by `result->diagnostics`.
 * - `ZYDIS_STATUS_MEMORY_PLAN_ADDRESS_OVERFLOW` if an address computation would overflow.
 * - `ZYDIS_STATUS_MEMORY_PLAN_NO_SOLUTION` if no plan satisfies the coverage constraints within
 *   the given slot limit.
 */
ZYDIS_EXPORT ZyanStatus ZydisMemoryPlanBuild(const ZydisMemoryPlanRecord* records,
    ZyanU32 record_count, const ZydisMemoryPlanTarget* targets, ZyanU32 target_count,
    ZyanU8 max_slots, ZydisMemoryPlan* result);

/**
 * Re-applies a caller-provided plan to the execution records.
 *
 * This function uses exactly the same instruction decoding, address evaluation and noise
 * accounting as `ZydisMemoryPlanBuild`. Re-applying the plan returned by `ZydisMemoryPlanBuild`
 * to the same records and targets therefore produces the same noise count and the same coverage
 * evidence.
 *
 * @param   records         A pointer to an array of execution records.
 * @param   record_count    The number of execution records (at most
 *                          `ZYDIS_MEMORY_PLAN_MAX_RECORDS`).
 * @param   targets         A pointer to an array of target ranges.
 * @param   target_count    The number of target ranges (at most
 *                          `ZYDIS_MEMORY_PLAN_MAX_TARGET_RANGES`).
 * @param   slots           A pointer to the slots to evaluate.
 * @param   slot_count      The number of slots (at most `ZYDIS_MEMORY_PLAN_MAX_SLOTS`).
 * @param   result          A pointer to the plan result that receives the evidence. The `slots`
 *                          array of the result is filled with a sorted copy of `slots`.
 *
 * @return  A zyan status code. The function fails for the same structural reasons as
 *          `ZydisMemoryPlanBuild`. In addition, `ZYAN_STATUS_INVALID_ARGUMENT` is returned if a
 *          slot is malformed (unsupported length, unaligned address, read-only trigger or
 *          overflowing range).
 */
ZYDIS_EXPORT ZyanStatus ZydisMemoryPlanEvaluate(const ZydisMemoryPlanRecord* records,
    ZyanU32 record_count, const ZydisMemoryPlanTarget* targets, ZyanU32 target_count,
    const ZydisMemoryPlanSlot* slots, ZyanU8 slot_count, ZydisMemoryPlan* result);

/** @} */

/* ============================================================================================== */

#ifdef __cplusplus
}
#endif

#endif /* ZYDIS_MEMORYPLAN_H */
