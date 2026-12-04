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

#include <Zydis/WatchPlan.h>

#if !defined(ZYDIS_DISABLE_DECODER) && !defined(ZYDIS_MINIMAL_MODE)

#include <Zycore/LibC.h>
#include <Zydis/Decoder.h>
#include <Zydis/Register.h>
#include <Zydis/Utils.h>

/* ============================================================================================== */
/* Internal types                                                                                 */
/* ============================================================================================== */

/* ---------------------------------------------------------------------------------------------- */
/* Access                                                                                         */
/* ---------------------------------------------------------------------------------------------- */

/**
 * A single concrete memory access extracted from an execution record.
 */
typedef struct ZydisWatchAccessEntry_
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
     * The access class bitmask (`ZYDIS_WATCH_ACCESS_*`).
     */
    ZyanU8 mask;
} ZydisWatchAccessEntry;

/* ---------------------------------------------------------------------------------------------- */
/* Context                                                                                        */
/* ---------------------------------------------------------------------------------------------- */

/**
 * Shared evaluation context: expanded targets and per-record accesses.
 */
typedef struct ZydisWatchContext_
{
    /**
     * The number of distinct target bytes.
     */
    ZyanU32 target_count;
    /**
     * The addresses of the distinct target bytes, sorted ascending.
     */
    ZyanU64 target_addr[ZYDIS_WATCH_MAX_TARGET_BYTES];
    /**
     * The watched access class(es) of each distinct target byte.
     */
    ZyanU8 target_req[ZYDIS_WATCH_MAX_TARGET_BYTES];
    /**
     * The number of execution records.
     */
    ZyanUSize record_count;
    /**
     * The number of memory accesses extracted from each record.
     */
    ZyanU8 access_count[ZYDIS_WATCH_MAX_RECORDS];
    /**
     * The memory accesses extracted from each record.
     */
    ZydisWatchAccessEntry accesses[ZYDIS_WATCH_MAX_RECORDS][ZYDIS_WATCH_MAX_RECORD_ACCESSES];
    /**
     * Per record: the record performs a genuine target access.
     */
    ZyanU8 record_true[ZYDIS_WATCH_MAX_RECORDS];
} ZydisWatchContext;

/* ---------------------------------------------------------------------------------------------- */
/* Candidate slot                                                                                 */
/* ---------------------------------------------------------------------------------------------- */

/**
 * The maximum number of candidate slots (24 target bytes * 4 lengths * 2 trigger types).
 */
#define ZYDIS_WATCH_MAX_CANDIDATES \
    (ZYDIS_WATCH_MAX_TARGET_BYTES * 4 * 2)

/**
 * A candidate slot with precomputed coverage and trigger information.
 */
typedef struct ZydisWatchCandidate_
{
    /**
     * The start address of the candidate range (naturally aligned to `length`).
     */
    ZyanU64 address;
    /**
     * The length of the candidate range in bytes (1, 2, 4 or 8).
     */
    ZyanU8 length;
    /**
     * The trigger type of the candidate.
     */
    ZyanU8 trigger;
    /**
     * Bitmask of the distinct target bytes covered by this candidate with a sufficient
     * trigger type.
     */
    ZyanU32 coverage;
    /**
     * Bitmask of the records (0-63) triggering this candidate.
     */
    ZyanU64 triggered_lo;
    /**
     * Bitmask of the records (64-127) triggering this candidate.
     */
    ZyanU64 triggered_hi;
} ZydisWatchCandidate;

/* ============================================================================================== */
/* Internal functions                                                                             */
/* ============================================================================================== */

/* ---------------------------------------------------------------------------------------------- */
/* Misc                                                                                           */
/* ---------------------------------------------------------------------------------------------- */

/**
 * Returns the number of set bits in the given value.
 */
static ZyanU32 ZydisWatchPopcount64(ZyanU64 value)
{
    ZyanU32 count = 0;
    while (value)
    {
        value &= value - 1;
        ++count;
    }
    return count;
}

/**
 * Checks, if the given mnemonic belongs to the supported instruction set.
 */
