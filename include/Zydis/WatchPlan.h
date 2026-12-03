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
 * Offline hardware-watchpoint planning on top of the Zydis decoder.
 *
 * Given a trace of executed instructions (raw instruction bytes plus the GPR
 * values observed before each execution) and a set of target byte ranges with
 * requested access classes, the planner computes a deterministic assignment of
 * up to four x86-64 debug-address slots (address, length, trigger class) that
 * covers all target bytes while minimizing the number of trace records that
 * would be falsely triggered.
 *
 * This module only computes plans and evidence. It never executes instructions
 * and never touches debug registers or any other system state.
 */

#ifndef ZYDIS_WATCHPLAN_H
#define ZYDIS_WATCHPLAN_H

#include <Zycore/Types.h>
#include <Zydis/Defines.h>
#include <Zydis/Status.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================================== */
/* Constants                                                                                      */
/* ============================================================================================== */

/**
 * Maximum number of distinct target bytes supported by the planner.
 */
#define ZYDIS_WATCHPLAN_MAX_TARGET_BYTES    24

/**
 * Maximum number of execution records supported by the planner.
 */
#define ZYDIS_WATCHPLAN_MAX_RECORDS         128

/**
 * Maximum number of hardware watchpoint slots (architectural limit on x86-64).
 */
#define ZYDIS_WATCHPLAN_MAX_SLOTS           4

/* ============================================================================================== */
/* Enums and types                                                                                */
/* ============================================================================================== */

/**
 * Access-class bitmask for watched bytes and observed memory accesses.
 */
typedef ZyanU8 ZydisWatchAccess;

/**
 * The byte is read.
 */
#define ZYDIS_WATCH_ACCESS_READ     ((ZydisWatchAccess)0x01u)

/**
 * The byte is written.
 */
#define ZYDIS_WATCH_ACCESS_WRITE    ((ZydisWatchAccess)0x02u)

/**
 * The byte is read and written (read-modify-write).
 */
#define ZYDIS_WATCH_ACCESS_READWRITE \
    (ZYDIS_WATCH_ACCESS_READ | ZYDIS_WATCH_ACCESS_WRITE)

/**
 * Defines the `ZydisWatchTrigger` data-type.
 *
 * Trigger class of a hardware watchpoint slot.
 */
typedef enum ZydisWatchTrigger_
{
    /**
     * The slot fires on writes (and read-modify-writes) only.
     */
    ZYDIS_WATCH_TRIGGER_WRITE = 0,
    /**
     * The slot fires on reads, writes and read-modify-writes.
     */
    ZYDIS_WATCH_TRIGGER_READWRITE = 1,

    /**
     * Maximum value of this enum.
     */
    ZYDIS_WATCH_TRIGGER_MAX_VALUE = ZYDIS_WATCH_TRIGGER_READWRITE,
    /**
     * The minimum number of bits required to represent all values of this enum.
     */
    ZYDIS_WATCH_TRIGGER_REQUIRED_BITS = 1
} ZydisWatchTrigger;

/**
 * Index of a general-purpose register inside `ZydisWatchRecord.gpr`.
 */
typedef enum ZydisWatchGprIndex_
{
    ZYDIS_WATCHPLAN_GPR_RAX = 0,
    ZYDIS_WATCHPLAN_GPR_RCX = 1,
    ZYDIS_WATCHPLAN_GPR_RDX = 2,
    ZYDIS_WATCHPLAN_GPR_RBX = 3,
    ZYDIS_WATCHPLAN_GPR_RSP = 4,
    ZYDIS_WATCHPLAN_GPR_RBP = 5,
    ZYDIS_WATCHPLAN_GPR_RSI = 6,
    ZYDIS_WATCHPLAN_GPR_RDI = 7,
    ZYDIS_WATCHPLAN_GPR_R8  = 8,
    ZYDIS_WATCHPLAN_GPR_R9  = 9,
    ZYDIS_WATCHPLAN_GPR_R10 = 10,
    ZYDIS_WATCHPLAN_GPR_R11 = 11,
    ZYDIS_WATCHPLAN_GPR_R12 = 12,
    ZYDIS_WATCHPLAN_GPR_R13 = 13,
    ZYDIS_WATCHPLAN_GPR_R14 = 14,
    ZYDIS_WATCHPLAN_GPR_R15 = 15
} ZydisWatchGprIndex;

/**
 * A single executed instruction of the recorded trace.
 *
 * The instruction bytes are only decoded, never executed.
 */
