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
 * This module derives the actual memory read/write ranges of recorded instruction executions
 * from the production decoder and plans how a limited number of hardware watchpoint slots
 * (like the x86-64 debug-address registers DR0-DR3) should be assigned to observe a set of
 * target bytes with as little false-positive ("noise") triggers as possible.
 *
 * The module is purely offline: neither the recorded instructions nor any other input is
 * executed, and no debugger, debug register or any other system state is touched.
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
 * The maximum number of watchpoint slots a plan may use (matches the four x86-64
 * debug-address registers).
 */
#define ZYDIS_WATCH_MAX_SLOTS           4

/**
 * The maximum number of distinct target bytes supported by this module.
 */
#define ZYDIS_WATCH_MAX_TARGET_BYTES    24

/**
 * The maximum number of execution records supported by this module.
 */
#define ZYDIS_WATCH_MAX_RECORDS         128

/**
 * The maximum number of memory accesses extracted from a single execution record.
 */
#define ZYDIS_WATCH_MAX_RECORD_ACCESSES 4

/* ============================================================================================== */
/* Enums and types                                                                                */
/* ============================================================================================== */

/* ---------------------------------------------------------------------------------------------- */
/* Access class                                                                                   */
/* ---------------------------------------------------------------------------------------------- */

/**
 * Defines the `ZydisWatchAccess` data-type.
 *
 * Bitmask describing the access class(es) of a memory access or the access class(es) a
 * target byte is watched for.
 */
typedef ZyanU8 ZydisWatchAccess;

/**
 * No access.
 */
#define ZYDIS_WATCH_ACCESS_NONE         0x00

/**
 * Read access.
 */
#define ZYDIS_WATCH_ACCESS_READ         0x01

/**
 * Write access.
 */
#define ZYDIS_WATCH_ACCESS_WRITE        0x02

/**
 * Combined read and write access (read-modify-write).
 */
#define ZYDIS_WATCH_ACCESS_READWRITE    (ZYDIS_WATCH_ACCESS_READ | ZYDIS_WATCH_ACCESS_WRITE)

/* ---------------------------------------------------------------------------------------------- */
/* Slot trigger type                                                                              */
/* ---------------------------------------------------------------------------------------------- */

/**
 * Defines the `ZydisWatchTrigger` enum.
 *
 * The trigger type of a watchpoint slot. Hardware watchpoints can either fire on writes
 * only or on reads and writes.
 */
typedef enum ZydisWatchTrigger_
{
    /**
     * The slot fires on write accesses only.
     */
    ZYDIS_WATCH_TRIGGER_WRITE = 1,
    /**
     * The slot fires on read and write accesses.
     */
    ZYDIS_WATCH_TRIGGER_READWRITE = 2,

    /**
     * Maximum value of this enum.
     */
    ZYDIS_WATCH_TRIGGER_MAX_VALUE = ZYDIS_WATCH_TRIGGER_READWRITE,
    /**
     * The minimum number of bits required to represent all values of this enum.
     */
    ZYDIS_WATCH_TRIGGER_REQUIRED_BITS = ZYAN_BITS_TO_REPRESENT(ZYDIS_WATCH_TRIGGER_MAX_VALUE)
} ZydisWatchTrigger;

/* ---------------------------------------------------------------------------------------------- */
/* GPR indices                                                                                    */
/* ---------------------------------------------------------------------------------------------- */

/**
 * Defines the `ZydisWatchGpr` enum.
 *
 * Index of a general-purpose register inside `ZydisWatchRecord.gpr` and
 * `ZydisWatchRecord.gpr_valid`.
 */
typedef enum ZydisWatchGpr_
{
    ZYDIS_WATCH_GPR_RAX,
    ZYDIS_WATCH_GPR_RCX,
    ZYDIS_WATCH_GPR_RDX,
    ZYDIS_WATCH_GPR_RBX,
    ZYDIS_WATCH_GPR_RSP,
    ZYDIS_WATCH_GPR_RBP,
    ZYDIS_WATCH_GPR_RSI,
    ZYDIS_WATCH_GPR_RDI,
    ZYDIS_WATCH_GPR_R8,
    ZYDIS_WATCH_GPR_R9,
    ZYDIS_WATCH_GPR_R10,
    ZYDIS_WATCH_GPR_R11,
    ZYDIS_WATCH_GPR_R12,
    ZYDIS_WATCH_GPR_R13,
    ZYDIS_WATCH_GPR_R14,
    ZYDIS_WATCH_GPR_R15,

    /**
     * Maximum value of this enum.
     */
    ZYDIS_WATCH_GPR_MAX_VALUE = ZYDIS_WATCH_GPR_R15,
    /**
     * The minimum number of bits required to represent all values of this enum.
     */
    ZYDIS_WATCH_GPR_REQUIRED_BITS = ZYAN_BITS_TO_REPRESENT(ZYDIS_WATCH_GPR_MAX_VALUE)
} ZydisWatchGpr;