static ZyanBool ZydisWatchIsSupportedMnemonic(ZydisMnemonic mnemonic)
{
    switch (mnemonic)
    {
    case ZYDIS_MNEMONIC_MOV:
    case ZYDIS_MNEMONIC_MOVZX:
    case ZYDIS_MNEMONIC_MOVSX:
    case ZYDIS_MNEMONIC_MOVSXD:
    case ZYDIS_MNEMONIC_ADD:
    case ZYDIS_MNEMONIC_OR:
    case ZYDIS_MNEMONIC_ADC:
    case ZYDIS_MNEMONIC_SBB:
    case ZYDIS_MNEMONIC_AND:
    case ZYDIS_MNEMONIC_SUB:
    case ZYDIS_MNEMONIC_XOR:
    case ZYDIS_MNEMONIC_CMP:
    case ZYDIS_MNEMONIC_TEST:
    case ZYDIS_MNEMONIC_INC:
    case ZYDIS_MNEMONIC_DEC:
    case ZYDIS_MNEMONIC_NEG:
    case ZYDIS_MNEMONIC_NOT:
    case ZYDIS_MNEMONIC_SHL:
    case ZYDIS_MNEMONIC_SHR:
    case ZYDIS_MNEMONIC_SAR:
    case ZYDIS_MNEMONIC_XCHG:
    case ZYDIS_MNEMONIC_XADD:
        return ZYAN_TRUE;
    default:
        return ZYAN_FALSE;
    }
}

/* ---------------------------------------------------------------------------------------------- */
/* Record extraction                                                                              */
/* ---------------------------------------------------------------------------------------------- */

/**
 * Fills a `ZydisRegisterContext` with the general-purpose register values of the given
 * record.
 */
static void ZydisWatchFillRegisterContext(const ZydisWatchRecord* record,
    ZydisRegisterContext* reg_context)
{
    ZYAN_MEMSET(reg_context, 0, sizeof(*reg_context));
    for (ZyanU8 id = 0; id < 16; ++id)
    {
        const ZyanU64 value = record->gpr[id];
        reg_context->values[ZydisRegisterEncode(ZYDIS_REGCLASS_GPR64, id)] = value;
        reg_context->values[ZydisRegisterEncode(ZYDIS_REGCLASS_GPR32, id)] =
            value & 0xFFFFFFFFULL;
        reg_context->values[ZydisRegisterEncode(ZYDIS_REGCLASS_GPR16, id)] =
            value & 0xFFFFULL;
        reg_context->values[ZydisRegisterEncode(ZYDIS_REGCLASS_GPR8, id)] =
            value & 0xFFULL;
    }
}

/**
 * Checks, if the given register may be used for address computation and its value is
 * provided by the record.
 */
static ZyanBool ZydisWatchCheckRegister(const ZydisWatchRecord* record, ZydisRegister reg,
    ZyanBool allow_ip)
{
    if (reg == ZYDIS_REGISTER_NONE)
    {
        return ZYAN_TRUE;
    }
    if (allow_ip && (reg == ZYDIS_REGISTER_RIP))
    {
        return ZYAN_TRUE;
    }
    const ZydisRegisterClass reg_class = ZydisRegisterGetClass(reg);
    if ((reg_class != ZYDIS_REGCLASS_GPR64) && (reg_class != ZYDIS_REGCLASS_GPR32) &&
        (reg_class != ZYDIS_REGCLASS_GPR16))
    {
        return ZYAN_FALSE;
    }
    const ZyanI8 id = ZydisRegisterGetId(reg);
    if ((id < 0) || (id > ZYDIS_WATCH_GPR_MAX_VALUE))
    {
        return ZYAN_FALSE;
    }
    return (record->gpr_valid & (1u << id)) != 0;
}

/**
 * Extracts the concrete memory accesses of a single execution record.
 */