typedef struct ZydisWatchRecord_
{
    /**
     * Pointer to the raw instruction bytes of this record.
     */
    const ZyanU8* code;
    /**
     * Number of instruction bytes available at `code`.
     */
    ZyanUSize code_length;
    /**
     * The runtime address the instruction was executed at. Required for
     * RIP-relative addressing (the next-instruction address is used).
     */
    ZyanU64 runtime_address;
    /**
     * GPR values before the instruction was executed, indexed by
     * `ZydisWatchGprIndex` (`RAX`, `RCX`, `RDX`, `RBX`, `RSP`, `RBP`, `RSI`,
     * `RDI`, `R8` .. `R15`).
     */
    ZyanU64 gpr[16];
} ZydisWatchRecord;

/**
 * A byte range the caller wants to observe.
 */
typedef struct ZydisWatchTarget_
{
    /**
     * Absolute address of the first byte.
     */
    ZyanU64 address;
    /**
     * Number of bytes (>= 1). The sum of distinct target bytes over all
     * targets must not exceed `ZYDIS_WATCHPLAN_MAX_TARGET_BYTES`.
     */
    ZyanU64 length;
    /**
     * Requested access classes (`ZYDIS_WATCH_ACCESS_READ` and/or
     * `ZYDIS_WATCH_ACCESS_WRITE`).
     */
    ZydisWatchAccess access;
} ZydisWatchTarget;

/**
 * A single hardware watchpoint slot of a plan.
 */
typedef struct ZydisWatchSlot_
{
    /**
     * Slot address. Aligned to `length`.
     */
    ZyanU64 address;
    /**
     * Slot length in bytes (1, 2, 4 or 8).
     */
    ZyanU8 length;
    /**
     * Trigger class of the slot.
     */
    ZydisWatchTrigger trigger;
} ZydisWatchSlot;

/**
 * The computed watchpoint plan.
 *
 * Slots are sorted by (`address`, `length`, `trigger`).
 */
typedef struct ZydisWatchPlan_
{
    /**
     * Number of used slots (1 .. `ZYDIS_WATCHPLAN_MAX_SLOTS`).
     */
    ZyanU8 slot_count;
    /**
     * The slots of the plan.
     */
    ZydisWatchSlot slots[ZYDIS_WATCHPLAN_MAX_SLOTS];
    /**
     * Number of distinct trace records that would be falsely triggered
     * (records that fire at least one slot without genuinely accessing a
     * watched byte with a requested access class).
     */
    ZyanU32 noise_count;
    /**
     * Total number of watched bytes (sum of slot lengths).
     */
    ZyanU32 total_bytes;
    /**
     * Per target-byte coverage. Target bytes are enumerated in target order
     * (target 0 bytes first, then target 1, ...). `coverage[i]` is a bitmask
     * of the slots (bit `s` = slot `s`) that fully cover the requested access
     * classes of target byte `i`.
     */
    ZyanU8 coverage[ZYDIS_WATCHPLAN_MAX_TARGET_BYTES];
    /**
     * Bitmask of the falsely triggered (noise) records. Bit `i` of
     * `noise_mask[i / 64]` (bit `i % 64`) corresponds to record `i`.
     */
    ZyanU64 noise_mask[ZYDIS_WATCHPLAN_MAX_RECORDS / 64];
} ZydisWatchPlan;

/**
 * Per-record evaluation detail produced by `ZydisWatchPlanEvaluate`.
 */
typedef struct ZydisWatchRecordEval_
{
    /**
     * `ZYAN_TRUE`, if at least one slot of the plan fires on this record.
     */
    ZyanBool triggered;
    /**
     * `ZYAN_TRUE`, if the record is falsely triggered (fires a slot without
     * genuinely accessing a watched byte with a requested access class).
     */
    ZyanBool is_noise;
    /**
     * Bitmask of the slots that fire on this record (bit `s` = slot `s`).
     */
    ZyanU8 slot_mask;
    /**
     * Address of the first memory access of the record that fires a slot.
     * Only valid if `triggered` is `ZYAN_TRUE`.
     */
    ZyanU64 access_address;
    /**
     * Length of that access in bytes.
     */
    ZyanU8 access_length;
    /**
     * Access class of that access (`ZYDIS_WATCH_ACCESS_*` bitmask;
     * read-modify-write is reported as `ZYDIS_WATCH_ACCESS_READWRITE`).
     */
    ZydisWatchAccess access_class;
} ZydisWatchRecordEval;