/* ---------------------------------------------------------------------------------------------- */
/* Watchpoint slot                                                                                */
/* ---------------------------------------------------------------------------------------------- */

/**
 * Defines the `ZydisWatchSlot` struct.
 *
 * A single hardware watchpoint slot: a naturally aligned address range of 1, 2, 4 or 8
 * bytes with a trigger type.
 */
typedef struct ZydisWatchSlot_
{
    /**
     * The start address of the watched range. Aligned to `length`.
     */
    ZyanU64 address;
    /**
     * The length of the watched range in bytes (1, 2, 4 or 8).
     */
    ZyanU8 length;
    /**
     * The trigger type of the slot.
     */
    ZydisWatchTrigger trigger;
} ZydisWatchSlot;

/* ---------------------------------------------------------------------------------------------- */
/* Watch target                                                                                   */
/* ---------------------------------------------------------------------------------------------- */

/**
 * Defines the `ZydisWatchTarget` struct.
 *
 * A byte range to observe, together with the access class(es) of interest.
 */
typedef struct ZydisWatchTarget_
{
    /**
     * The start address of the byte range.
     */
    ZyanU64 address;
    /**
     * The number of bytes in the range (at least 1).
     */
    ZyanU64 size;
    /**
     * The access class(es) to observe (`ZYDIS_WATCH_ACCESS_READ`,
     * `ZYDIS_WATCH_ACCESS_WRITE` or `ZYDIS_WATCH_ACCESS_READWRITE`).
     */
    ZydisWatchAccess access;
} ZydisWatchTarget;

/* ---------------------------------------------------------------------------------------------- */
/* Execution record                                                                               */
/* ---------------------------------------------------------------------------------------------- */

/**
 * Defines the `ZydisWatchRecord` struct.
 *
 * A single recorded instruction execution: the raw instruction bytes and the
 * general-purpose register values as observed before the instruction executed.
 */
typedef struct ZydisWatchRecord_
{
    /**
     * The runtime address of the instruction. Used to compute `RIP`-relative addresses
     * (relative to the address of the next instruction).
     */
    ZyanU64 runtime_address;
    /**
     * A pointer to the raw instruction bytes.
     */
    const ZyanU8* instruction;
    /**
     * The number of instruction bytes available at `instruction` (1 to 15).
     */
    ZyanU8 instruction_length;
    /**
     * The values of the 16 general-purpose registers (indexed by `ZydisWatchGpr`) before
     * the instruction executed. Only entries with the corresponding bit set in
     * `gpr_valid` may be used.
     */
    ZyanU64 gpr[16];
    /**
     * Bitmask of valid entries in `gpr`. Bit `i` corresponds to `ZydisWatchGpr` value `i`.
     */
    ZyanU16 gpr_valid;
} ZydisWatchRecord;

/* ---------------------------------------------------------------------------------------------- */
/* Memory access                                                                                  */
/* ---------------------------------------------------------------------------------------------- */

/**
 * Defines the `ZydisWatchMemAccess` struct.
 *
 * A single concrete memory access derived from an execution record.
 */
typedef struct ZydisWatchMemAccess_
{
    /**
     * The start address of the accessed range.
     */
    ZyanU64 address;
    /**
     * The size of the accessed range in bytes (1, 2, 4 or 8).
     */
    ZyanU8 size;
    /**
     * The access class (`ZYDIS_WATCH_ACCESS_READ`, `ZYDIS_WATCH_ACCESS_WRITE` or
     * `ZYDIS_WATCH_ACCESS_READWRITE` for read-modify-write accesses).
     */
    ZydisWatchAccess access;
} ZydisWatchMemAccess;

/* ---------------------------------------------------------------------------------------------- */
/* Diagnostics                                                                                    */
/* ---------------------------------------------------------------------------------------------- */

/**
 * `record` field value signaling that the failure is not tied to a specific record.
 */
#define ZYDIS_WATCH_DIAG_NO_RECORD      ((ZyanUSize)-1)

/**
 * `operand` field value signaling that the failure is not tied to a specific operand.
 */
#define ZYDIS_WATCH_DIAG_NO_OPERAND     0xFF

/**
 * Defines the `ZydisWatchPlanDiag` struct.
 *
 * Optional diagnostic output that pinpoints the position of a record/operand that could
 * not be processed.
 */
typedef struct ZydisWatchPlanDiag_
{
    /**
     * The index of the execution record that caused the failure or
     * `ZYDIS_WATCH_DIAG_NO_RECORD`.
     */
    ZyanUSize record;
    /**
     * The index of the operand inside the failing record or `ZYDIS_WATCH_DIAG_NO_OPERAND`.
     */
    ZyanU8 operand;
} ZydisWatchPlanDiag;