static ZyanStatus ZydisWatchExtractRecord(const ZydisDecoder* decoder,
    const ZydisWatchRecord* record, ZydisWatchAccessEntry* accesses, ZyanU8* access_count,
    ZyanU8* fail_operand)
{
    *access_count = 0;
    *fail_operand = ZYDIS_WATCH_DIAG_NO_OPERAND;

    if (!record->instruction || (record->instruction_length == 0) ||
        (record->instruction_length > ZYDIS_MAX_INSTRUCTION_LENGTH))
    {
        return ZYAN_STATUS_INVALID_ARGUMENT;
    }

    ZydisDecodedInstruction instruction;
    ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];
    if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(decoder, record->instruction,
            record->instruction_length, &instruction, operands)))
    {
        return ZYDIS_STATUS_WATCH_UNSUPPORTED;
    }

    // String-repeat semantics can not be resolved from a single record.
    if (instruction.attributes &
        (ZYDIS_ATTRIB_HAS_REP | ZYDIS_ATTRIB_HAS_REPE | ZYDIS_ATTRIB_HAS_REPNE))
    {
        return ZYDIS_STATUS_WATCH_UNSUPPORTED;
    }

    // `LEA` only generates an address and does not access memory.
    if (instruction.mnemonic == ZYDIS_MNEMONIC_LEA)
    {
        return ZYAN_STATUS_SUCCESS;
    }

    if (!ZydisWatchIsSupportedMnemonic(instruction.mnemonic))
    {
        return ZYDIS_STATUS_WATCH_UNSUPPORTED;
    }

    ZydisRegisterContext reg_context;
    ZyanBool reg_context_ready = ZYAN_FALSE;

    for (ZyanU8 i = 0; i < instruction.operand_count; ++i)
    {
        const ZydisDecodedOperand* operand = &operands[i];
        if (operand->type != ZYDIS_OPERAND_TYPE_MEMORY)
        {
            continue;
        }
        if (operand->mem.type == ZYDIS_MEMOP_TYPE_AGEN)
        {
            // Address-generation only, no real memory access.
            continue;
        }
        if (operand->mem.type != ZYDIS_MEMOP_TYPE_MEM)
        {
            *fail_operand = i;
            return ZYDIS_STATUS_WATCH_UNSUPPORTED;
        }

        // Access class. Conditional accesses can not be resolved offline.
        if (operand->actions &
            (ZYDIS_OPERAND_ACTION_CONDREAD | ZYDIS_OPERAND_ACTION_CONDWRITE))
        {
            *fail_operand = i;
            return ZYDIS_STATUS_WATCH_UNSUPPORTED;
        }
        ZyanU8 mask = ZYDIS_WATCH_ACCESS_NONE;
        if (operand->actions & ZYDIS_OPERAND_ACTION_MASK_READ)
        {
            mask |= ZYDIS_WATCH_ACCESS_READ;
        }
        if (operand->actions & ZYDIS_OPERAND_ACTION_MASK_WRITE)
        {
            mask |= ZYDIS_WATCH_ACCESS_WRITE;
        }
        if (mask == ZYDIS_WATCH_ACCESS_NONE)
        {
            *fail_operand = i;
            return ZYDIS_STATUS_WATCH_UNSUPPORTED;
        }

        // Access width.
        ZyanU8 size;
        switch (operand->size)
        {
        case  8: size = 1; break;
        case 16: size = 2; break;
        case 32: size = 4; break;
        case 64: size = 8; break;
        default:
            *fail_operand = i;
            return ZYDIS_STATUS_WATCH_UNSUPPORTED;
        }

        // Segment base. Only zero-based segments are representable in 64-bit mode
        // without additional record information.
        switch (operand->mem.segment)
        {
        case ZYDIS_REGISTER_NONE:
        case ZYDIS_REGISTER_ES:
        case ZYDIS_REGISTER_CS:
        case ZYDIS_REGISTER_SS:
        case ZYDIS_REGISTER_DS:
            break;
        default:
            *fail_operand = i;
            return ZYDIS_STATUS_WATCH_UNSUPPORTED;
        }

        // Register availability.
        if (!ZydisWatchCheckRegister(record, operand->mem.base, ZYAN_TRUE) ||
            !ZydisWatchCheckRegister(record, operand->mem.index, ZYAN_FALSE))
        {
            *fail_operand = i;
            return ZYDIS_STATUS_WATCH_UNSUPPORTED;
        }
        if (!reg_context_ready)
        {
            ZydisWatchFillRegisterContext(record, &reg_context);
            reg_context_ready = ZYAN_TRUE;
        }

        ZyanU64 address;
        if (!ZYAN_SUCCESS(ZydisCalcAbsoluteAddressEx(&instruction, operand,
                record->runtime_address, &reg_context, &address)))
        {
            *fail_operand = i;
            return ZYDIS_STATUS_WATCH_UNSUPPORTED;
        }

        // The accessed range must be representable.
        if (address > ZYAN_UINT64_MAX - (ZyanU64)(size - 1))
        {
            *fail_operand = i;
            return ZYDIS_STATUS_WATCH_OVERFLOW;
        }

        if (*access_count >= ZYDIS_WATCH_MAX_RECORD_ACCESSES)
        {
            *fail_operand = i;
            return ZYDIS_STATUS_WATCH_UNSUPPORTED;
        }
        accesses[*access_count].address = address;
        accesses[*access_count].size = size;
        accesses[*access_count].mask = mask;
        ++(*access_count);
    }

    return ZYAN_STATUS_SUCCESS;
}

/* ---------------------------------------------------------------------------------------------- */
/* Target expansion                                                                               */
/* ---------------------------------------------------------------------------------------------- */

/**
 * Expands the target ranges into a sorted set of distinct target bytes.
 */