/* ============================================================================================== */
/* Functions                                                                                      */
/* ============================================================================================== */

/**
 * Computes an optimal hardware-watchpoint plan for the given trace and target
 * byte ranges.
 *
 * @param   records         The execution records (may be `ZYAN_NULL` if
 *                          `record_count` is 0). At most
 *                          `ZYDIS_WATCHPLAN_MAX_RECORDS` records.
 * @param   record_count    Number of execution records.
 * @param   targets         The watched byte ranges. At most
 *                          `ZYDIS_WATCHPLAN_MAX_TARGET_BYTES` distinct bytes.
 * @param   target_count    Number of watched byte ranges (>= 1).
 * @param   max_slots       Maximum number of slots the plan may use
 *                          (1 .. `ZYDIS_WATCHPLAN_MAX_SLOTS`).
 * @param   plan            Receives the computed plan.
 * @param   error_record    Optional. Receives the index of the record that
 *                          caused a `ZYDIS_STATUS_WATCHPLAN_UNSUPPORTED` or
 *                          `ZYDIS_STATUS_WATCHPLAN_OVERFLOW` result.
 *
 * The memory accesses of every record are derived from the production decoder
 * and the recorded GPR values; callers must not (and cannot) pass precomputed
 * access tables. Supported instructions are 64-bit scalar `MOV`/`MOVZX`/
 * `MOVSX`/`MOVSXD`, the integer arithmetic/logic instructions `ADD`, `OR`,
 * `ADC`, `SBB`, `AND`, `SUB`, `XOR`, `CMP`, `TEST`, `INC`, `DEC`, `NEG`,
 * `NOT`, and `XCHG`, with explicit memory operands of 1/2/4/8 bytes, plus
 * `LEA` and `NOP` (no memory access). Records requiring string-repeat counts,
 * segment bases or other unavailable information are rejected with
 * `ZYDIS_STATUS_WATCHPLAN_UNSUPPORTED`.
 *
 * The plan minimizes, in order: the number of falsely triggered records, the
 * number of slots, the total number of watched bytes, and finally the
 * lexicographic order of the slots sorted by (address, length, trigger).
 *
 * @return  `ZYAN_STATUS_SUCCESS`, `ZYDIS_STATUS_WATCHPLAN_INFEASIBLE` (no
 *          covering slot combination within `max_slots`),
 *          `ZYDIS_STATUS_WATCHPLAN_UNSUPPORTED` (a record cannot be
 *          evaluated), `ZYDIS_STATUS_WATCHPLAN_OVERFLOW` (address arithmetic
 *          overflow) or `ZYAN_STATUS_INVALID_ARGUMENT`.
 */
ZYDIS_EXPORT ZyanStatus ZydisWatchPlanCompute(
    const ZydisWatchRecord* records, ZyanUSize record_count,
    const ZydisWatchTarget* targets, ZyanUSize target_count,
    ZyanU8 max_slots, ZydisWatchPlan* plan, ZyanUSize* error_record);

/**
 * Re-evaluates an existing plan against the trace and explains the outcome.
 *
 * Applying the plan returned by `ZydisWatchPlanCompute` to the same records
 * and targets yields the same noise count as stored in the plan.
 *
 * @param   plan            The plan to evaluate.
 * @param   records         The execution records.
 * @param   record_count    Number of execution records.
 * @param   targets         The watched byte ranges (needed to distinguish
 *                          genuine target accesses from false triggers).
 * @param   target_count    Number of watched byte ranges.
 * @param   evals           Optional. Array of `record_count` entries receiving
 *                          per-record trigger details (which slots fired and
 *                          which access caused it).
 * @param   noise_count     Optional. Receives the number of falsely triggered
 *                          records.
 *
 * @return  `ZYAN_STATUS_SUCCESS`, `ZYDIS_STATUS_WATCHPLAN_UNSUPPORTED`,
 *          `ZYDIS_STATUS_WATCHPLAN_OVERFLOW` or
 *          `ZYAN_STATUS_INVALID_ARGUMENT`.
 */
ZYDIS_EXPORT ZyanStatus ZydisWatchPlanEvaluate(
    const ZydisWatchPlan* plan,
    const ZydisWatchRecord* records, ZyanUSize record_count,
    const ZydisWatchTarget* targets, ZyanUSize target_count,
    ZydisWatchRecordEval* evals, ZyanU32* noise_count);

/* ============================================================================================== */

#ifdef __cplusplus
}
#endif

#endif /* ZYDIS_WATCHPLAN_H */