/* ---------------------------------------------------------------------------------------------- */
/* Plan                                                                                           */
/* ---------------------------------------------------------------------------------------------- */

/**
 * The record performs a genuine target access (an access of a watched class on at least
 * one target byte).
 */
#define ZYDIS_WATCH_RECORD_FLAG_TARGET  0x01

/**
 * The record is noise: it triggers at least one slot of the plan without performing a
 * genuine target access.
 */
#define ZYDIS_WATCH_RECORD_FLAG_NOISE   0x02

/**
 * Defines the `ZydisWatchPlan` struct.
 *
 * The resulting watchpoint plan together with the evidence needed to explain it:
 * which slots cover which target byte and why each noise record triggers.
 */
typedef struct ZydisWatchPlan_
{
    /**
     * The number of slots used by the plan (0 to `ZYDIS_WATCH_MAX_SLOTS`).
     */
    ZyanU8 slot_count;
    /**
     * The slots of the plan, sorted by (`address`, `length`, `trigger`).
     */
    ZydisWatchSlot slots[ZYDIS_WATCH_MAX_SLOTS];
    /**
     * `ZYAN_TRUE` if every target byte is covered by at least one slot with a sufficient
     * trigger type.
     */
    ZyanBool feasible;
    /**
     * The number of distinct noise records (records triggering the plan without a genuine
     * target access).
     */
    ZyanU32 noise_count;
    /**
     * The total number of bytes watched by all slots (sum of slot lengths).
     */
    ZyanU32 watched_bytes;
    /**
     * The number of distinct target bytes (the expanded, sorted and deduplicated target
     * ranges).
     */
    ZyanU8 target_count;
    /**
     * The addresses of the distinct target bytes, sorted ascending.
     */
    ZyanU64 target_addresses[ZYDIS_WATCH_MAX_TARGET_BYTES];
    /**
     * The watched access class(es) of each distinct target byte.
     */
    ZydisWatchAccess target_access[ZYDIS_WATCH_MAX_TARGET_BYTES];
    /**
     * For each distinct target byte: bitmask of the slots (bit `i` = `slots[i]`) covering
     * it with a sufficient trigger type.
     */
    ZyanU8 target_slots[ZYDIS_WATCH_MAX_TARGET_BYTES];
    /**
     * For each record: bitmask of the slots (bit `i` = `slots[i]`) triggered by the
     * record. A record hitting multiple slots still counts as a single noise record.
     */
    ZyanU8 record_triggered[ZYDIS_WATCH_MAX_RECORDS];
    /**
     * For each record: `ZYDIS_WATCH_RECORD_FLAG_*` bitmask.
     */
    ZyanU8 record_flags[ZYDIS_WATCH_MAX_RECORDS];
} ZydisWatchPlan;

/* ============================================================================================== */
/* Exported functions                                                                             */
/* ============================================================================================== */

/**
 * @addtogroup watchplan WatchPlan
 * Offline hardware-watchpoint planning based on recorded instruction executions.
 *
 * All functions decode the recorded instruction bytes with the production decoder and
 * evaluate addresses with the production address-calculation routines. Inputs are never
 * executed.
 * @{
 */

/**
 * Extracts the concrete memory accesses of a single execution record.
 *
 * @param   record          A pointer to the `ZydisWatchRecord` struct.
 * @param   accesses        A pointer to an array of at least
 *                          `ZYDIS_WATCH_MAX_RECORD_ACCESSES` `ZydisWatchMemAccess` structs
 *                          receiving the extracted accesses.
 * @param   access_count    A pointer to a value receiving the number of extracted
 *                          accesses (0 for instructions without a memory access, e.g.
 *                          `LEA` or register-only instructions).
 * @param   diag            An optional pointer to a `ZydisWatchPlanDiag` struct receiving
 *                          the failing operand index on error (may be `ZYAN_NULL`).
 *
 * @return  `ZYAN_STATUS_SUCCESS` on success, `ZYDIS_STATUS_WATCH_UNSUPPORTED` if the
 *          record can not be evaluated with the information provided (unsupported
 *          instruction, string-repeat semantics, non-zero segment base or missing
 *          register values), `ZYDIS_STATUS_WATCH_OVERFLOW` if an address computation
 *          overflows, or `ZYAN_STATUS_INVALID_ARGUMENT` for malformed arguments.
 *
 * Supported records are 64-bit-mode scalar `MOV` (including `MOVZX`/`MOVSX`/`MOVSXD`),
 * integer arithmetic and `XCHG`-family instructions with explicit memory operands of
 * 1, 2, 4 or 8 bytes width. `LEA` is supported and yields no memory access.
 * `RIP`-relative addressing is resolved against the address of the next instruction;
 * 32-bit address-width is wrapped at 32 bits and zero-extended.
 */