static ZyanStatus ZydisWatchExpandTargets(const ZydisWatchTarget* targets,
    ZyanUSize target_count, ZydisWatchContext* context)
{
    context->target_count = 0;
    for (ZyanUSize t = 0; t < target_count; ++t)
    {
        const ZydisWatchTarget* target = &targets[t];
        if ((target->access == ZYDIS_WATCH_ACCESS_NONE) ||
            (target->access & ~ZYDIS_WATCH_ACCESS_READWRITE) ||
            (target->size == 0) ||
            (target->size > ZYDIS_WATCH_MAX_TARGET_BYTES))
        {
            return ZYAN_STATUS_INVALID_ARGUMENT;
        }
        if (target->address > ZYAN_UINT64_MAX - (target->size - 1))
        {
            return ZYDIS_STATUS_WATCH_OVERFLOW;
        }
        for (ZyanU64 i = 0; i < target->size; ++i)
        {
            const ZyanU64 address = target->address + i;
            ZyanU32 pos = 0;
            while ((pos < context->target_count) && (context->target_addr[pos] < address))
            {
                ++pos;
            }
            if ((pos < context->target_count) && (context->target_addr[pos] == address))
            {
                context->target_req[pos] |= target->access;
                continue;
            }
            if (context->target_count >= ZYDIS_WATCH_MAX_TARGET_BYTES)
            {
                return ZYAN_STATUS_INVALID_ARGUMENT;
            }
            for (ZyanU32 j = context->target_count; j > pos; --j)
            {
                context->target_addr[j] = context->target_addr[j - 1];
                context->target_req[j] = context->target_req[j - 1];
            }
            context->target_addr[pos] = address;
            context->target_req[pos] = target->access;
            ++context->target_count;
        }
    }
    return ZYAN_STATUS_SUCCESS;
}

/* ---------------------------------------------------------------------------------------------- */
/* Record processing                                                                              */
/* ---------------------------------------------------------------------------------------------- */

/**
 * Extracts the accesses of all records and computes the genuine-target-access flags.
 */
static ZyanStatus ZydisWatchExtractAll(const ZydisDecoder* decoder,
    const ZydisWatchRecord* records, ZyanUSize record_count, ZydisWatchContext* context,
    ZydisWatchPlanDiag* diag)
{
    context->record_count = record_count;
    for (ZyanUSize r = 0; r < record_count; ++r)
    {
        ZyanU8 fail_operand;
        const ZyanStatus status = ZydisWatchExtractRecord(decoder, &records[r],
            context->accesses[r], &context->access_count[r], &fail_operand);
        if (!ZYAN_SUCCESS(status))
        {
            if (diag)
            {
                diag->record = r;
                diag->operand = fail_operand;
            }
            return status;
        }
    }

    for (ZyanUSize r = 0; r < record_count; ++r)
    {
        context->record_true[r] = ZYAN_FALSE;
        for (ZyanU8 a = 0; a < context->access_count[r]; ++a)
        {
            const ZydisWatchAccessEntry* access = &context->accesses[r][a];
            for (ZyanU32 i = 0; i < context->target_count; ++i)
            {
                const ZyanU64 address = context->target_addr[i];
                if ((address >= access->address) &&
                    (address - access->address < access->size) &&
                    (access->mask & context->target_req[i]))
                {
                    context->record_true[r] = ZYAN_TRUE;
                    break;
                }
            }
            if (context->record_true[r])
            {
                break;
            }
        }
    }
    return ZYAN_STATUS_SUCCESS;
}

/* ---------------------------------------------------------------------------------------------- */
/* Slot semantics                                                                                 */
/* ---------------------------------------------------------------------------------------------- */

/**
 * Checks, if a slot covers a target byte with a sufficient trigger type.
 */
static ZyanBool ZydisWatchSlotCoversTarget(ZyanU64 slot_address, ZyanU8 slot_length,
    ZyanU8 trigger, ZyanU64 target_address, ZyanU8 requirement)
{
    if ((target_address < slot_address) ||
        (target_address - slot_address >= slot_length))
    {
        return ZYAN_FALSE;
    }
    if (requirement & ZYDIS_WATCH_ACCESS_READ)
    {
        // Hardware has no read-only watchpoint: a read/write trigger is required.
        return trigger == ZYDIS_WATCH_TRIGGER_READWRITE;
    }
    // Write-only requirements are covered by both trigger types.
    return ZYAN_TRUE;
}

/**
 * Checks, if a memory access triggers a slot.
 */
static ZyanBool ZydisWatchSlotTriggeredBy(ZyanU64 slot_address, ZyanU8 slot_length,
    ZyanU8 trigger, const ZydisWatchAccessEntry* access)
{
    // Last-byte comparison: both ranges are known to not overflow the address space.
    const ZyanU64 slot_last = slot_address + (ZyanU64)slot_length - 1;
    const ZyanU64 access_last = access->address + (ZyanU64)access->size - 1;
    if ((access->address > slot_last) || (slot_address > access_last))
    {
        return ZYAN_FALSE;
    }
    if (trigger == ZYDIS_WATCH_TRIGGER_READWRITE)
    {
        return ZYAN_TRUE;
    }
    return (access->mask & ZYDIS_WATCH_ACCESS_WRITE) != 0;
}

/* ---------------------------------------------------------------------------------------------- */
/* Candidate slots                                                                                */
/* ---------------------------------------------------------------------------------------------- */

/**
 * Compares two candidates by (address, length, trigger).
 */
static ZyanI32 ZydisWatchCompareCandidates(const ZydisWatchCandidate* a,
    const ZydisWatchCandidate* b)
{
    if (a->address != b->address)
    {
        return (a->address < b->address) ? -1 : 1;
    }
    if (a->length != b->length)
    {
        return (a->length < b->length) ? -1 : 1;
    }
    if (a->trigger != b->trigger)
    {
        return (a->trigger < b->trigger) ? -1 : 1;
    }
    return 0;
}

/**
 * Generates all candidate slots: naturally aligned 1/2/4/8-byte ranges containing at
 * least one target byte, each with a write and a read-write trigger. The result is
 * sorted by (address, length, trigger) and free of duplicates.
 */
static ZyanU32 ZydisWatchGenerateCandidates(const ZydisWatchContext* context,
    ZydisWatchCandidate* candidates)
{
    ZyanU32 count = 0;
    for (ZyanU32 i = 0; i < context->target_count; ++i)
    {
        for (ZyanU8 li = 0; li < 4; ++li)
        {
            const ZyanU8 length = (ZyanU8)(1u << li);
            const ZyanU64 address =
                context->target_addr[i] & ~((ZyanU64)length - 1);
            for (ZyanU8 trigger = ZYDIS_WATCH_TRIGGER_WRITE;
                 trigger <= ZYDIS_WATCH_TRIGGER_READWRITE; ++trigger)
            {
                ZyanBool duplicate = ZYAN_FALSE;
                for (ZyanU32 j = 0; j < count; ++j)
                {
                    if ((candidates[j].address == address) &&
                        (candidates[j].length == length) &&
                        (candidates[j].trigger == trigger))
                    {
                        duplicate = ZYAN_TRUE;
                        break;
                    }
                }
                if (duplicate)
                {
                    continue;
                }
                candidates[count].address = address;
                candidates[count].length = length;
                candidates[count].trigger = trigger;
                ++count;
            }
        }
    }

    // Insertion sort (the candidate count is small).
    for (ZyanU32 i = 1; i < count; ++i)
    {
        const ZydisWatchCandidate key = candidates[i];
        ZyanU32 j = i;
        while ((j > 0) && (ZydisWatchCompareCandidates(&candidates[j - 1], &key) > 0))
        {
            candidates[j] = candidates[j - 1];
            --j;
        }
        candidates[j] = key;
    }
    return count;
}

/**
 * Computes the coverage and trigger bitmasks of all candidates.
 */
static void ZydisWatchAnalyzeCandidates(const ZydisWatchContext* context,
    ZydisWatchCandidate* candidates, ZyanU32 candidate_count)
{
    for (ZyanU32 c = 0; c < candidate_count; ++c)
    {
        ZydisWatchCandidate* candidate = &candidates[c];
        candidate->coverage = 0;
        candidate->triggered_lo = 0;
        candidate->triggered_hi = 0;

        for (ZyanU32 i = 0; i < context->target_count; ++i)
        {
            if (ZydisWatchSlotCoversTarget(candidate->address, candidate->length,
                    candidate->trigger, context->target_addr[i], context->target_req[i]))
            {
                candidate->coverage |= 1u << i;
            }
        }

        for (ZyanUSize r = 0; r < context->record_count; ++r)
        {
            for (ZyanU8 a = 0; a < context->access_count[r]; ++a)
            {
                if (ZydisWatchSlotTriggeredBy(candidate->address, candidate->length,
                        candidate->trigger, &context->accesses[r][a]))
                {
                    if (r < 64)
                    {
                        candidate->triggered_lo |= 1ULL << r;
                    }
                    else
                    {
                        candidate->triggered_hi |= 1ULL << (r - 64);
                    }
                    break;
                }
            }
        }
    }
}

/* ---------------------------------------------------------------------------------------------- */
/* Search                                                                                         */
/* ---------------------------------------------------------------------------------------------- */

/**
 * The result of the plan search.
 */