ZYDIS_EXPORT ZyanStatus ZydisWatchRecordAccesses(const ZydisWatchRecord* record,
    ZydisWatchMemAccess* accesses, ZyanU8* access_count, ZydisWatchPlanDiag* diag);

/**
 * Computes an optimal watchpoint plan for the given targets and execution records.
 *
 * @param   records         A pointer to an array of `ZydisWatchRecord` structs (at most
 *                          `ZYDIS_WATCH_MAX_RECORDS` entries, may be `ZYAN_NULL` if
 *                          `record_count` is 0).
 * @param   record_count    The number of execution records.
 * @param   targets         A pointer to an array of `ZydisWatchTarget` structs (may be
 *                          `ZYAN_NULL` if `target_count` is 0). The expanded ranges must
 *                          not exceed `ZYDIS_WATCH_MAX_TARGET_BYTES` distinct bytes.
 * @param   target_count    The number of target ranges.
 * @param   max_slots       The maximum number of slots the plan may use (at most
 *                          `ZYDIS_WATCH_MAX_SLOTS`).
 * @param   plan            A pointer to a `ZydisWatchPlan` struct receiving the plan and
 *                          its explanation.
 * @param   diag            An optional pointer to a `ZydisWatchPlanDiag` struct receiving
 *                          the position of a record that could not be processed (may be
 *                          `ZYAN_NULL`).
 *
 * @return  `ZYAN_STATUS_SUCCESS` on success,
 *          `ZYDIS_STATUS_WATCH_INFEASIBLE` if the targets can not be covered within
 *          `max_slots` slots, `ZYDIS_STATUS_WATCH_UNSUPPORTED` if a record can not be
 *          evaluated with the information provided, `ZYDIS_STATUS_WATCH_OVERFLOW` if an
 *          address computation overflows, or `ZYAN_STATUS_INVALID_ARGUMENT` for
 *          malformed arguments.
 *
 * Candidate slots are all naturally aligned 1/2/4/8-byte ranges containing at least one
 * target byte, each with a write or read-write trigger. The plan minimizes the number of
 * distinct noise records (records triggering a slot without performing a genuine target
 * access; a record hitting multiple slots counts once). Ties are broken by fewer slots,
 * fewer total watched bytes and finally by the lexicographic order of the slot list
 * sorted by (address, length, trigger).
 */
ZYDIS_EXPORT ZyanStatus ZydisWatchPlanCreate(const ZydisWatchRecord* records,
    ZyanUSize record_count, const ZydisWatchTarget* targets, ZyanUSize target_count,
    ZyanU8 max_slots, ZydisWatchPlan* plan, ZydisWatchPlanDiag* diag);

/**
 * Re-evaluates an explicit slot assignment against the given targets and records.
 *
 * @param   records         A pointer to an array of `ZydisWatchRecord` structs.
 * @param   record_count    The number of execution records.
 * @param   targets         A pointer to an array of `ZydisWatchTarget` structs.
 * @param   target_count    The number of target ranges.
 * @param   slots           A pointer to an array of `ZydisWatchSlot` structs (may be
 *                          `ZYAN_NULL` if `slot_count` is 0).
 * @param   slot_count      The number of slots (at most `ZYDIS_WATCH_MAX_SLOTS`).
 * @param   plan            A pointer to a `ZydisWatchPlan` struct receiving the evaluated
 *                          plan and its explanation. The `feasible` field reports
 *                          whether all target bytes are covered.
 * @param   diag            An optional pointer to a `ZydisWatchPlanDiag` struct (may be
 *                          `ZYAN_NULL`).
 *
 * @return  `ZYAN_STATUS_SUCCESS` on success (even if the slots do not cover all targets;
 *          inspect `plan->feasible`), `ZYDIS_STATUS_WATCH_UNSUPPORTED`,
 *          `ZYDIS_STATUS_WATCH_OVERFLOW` or `ZYAN_STATUS_INVALID_ARGUMENT` on failure.
 *
 * Re-applying a plan created by `ZydisWatchPlanCreate` to the same records and targets
 * with this function yields the same cost and explanation.
 */
ZYDIS_EXPORT ZyanStatus ZydisWatchPlanEvaluate(const ZydisWatchRecord* records,
    ZyanUSize record_count, const ZydisWatchTarget* targets, ZyanUSize target_count,
    const ZydisWatchSlot* slots, ZyanUSize slot_count, ZydisWatchPlan* plan,
    ZydisWatchPlanDiag* diag);

/**
 * @}
 */

/* ============================================================================================== */

#ifdef __cplusplus
}
#endif

#endif /* ZYDIS_WATCHPLAN_H */