typedef struct ZydisWatchSearchResult_
{
    /**
     * Signals, if a feasible plan was found.
     */
    ZyanBool found;
    /**
     * The number of distinct noise records of the best plan.
     */
    ZyanU32 noise;
    /**
     * The number of slots of the best plan.
     */
    ZyanU8 slot_count;
    /**
     * The total number of watched bytes of the best plan.
     */
    ZyanU32 watched_bytes;
    /**
     * The candidate indices of the best plan, sorted ascending.
     */
    ZyanU32 combo[ZYDIS_WATCH_MAX_SLOTS];
} ZydisWatchSearchResult;

/**
 * Advances the given index combination to the next one in lexicographic order.
 */
static ZyanBool ZydisWatchNextCombination(ZyanU32* indices, ZyanU8 k, ZyanU32 n)
{
    ZyanI8 i = (ZyanI8)k - 1;
    while ((i >= 0) && (indices[i] >= n - k + (ZyanU32)i))
    {
        --i;
    }
    if (i < 0)
    {
        return ZYAN_FALSE;
    }
    ++indices[i];
    for (ZyanU8 j = (ZyanU8)i + 1; j < k; ++j)
    {
        indices[j] = indices[j - 1] + 1;
    }
    return ZYAN_TRUE;
}

/**
 * Exhaustively searches all slot combinations up to `max_slots` for the optimal plan.
 *
 * The primary objective is the number of distinct noise records. Ties are broken by
 * fewer slots, fewer total watched bytes and the lexicographic order of the slot list
 * sorted by (address, length, trigger). Candidates are sorted, combinations are
 * enumerated in ascending index order and only strict improvements replace the current
 * best, so the first best combination is the lexicographically smallest one.
 */
static void ZydisWatchSearch(const ZydisWatchContext* context,
    const ZydisWatchCandidate* candidates, ZyanU32 candidate_count, ZyanU8 max_slots,
    ZydisWatchSearchResult* result)
{
    ZYAN_MEMSET(result, 0, sizeof(*result));

    const ZyanU32 full_coverage = (1u << context->target_count) - 1;

    ZyanU64 true_lo = 0;
    ZyanU64 true_hi = 0;
    for (ZyanUSize r = 0; r < context->record_count; ++r)
    {
        if (context->record_true[r])
        {
            if (r < 64)
            {
                true_lo |= 1ULL << r;
            }
            else
            {
                true_hi |= 1ULL << (r - 64);
            }
        }
    }

    ZyanU8 max_k = max_slots;
    if (max_k > ZYDIS_WATCH_MAX_SLOTS)
    {
        max_k = ZYDIS_WATCH_MAX_SLOTS;
    }
    if (max_k > candidate_count)
    {
        max_k = (ZyanU8)candidate_count;
    }

    ZyanU32 indices[ZYDIS_WATCH_MAX_SLOTS];
    for (ZyanU8 k = 1; k <= max_k; ++k)
    {
        for (ZyanU8 j = 0; j < k; ++j)
        {
            indices[j] = j;
        }
        for (;;)
        {
            ZyanU32 coverage = 0;
            ZyanU64 triggered_lo = 0;
            ZyanU64 triggered_hi = 0;
            ZyanU32 watched_bytes = 0;
            for (ZyanU8 j = 0; j < k; ++j)
            {
                const ZydisWatchCandidate* candidate = &candidates[indices[j]];
                coverage |= candidate->coverage;
                triggered_lo |= candidate->triggered_lo;
                triggered_hi |= candidate->triggered_hi;
                watched_bytes += candidate->length;
            }
            if (coverage == full_coverage)
            {
                const ZyanU32 noise =
                    ZydisWatchPopcount64(triggered_lo & ~true_lo) +
                    ZydisWatchPopcount64(triggered_hi & ~true_hi);
                if (!result->found || (noise < result->noise) ||
                    ((noise == result->noise) &&
                        ((k < result->slot_count) ||
                            ((k == result->slot_count) &&
                                (watched_bytes < result->watched_bytes)))))
                {
                    result->found = ZYAN_TRUE;
                    result->noise = noise;
                    result->slot_count = k;
                    result->watched_bytes = watched_bytes;
                    for (ZyanU8 j = 0; j < k; ++j)
                    {
                        result->combo[j] = indices[j];
                    }
                }
            }
            if (!ZydisWatchNextCombination(indices, k, candidate_count))
            {
                break;
            }
        }
    }
}

/* ---------------------------------------------------------------------------------------------- */
/* Plan construction                                                                              */
/* ---------------------------------------------------------------------------------------------- */

/**
 * Fills the plan struct (including the explanation) for the given slots.
 */
static void ZydisWatchFillPlan(const ZydisWatchContext* context,
    const ZydisWatchSlot* slots, ZyanU8 slot_count, ZydisWatchPlan* plan)
{
    ZYAN_MEMSET(plan, 0, sizeof(*plan));

    plan->slot_count = slot_count;
    plan->target_count = (ZyanU8)context->target_count;

    ZyanU32 watched_bytes = 0;
    for (ZyanU8 j = 0; j < slot_count; ++j)
    {
        plan->slots[j] = slots[j];
        watched_bytes += slots[j].length;
    }
    plan->watched_bytes = watched_bytes;

    plan->feasible = ZYAN_TRUE;
    for (ZyanU32 i = 0; i < context->target_count; ++i)
    {
        plan->target_addresses[i] = context->target_addr[i];
        plan->target_access[i] = context->target_req[i];
        ZyanU8 covering = 0;
        for (ZyanU8 j = 0; j < slot_count; ++j)
        {
            if (ZydisWatchSlotCoversTarget(slots[j].address, slots[j].length,
                    (ZyanU8)slots[j].trigger, context->target_addr[i],
                    context->target_req[i]))
            {
                covering |= (ZyanU8)(1u << j);
            }
        }
        plan->target_slots[i] = covering;
        if (!covering)
        {
            plan->feasible = ZYAN_FALSE;
        }
    }

    ZyanU32 noise = 0;
    for (ZyanUSize r = 0; r < context->record_count; ++r)
    {
        ZyanU8 triggered = 0;
        for (ZyanU8 j = 0; j < slot_count; ++j)
        {
            for (ZyanU8 a = 0; a < context->access_count[r]; ++a)
            {
                if (ZydisWatchSlotTriggeredBy(slots[j].address, slots[j].length,
                        (ZyanU8)slots[j].trigger, &context->accesses[r][a]))
                {
                    triggered |= (ZyanU8)(1u << j);
                    break;
                }
            }
        }
        plan->record_triggered[r] = triggered;
        ZyanU8 flags = 0;
        if (context->record_true[r])
        {
            flags |= ZYDIS_WATCH_RECORD_FLAG_TARGET;
        }
        if (triggered && !context->record_true[r])
        {
            flags |= ZYDIS_WATCH_RECORD_FLAG_NOISE;
            ++noise;
        }
        plan->record_flags[r] = flags;
    }
    plan->noise_count = noise;
}

/**
 * Validates a slot array.
 */
static ZyanBool ZydisWatchValidateSlots(const ZydisWatchSlot* slots, ZyanUSize slot_count)
{
    for (ZyanUSize j = 0; j < slot_count; ++j)
    {
        const ZydisWatchSlot* slot = &slots[j];
        if ((slot->length != 1) && (slot->length != 2) && (slot->length != 4) &&
            (slot->length != 8))
        {
            return ZYAN_FALSE;
        }
        if (slot->address & ((ZyanU64)slot->length - 1))
        {
            return ZYAN_FALSE;
        }
        if ((slot->trigger != ZYDIS_WATCH_TRIGGER_WRITE) &&
            (slot->trigger != ZYDIS_WATCH_TRIGGER_READWRITE))
        {
            return ZYAN_FALSE;
        }
    }
    return ZYAN_TRUE;
}

/* ============================================================================================== */
/* Exported functions                                                                             */
/* ============================================================================================== */

ZyanStatus ZydisWatchRecordAccesses(const ZydisWatchRecord* record,
    ZydisWatchMemAccess* accesses, ZyanU8* access_count, ZydisWatchPlanDiag* diag)
{
    if (diag)
    {
        diag->record = ZYDIS_WATCH_DIAG_NO_RECORD;
        diag->operand = ZYDIS_WATCH_DIAG_NO_OPERAND;
    }
    if (!record || !accesses || !access_count)
    {
        return ZYAN_STATUS_INVALID_ARGUMENT;
    }

    ZydisDecoder decoder;
    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);

    ZydisWatchAccessEntry entries[ZYDIS_WATCH_MAX_RECORD_ACCESSES];
    ZyanU8 count = 0;
    ZyanU8 fail_operand = ZYDIS_WATCH_DIAG_NO_OPERAND;
    const ZyanStatus status =
        ZydisWatchExtractRecord(&decoder, record, entries, &count, &fail_operand);
    if (!ZYAN_SUCCESS(status))
    {
        if (diag)
        {
            diag->record = 0;
            diag->operand = fail_operand;
        }
        return status;
    }

    for (ZyanU8 i = 0; i < count; ++i)
    {
        accesses[i].address = entries[i].address;
        accesses[i].size = entries[i].size;
        accesses[i].access = entries[i].mask;
    }
    *access_count = count;
    return ZYAN_STATUS_SUCCESS;
}

ZyanStatus ZydisWatchPlanCreate(const ZydisWatchRecord* records, ZyanUSize record_count,
    const ZydisWatchTarget* targets, ZyanUSize target_count, ZyanU8 max_slots,
    ZydisWatchPlan* plan, ZydisWatchPlanDiag* diag)
{
    if (diag)
    {
        diag->record = ZYDIS_WATCH_DIAG_NO_RECORD;
        diag->operand = ZYDIS_WATCH_DIAG_NO_OPERAND;
    }
    if (!plan || (record_count && !records) || (target_count && !targets))
    {
        return ZYAN_STATUS_INVALID_ARGUMENT;
    }
    if ((record_count > ZYDIS_WATCH_MAX_RECORDS) || (max_slots > ZYDIS_WATCH_MAX_SLOTS))
    {
        return ZYAN_STATUS_INVALID_ARGUMENT;
    }

    ZydisWatchContext context;
    ZyanStatus status = ZydisWatchExpandTargets(targets, target_count, &context);
    if (!ZYAN_SUCCESS(status))
    {
        return status;
    }

    if (context.target_count == 0)
    {
        // Nothing to watch: the empty plan is optimal and no record decoding is needed.
        ZYAN_MEMSET(plan, 0, sizeof(*plan));
        plan->feasible = ZYAN_TRUE;
        return ZYAN_STATUS_SUCCESS;
    }
    if (max_slots == 0)
    {
        return ZYDIS_STATUS_WATCH_INFEASIBLE;
    }

    ZydisDecoder decoder;
    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);

    status = ZydisWatchExtractAll(&decoder, records, record_count, &context, diag);
    if (!ZYAN_SUCCESS(status))
    {
        return status;
    }

    ZydisWatchCandidate candidates[ZYDIS_WATCH_MAX_CANDIDATES];
    const ZyanU32 candidate_count = ZydisWatchGenerateCandidates(&context, candidates);
    ZydisWatchAnalyzeCandidates(&context, candidates, candidate_count);

    ZydisWatchSearchResult result;
    ZydisWatchSearch(&context, candidates, candidate_count, max_slots, &result);
    if (!result.found)
    {
        return ZYDIS_STATUS_WATCH_INFEASIBLE;
    }

    ZydisWatchSlot slots[ZYDIS_WATCH_MAX_SLOTS];
    for (ZyanU8 j = 0; j < result.slot_count; ++j)
    {
        const ZydisWatchCandidate* candidate = &candidates[result.combo[j]];
        slots[j].address = candidate->address;
        slots[j].length = candidate->length;
        slots[j].trigger = (ZydisWatchTrigger)candidate->trigger;
    }
    ZydisWatchFillPlan(&context, slots, result.slot_count, plan);
    return ZYAN_STATUS_SUCCESS;
}

ZyanStatus ZydisWatchPlanEvaluate(const ZydisWatchRecord* records, ZyanUSize record_count,
    const ZydisWatchTarget* targets, ZyanUSize target_count, const ZydisWatchSlot* slots,
    ZyanUSize slot_count, ZydisWatchPlan* plan, ZydisWatchPlanDiag* diag)
{
    if (diag)
    {
        diag->record = ZYDIS_WATCH_DIAG_NO_RECORD;
        diag->operand = ZYDIS_WATCH_DIAG_NO_OPERAND;
    }
    if (!plan || (record_count && !records) || (target_count && !targets) ||
        (slot_count && !slots))
    {
        return ZYAN_STATUS_INVALID_ARGUMENT;
    }
    if ((record_count > ZYDIS_WATCH_MAX_RECORDS) || (slot_count > ZYDIS_WATCH_MAX_SLOTS))
    {
        return ZYAN_STATUS_INVALID_ARGUMENT;
    }
    if (!ZydisWatchValidateSlots(slots, slot_count))
    {
        return ZYAN_STATUS_INVALID_ARGUMENT;
    }

    ZydisWatchContext context;
    ZyanStatus status = ZydisWatchExpandTargets(targets, target_count, &context);
    if (!ZYAN_SUCCESS(status))
    {
        return status;
    }

    ZydisDecoder decoder;
    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);

    status = ZydisWatchExtractAll(&decoder, records, record_count, &context, diag);
    if (!ZYAN_SUCCESS(status))
    {
        return status;
    }

    ZydisWatchFillPlan(&context, slots, (ZyanU8)slot_count, plan);
    return ZYAN_STATUS_SUCCESS;
}

/* ============================================================================================== */

#endif /* !defined(ZYDIS_DISABLE_DECODER) && !defined(ZYDIS_MINIMAL_MODE) */
