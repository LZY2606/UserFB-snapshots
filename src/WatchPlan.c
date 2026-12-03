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
 * Implementation of the offline hardware-watchpoint planner.
 */

#include <Zydis/WatchPlan.h>

#ifndef ZYDIS_DISABLE_DECODER

#include <Zycore/Defines.h>
#include <Zydis/Decoder.h>
#include <Zydis/DecoderTypes.h>
#include <Zydis/Mnemonic.h>
#include <Zydis/Register.h>
#include <Zydis/SharedTypes.h>

/* ============================================================================================== */
/* Internal constants and types                                                                   */
/* ============================================================================================== */

/**
 * Maximum number of memory accesses tracked per record. All supported
 * instructions have at most one explicit memory operand.
 */
#define ZYDIS_WP_MAX_ACCESSES 4

/**
 * A single memory access derived from one execution record.
 */
typedef struct ZydisWatchAccessEntry_
{
    ZyanU64 address;
    ZyanU8 length;
    ZyanU8 access; /* ZYDIS_WATCH_ACCESS_* bitmask */
} ZydisWatchAccessEntry;

/**
 * All memory accesses of one execution record.
 */
typedef struct ZydisWatchRecordInfo_
{
    ZyanU8 access_count;
    ZydisWatchAccessEntry accesses[ZYDIS_WP_MAX_ACCESSES];
} ZydisWatchRecordInfo;

/**
 * A candidate slot range (naturally aligned, covers at least one target byte).
 */
typedef struct ZydisWatchCandidate_
{
    ZyanU64 address;
    ZyanU8 length;
    ZyanU32 cover;      /* bitmask of target bytes inside the range */
    ZyanU64 fire_any[2];    /* records with any access overlapping the range */
    ZyanU64 fire_write[2];  /* records with a write-class access overlapping */
} ZydisWatchCandidate;

/**
 * Expanded per-byte target information.
 */
typedef struct ZydisWatchTargetBytes_
{
    ZyanU32 count;
    ZyanU64 address[ZYDIS_WATCHPLAN_MAX_TARGET_BYTES];
    ZyanU8 required[ZYDIS_WATCHPLAN_MAX_TARGET_BYTES]; /* requested classes */
    ZyanU32 req_read;   /* bitmask of bytes with a read requirement */
    ZyanU32 req_write;  /* bitmask of bytes with a write requirement */
} ZydisWatchTargetBytes;

/* ============================================================================================== */
/* Internal helpers                                                                               */
/* ============================================================================================== */

/**
 * Maps a Zydis GPR enum value to a `ZydisWatchRecord.gpr` index.
 */
static ZyanBool ZydisWatchPlanGprIndex(ZydisRegister reg, ZyanU8* index,
    ZyanBool* is_32bit)
{
    ZYAN_STATIC_ASSERT(ZYDIS_REGISTER_R15 - ZYDIS_REGISTER_RAX == 15);
    ZYAN_STATIC_ASSERT(ZYDIS_REGISTER_R15D - ZYDIS_REGISTER_EAX == 15);
    if ((reg >= ZYDIS_REGISTER_RAX) && (reg <= ZYDIS_REGISTER_R15))
    {
        *index = (ZyanU8)(reg - ZYDIS_REGISTER_RAX);
        *is_32bit = ZYAN_FALSE;
        return ZYAN_TRUE;
    }
    if ((reg >= ZYDIS_REGISTER_EAX) && (reg <= ZYDIS_REGISTER_R15D))
    {
        *index = (ZyanU8)(reg - ZYDIS_REGISTER_EAX);
        *is_32bit = ZYAN_TRUE;
        return ZYAN_TRUE;
    }
    return ZYAN_FALSE;
}

/**
 * Returns `ZYAN_TRUE`, if the mnemonic is part of the supported instruction
 * set (scalar MOV, integer arithmetic/logic, XCHG, LEA, NOP).
 */
static ZyanBool ZydisWatchPlanIsSupportedMnemonic(ZydisMnemonic mnemonic)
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
    case ZYDIS_MNEMONIC_XCHG:
    case ZYDIS_MNEMONIC_LEA:
    case ZYDIS_MNEMONIC_NOP:
        return ZYAN_TRUE;
    default:
        return ZYAN_FALSE;
    }
}

/**
 * Computes the effective address of a memory operand from the recorded GPR
 * values. Address-width-32 forms wrap modulo 2^32 and are zero-extended;
 * 64-bit computations are overflow-checked.
 */
static ZyanStatus ZydisWatchPlanCalcAddress(const ZydisWatchRecord* record,
    const ZydisDecodedInstruction* instruction, const ZydisDecodedOperand* operand,
    ZyanU64* address)
{
    ZyanU64 base = 0;
    ZyanU64 index = 0;
    ZyanBool have_index = ZYAN_FALSE;

    if (operand->mem.base == ZYDIS_REGISTER_RIP)
    {
        if (record->runtime_address > ZYAN_UINT64_MAX - instruction->length)
        {
            return ZYDIS_STATUS_WATCHPLAN_OVERFLOW;
        }
        base = record->runtime_address + instruction->length;
    } else if (operand->mem.base != ZYDIS_REGISTER_NONE)
    {
        ZyanU8 gpr_index;
        ZyanBool is_32bit;
        if (!ZydisWatchPlanGprIndex(operand->mem.base, &gpr_index, &is_32bit))
        {
            return ZYDIS_STATUS_WATCHPLAN_UNSUPPORTED;
        }
        base = record->gpr[gpr_index];
        if (is_32bit)
        {
            base &= 0xFFFFFFFFu;
        }
    }

    if (operand->mem.index != ZYDIS_REGISTER_NONE)
    {
        ZyanU8 gpr_index;
        ZyanBool is_32bit;
        if (!ZydisWatchPlanGprIndex(operand->mem.index, &gpr_index, &is_32bit))
        {
            return ZYDIS_STATUS_WATCHPLAN_UNSUPPORTED;
        }
        index = record->gpr[gpr_index];
        if (is_32bit)
        {
            index &= 0xFFFFFFFFu;
        }
        have_index = ZYAN_TRUE;
    }

    const ZyanI64 disp = operand->mem.disp.value;

    if (instruction->address_width == 32)
    {
        /* Wrap at 32 bits, then zero-extend. */
        ZyanU32 sum = (ZyanU32)base;
        if (have_index)
        {
            sum += (ZyanU32)index * (ZyanU32)operand->mem.scale;
        }
        sum += (ZyanU32)disp;
        *address = sum;
        return ZYAN_STATUS_SUCCESS;
    }

    if (instruction->address_width != 64)
    {
        return ZYDIS_STATUS_WATCHPLAN_UNSUPPORTED;
    }

    ZyanU64 sum = base;
    if (have_index)
    {
        const ZyanU8 scale = operand->mem.scale;
        if ((scale != 0) && (index > ZYAN_UINT64_MAX / scale))
        {
            return ZYDIS_STATUS_WATCHPLAN_OVERFLOW;
        }
        const ZyanU64 scaled = index * scale;
        if (sum > ZYAN_UINT64_MAX - scaled)
        {
            return ZYDIS_STATUS_WATCHPLAN_OVERFLOW;
        }
        sum += scaled;
    }
    if (disp >= 0)
    {
        if (sum > ZYAN_UINT64_MAX - (ZyanU64)disp)
        {
            return ZYDIS_STATUS_WATCHPLAN_OVERFLOW;
        }
        sum += (ZyanU64)disp;
    } else
    {
        const ZyanU64 magnitude = ~(ZyanU64)disp + 1;
        if (sum < magnitude)
        {
            return ZYDIS_STATUS_WATCHPLAN_OVERFLOW;
        }
        sum -= magnitude;
    }

    *address = sum;
    return ZYAN_STATUS_SUCCESS;
}

/**
 * Decodes the record's instruction and derives its memory accesses.
 */
static ZyanStatus ZydisWatchPlanExtractAccesses(const ZydisDecoder* decoder,
    const ZydisWatchRecord* record, ZydisWatchRecordInfo* info)
{
    ZydisDecodedInstruction instruction;
    ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];

    info->access_count = 0;

    if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(decoder, record->code,
        record->code_length, &instruction, operands)))
    {
        return ZYDIS_STATUS_WATCHPLAN_UNSUPPORTED;
    }

    /* String-repeat prefixes make the access count depend on RCX. */
    if (instruction.attributes &
        (ZYDIS_ATTRIB_HAS_REP | ZYDIS_ATTRIB_HAS_REPE | ZYDIS_ATTRIB_HAS_REPNE))
    {
        return ZYDIS_STATUS_WATCHPLAN_UNSUPPORTED;
    }
    /* Explicit segment overrides require a segment base we do not have. */
    if (instruction.attributes & ZYDIS_ATTRIB_HAS_SEGMENT)
    {
        return ZYDIS_STATUS_WATCHPLAN_UNSUPPORTED;
    }
    if (!ZydisWatchPlanIsSupportedMnemonic(instruction.mnemonic))
    {
        return ZYDIS_STATUS_WATCHPLAN_UNSUPPORTED;
    }

    for (ZyanU8 i = 0; i < instruction.operand_count; ++i)
    {
        const ZydisDecodedOperand* operand = &operands[i];
        if (operand->type != ZYDIS_OPERAND_TYPE_MEMORY)
        {
            continue;
        }
        if (operand->mem.type == ZYDIS_MEMOP_TYPE_AGEN)
        {
            continue; /* LEA: address generation only, no memory access. */
        }
        if (operand->mem.type != ZYDIS_MEMOP_TYPE_MEM)
        {
            return ZYDIS_STATUS_WATCHPLAN_UNSUPPORTED;
        }
        if ((operand->mem.segment == ZYDIS_REGISTER_FS) ||
            (operand->mem.segment == ZYDIS_REGISTER_GS))
        {
            return ZYDIS_STATUS_WATCHPLAN_UNSUPPORTED;
        }

        ZyanU8 access = 0;
        if (operand->actions & ZYDIS_OPERAND_ACTION_READ)
        {
            access |= ZYDIS_WATCH_ACCESS_READ;
        }
        if (operand->actions & ZYDIS_OPERAND_ACTION_WRITE)
        {
            access |= ZYDIS_WATCH_ACCESS_WRITE;
        }
        if (operand->actions &
            (ZYDIS_OPERAND_ACTION_CONDREAD | ZYDIS_OPERAND_ACTION_CONDWRITE))
        {
            return ZYDIS_STATUS_WATCHPLAN_UNSUPPORTED;
        }
        if (!access)
        {
            continue;
        }

        const ZyanU16 size = operand->size;
        if ((size != 8) && (size != 16) && (size != 32) && (size != 64))
        {
            return ZYDIS_STATUS_WATCHPLAN_UNSUPPORTED;
        }
        const ZyanU8 length = (ZyanU8)(size / 8);

        ZyanU64 address;
        ZYAN_CHECK(ZydisWatchPlanCalcAddress(record, &instruction, operand,
            &address));
        if (address > ZYAN_UINT64_MAX - (ZyanU64)(length - 1))
        {
            return ZYDIS_STATUS_WATCHPLAN_OVERFLOW;
        }

        if (info->access_count >= ZYDIS_WP_MAX_ACCESSES)
        {
            return ZYDIS_STATUS_WATCHPLAN_UNSUPPORTED;
        }
        ZydisWatchAccessEntry* entry = &info->accesses[info->access_count++];
        entry->address = address;
        entry->length = length;
        entry->access = access;
    }

    return ZYAN_STATUS_SUCCESS;
}

/**
 * Expands the target ranges into distinct bytes with merged access classes.
 */
static ZyanStatus ZydisWatchPlanExpandTargets(const ZydisWatchTarget* targets,
    ZyanUSize target_count, ZydisWatchTargetBytes* bytes)
{
    bytes->count = 0;
    bytes->req_read = 0;
    bytes->req_write = 0;

    for (ZyanUSize t = 0; t < target_count; ++t)
    {
        const ZydisWatchTarget* target = &targets[t];
        if ((target->length < 1) || !target->access ||
            (target->access & ~ZYDIS_WATCH_ACCESS_READWRITE))
        {
            return ZYAN_STATUS_INVALID_ARGUMENT;
        }
        if (target->address > ZYAN_UINT64_MAX - (target->length - 1))
        {
            return ZYDIS_STATUS_WATCHPLAN_OVERFLOW;
        }
        for (ZyanU64 j = 0; j < target->length; ++j)
        {
            const ZyanU64 address = target->address + j;
            ZyanU32 slot = bytes->count;
            for (ZyanU32 i = 0; i < bytes->count; ++i)
            {
                if (bytes->address[i] == address)
                {
                    slot = i;
                    break;
                }
            }
            if (slot == bytes->count)
            {
                if (bytes->count >= ZYDIS_WATCHPLAN_MAX_TARGET_BYTES)
                {
                    return ZYAN_STATUS_INVALID_ARGUMENT;
                }
                bytes->address[bytes->count] = address;
                bytes->required[bytes->count] = 0;
                ++bytes->count;
            }
            bytes->required[slot] |= target->access;
        }
    }

    for (ZyanU32 i = 0; i < bytes->count; ++i)
    {
        if (bytes->required[i] & ZYDIS_WATCH_ACCESS_READ)
        {
            bytes->req_read |= (ZyanU32)1u << i;
        }
        if (bytes->required[i] & ZYDIS_WATCH_ACCESS_WRITE)
        {
            bytes->req_write |= (ZyanU32)1u << i;
        }
    }
    return ZYAN_STATUS_SUCCESS;
}

/**
 * Returns `ZYAN_TRUE`, if the record genuinely accesses a target byte with a
 * requested access class.
 */
static ZyanBool ZydisWatchPlanIsGenuine(const ZydisWatchRecordInfo* info,
    const ZydisWatchTargetBytes* bytes)
{
    for (ZyanU8 a = 0; a < info->access_count; ++a)
    {
        const ZydisWatchAccessEntry* entry = &info->accesses[a];
        for (ZyanU32 i = 0; i < bytes->count; ++i)
        {
            if ((bytes->address[i] >= entry->address) &&
                (bytes->address[i] <= entry->address + entry->length - 1) &&
                (bytes->required[i] & entry->access))
            {
                return ZYAN_TRUE;
            }
        }
    }
    return ZYAN_FALSE;
}

/**
 * Returns `ZYAN_TRUE`, if the slot fires on the given access.
 */
static ZyanBool ZydisWatchPlanSlotFires(ZyanU64 slot_address, ZyanU8 slot_length,
    ZydisWatchTrigger trigger, const ZydisWatchAccessEntry* entry)
{
    if ((trigger != ZYDIS_WATCH_TRIGGER_READWRITE) &&
        !(entry->access & ZYDIS_WATCH_ACCESS_WRITE))
    {
        return ZYAN_FALSE;
    }
    return (entry->address <= slot_address + slot_length - 1) &&
        (slot_address <= entry->address + entry->length - 1);
}

/* ============================================================================================== */
/* Plan computation                                                                               */
/* ============================================================================================== */

ZyanStatus ZydisWatchPlanCompute(const ZydisWatchRecord* records,
    ZyanUSize record_count, const ZydisWatchTarget* targets,
    ZyanUSize target_count, ZyanU8 max_slots, ZydisWatchPlan* plan,
    ZyanUSize* error_record)
{
    if (!plan || !targets || (target_count < 1) ||
        (record_count && !records) ||
        (record_count > ZYDIS_WATCHPLAN_MAX_RECORDS) ||
        (max_slots < 1) || (max_slots > ZYDIS_WATCHPLAN_MAX_SLOTS))
    {
        return ZYAN_STATUS_INVALID_ARGUMENT;
    }

    ZydisWatchTargetBytes bytes;
    ZYAN_CHECK(ZydisWatchPlanExpandTargets(targets, target_count, &bytes));

    ZydisDecoder decoder;
    ZYAN_CHECK(ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64,
        ZYDIS_STACK_WIDTH_64));

    /* Derive the memory accesses of every record from the real decoder. */
    ZydisWatchRecordInfo infos[ZYDIS_WATCHPLAN_MAX_RECORDS];
    ZyanU64 genuine[2] = { 0, 0 };
    for (ZyanUSize r = 0; r < record_count; ++r)
    {
        const ZyanStatus status =
            ZydisWatchPlanExtractAccesses(&decoder, &records[r], &infos[r]);
        if (!ZYAN_SUCCESS(status))
        {
            if (error_record)
            {
                *error_record = r;
            }
            return status;
        }
        if (ZydisWatchPlanIsGenuine(&infos[r], &bytes))
        {
            genuine[r >> 6] |= (ZyanU64)1u << (r & 63);
        }
    }

    /* Enumerate candidate ranges: every naturally aligned 1/2/4/8 byte range
     * that contains at least one target byte. */
    ZydisWatchCandidate candidates[ZYDIS_WATCHPLAN_MAX_TARGET_BYTES * 4];
    ZyanU32 candidate_count = 0;
    for (ZyanU32 i = 0; i < bytes.count; ++i)
    {
        static const ZyanU8 lengths[4] = { 1, 2, 4, 8 };
        for (ZyanU8 l = 0; l < 4; ++l)
        {
            const ZyanU64 mask = ~((ZyanU64)lengths[l] - 1);
            const ZyanU64 address = bytes.address[i] & mask;
            ZyanU32 slot = candidate_count;
            for (ZyanU32 c = 0; c < candidate_count; ++c)
            {
                if ((candidates[c].address == address) &&
                    (candidates[c].length == lengths[l]))
                {
                    slot = c;
                    break;
                }
            }
            if (slot == candidate_count)
            {
                candidates[slot].address = address;
                candidates[slot].length = lengths[l];
                candidates[slot].cover = 0;
                candidates[slot].fire_any[0] = candidates[slot].fire_any[1] = 0;
                candidates[slot].fire_write[0] = candidates[slot].fire_write[1] = 0;
                ++candidate_count;
            }
            candidates[slot].cover |= (ZyanU32)1u << i;
        }
    }

    /* Sort candidates by (address, length) so that generated slot
     * combinations are already in (address, length, trigger) order. */
    for (ZyanU32 i = 1; i < candidate_count; ++i)
    {
        const ZydisWatchCandidate key = candidates[i];
        ZyanI32 j = (ZyanI32)i - 1;
        while ((j >= 0) &&
            ((candidates[j].address > key.address) ||
                ((candidates[j].address == key.address) &&
                    (candidates[j].length > key.length))))
        {
            candidates[j + 1] = candidates[j];
            --j;
        }
        candidates[j + 1] = key;
    }

    /* Precompute the fire masks of every candidate range. */
    for (ZyanU32 c = 0; c < candidate_count; ++c)
    {
        ZydisWatchCandidate* cand = &candidates[c];
        for (ZyanUSize r = 0; r < record_count; ++r)
        {
            for (ZyanU8 a = 0; a < infos[r].access_count; ++a)
            {
                const ZydisWatchAccessEntry* entry = &infos[r].accesses[a];
                const ZyanBool overlap =
                    (entry->address <= cand->address + cand->length - 1) &&
                    (cand->address <= entry->address + entry->length - 1);
                if (!overlap)
                {
                    continue;
                }
                cand->fire_any[r >> 6] |= (ZyanU64)1u << (r & 63);
                if (entry->access & ZYDIS_WATCH_ACCESS_WRITE)
                {
                    cand->fire_write[r >> 6] |= (ZyanU64)1u << (r & 63);
                }
            }
        }
    }

    /* Exhaustive search over all slot combinations. Slots are generated in
     * (address, length, trigger) sorted order, which makes the lexicographic
     * tie-break a plain slot-wise comparison. */
    ZyanBool found = ZYAN_FALSE;
    ZyanU32 best_noise = 0;
    ZyanU32 best_bytes = 0;
    ZyanU8 best_count = 0;
    ZydisWatchSlot best_slots[ZYDIS_WATCHPLAN_MAX_SLOTS];

    const ZyanU8 max_count = (ZyanU8)((max_slots < candidate_count)
        ? max_slots : candidate_count);
    for (ZyanU8 count = 1; count <= max_count; ++count)
    {
        ZyanU8 index[ZYDIS_WATCHPLAN_MAX_SLOTS];
        for (ZyanU8 i = 0; i < count; ++i)
        {
            index[i] = i;
        }
        for (;;)
        {
            ZyanU32 cover_all = 0;
            for (ZyanU8 i = 0; i < count; ++i)
            {
                cover_all |= candidates[index[i]].cover;
            }
            if ((cover_all & bytes.req_write) == bytes.req_write)
            {
                const ZyanU32 trigger_limit = (ZyanU32)1u << count;
                for (ZyanU32 trigger_mask = 0; trigger_mask < trigger_limit;
                    ++trigger_mask)
                {
                    ZyanU32 cover_read = 0;
                    ZyanU64 fire[2] = { 0, 0 };
                    ZyanU32 total = 0;
                    ZyanBool useful = ZYAN_TRUE;
                    for (ZyanU8 i = 0; i < count; ++i)
                    {
                        const ZydisWatchCandidate* cand = &candidates[index[i]];
                        total += cand->length;
                        if (trigger_mask & ((ZyanU32)1u << i))
                        {
                            cover_read |= cand->cover;
                            fire[0] |= cand->fire_any[0];
                            fire[1] |= cand->fire_any[1];
                        } else
                        {
                            /* A write-only slot is never useful if the range
                             * contains no write-required target byte. */
                            if (!(cand->cover & bytes.req_write))
                            {
                                useful = ZYAN_FALSE;
                                break;
                            }
                            fire[0] |= cand->fire_write[0];
                            fire[1] |= cand->fire_write[1];
                        }
                    }
                    if (!useful ||
                        ((cover_read & bytes.req_read) != bytes.req_read))
                    {
                        continue;
                    }
                    const ZyanU64 noise_lo = fire[0] & ~genuine[0];
                    const ZyanU64 noise_hi = fire[1] & ~genuine[1];
                    ZyanU32 noise = 0;
                    for (ZyanU64 v = noise_lo; v; v &= v - 1) { ++noise; }
                    for (ZyanU64 v = noise_hi; v; v &= v - 1) { ++noise; }

                    ZyanBool better = ZYAN_FALSE;
                    if (!found || (noise < best_noise) ||
                        ((noise == best_noise) && (count < best_count)) ||
                        ((noise == best_noise) && (count == best_count) &&
                            (total < best_bytes)))
                    {
                        better = ZYAN_TRUE;
                    } else if ((noise == best_noise) && (count == best_count) &&
                        (total == best_bytes))
                    {
                        for (ZyanU8 i = 0; i < count; ++i)
                        {
                            const ZydisWatchCandidate* cand =
                                &candidates[index[i]];
                            const ZyanU8 trigger =
                                (trigger_mask & ((ZyanU32)1u << i))
                                    ? ZYDIS_WATCH_TRIGGER_READWRITE
                                    : ZYDIS_WATCH_TRIGGER_WRITE;
                            if ((cand->address != best_slots[i].address) ||
                                (cand->length != best_slots[i].length) ||
                                (trigger != best_slots[i].trigger))
                            {
                                if ((cand->address < best_slots[i].address) ||
                                    ((cand->address == best_slots[i].address) &&
                                        ((cand->length < best_slots[i].length) ||
                                            ((cand->length == best_slots[i].length) &&
                                                (trigger < best_slots[i].trigger)))))
                                {
                                    better = ZYAN_TRUE;
                                }
                                break;
                            }
                        }
                    }
                    if (better)
                    {
                        found = ZYAN_TRUE;
                        best_noise = noise;
                        best_count = count;
                        best_bytes = total;
                        for (ZyanU8 i = 0; i < count; ++i)
                        {
                            best_slots[i].address = candidates[index[i]].address;
                            best_slots[i].length = candidates[index[i]].length;
                            best_slots[i].trigger =
                                (trigger_mask & ((ZyanU32)1u << i))
                                    ? ZYDIS_WATCH_TRIGGER_READWRITE
                                    : ZYDIS_WATCH_TRIGGER_WRITE;
                        }
                    }
                }
            }

            /* Next combination. */
            ZyanI8 p = (ZyanI8)count - 1;
            while ((p >= 0) && (index[p] == candidate_count - count + p))
            {
                --p;
            }
            if (p < 0)
            {
                break;
            }
            ++index[p];
            for (ZyanU8 i = (ZyanU8)(p + 1); i < count; ++i)
            {
                index[i] = (ZyanU8)(index[i - 1] + 1);
            }
        }
    }

    if (!found)
    {
        return ZYDIS_STATUS_WATCHPLAN_INFEASIBLE;
    }

    plan->slot_count = best_count;
    plan->noise_count = best_noise;
    plan->total_bytes = best_bytes;
    for (ZyanU8 i = 0; i < ZYDIS_WATCHPLAN_MAX_SLOTS; ++i)
    {
        if (i < best_count)
        {
            plan->slots[i] = best_slots[i];
        } else
        {
            plan->slots[i].address = 0;
            plan->slots[i].length = 0;
            plan->slots[i].trigger = ZYDIS_WATCH_TRIGGER_WRITE;
        }
    }

    /* Per target-byte coverage evidence. */
    for (ZyanU32 i = 0; i < ZYDIS_WATCHPLAN_MAX_TARGET_BYTES; ++i)
    {
        plan->coverage[i] = 0;
    }
    for (ZyanU32 i = 0; i < bytes.count; ++i)
    {
        for (ZyanU8 s = 0; s < best_count; ++s)
        {
            const ZydisWatchSlot* slot = &best_slots[s];
            const ZyanU8 required = bytes.required[i];
            const ZyanBool covers_class =
                !(required & ZYDIS_WATCH_ACCESS_READ) ||
                (slot->trigger == ZYDIS_WATCH_TRIGGER_READWRITE);
            if (covers_class && (bytes.address[i] >= slot->address) &&
                (bytes.address[i] <= slot->address + slot->length - 1))
            {
                plan->coverage[i] |= (ZyanU8)(1u << s);
            }
        }
    }

    /* Noise evidence: recompute the fire mask of the chosen plan. */
    plan->noise_mask[0] = plan->noise_mask[1] = 0;
    for (ZyanUSize r = 0; r < record_count; ++r)
    {
        if (genuine[r >> 6] & ((ZyanU64)1u << (r & 63)))
        {
            continue;
        }
        for (ZyanU8 s = 0; s < best_count; ++s)
        {
            const ZydisWatchSlot* slot = &best_slots[s];
            for (ZyanU8 a = 0; a < infos[r].access_count; ++a)
            {
                if (ZydisWatchPlanSlotFires(slot->address, slot->length,
                    slot->trigger, &infos[r].accesses[a]))
                {
                    plan->noise_mask[r >> 6] |= (ZyanU64)1u << (r & 63);
                    break;
                }
            }
            if (plan->noise_mask[r >> 6] & ((ZyanU64)1u << (r & 63)))
            {
                break;
            }
        }
    }

    return ZYAN_STATUS_SUCCESS;
}

/* ============================================================================================== */
/* Plan evaluation                                                                                */
/* ============================================================================================== */

ZyanStatus ZydisWatchPlanEvaluate(const ZydisWatchPlan* plan,
    const ZydisWatchRecord* records, ZyanUSize record_count,
    const ZydisWatchTarget* targets, ZyanUSize target_count,
    ZydisWatchRecordEval* evals, ZyanU32* noise_count)
{
    if (!plan || !targets || (target_count < 1) ||
        (record_count && !records) ||
        (record_count > ZYDIS_WATCHPLAN_MAX_RECORDS) ||
        (plan->slot_count < 1) || (plan->slot_count > ZYDIS_WATCHPLAN_MAX_SLOTS))
    {
        return ZYAN_STATUS_INVALID_ARGUMENT;
    }
    for (ZyanU8 s = 0; s < plan->slot_count; ++s)
    {
        const ZydisWatchSlot* slot = &plan->slots[s];
        if (((slot->length != 1) && (slot->length != 2) && (slot->length != 4) &&
                (slot->length != 8)) ||
            (slot->address & (slot->length - 1)) ||
            (slot->trigger > ZYDIS_WATCH_TRIGGER_MAX_VALUE))
        {
            return ZYAN_STATUS_INVALID_ARGUMENT;
        }
    }

    ZydisWatchTargetBytes bytes;
    ZYAN_CHECK(ZydisWatchPlanExpandTargets(targets, target_count, &bytes));

    ZydisDecoder decoder;
    ZYAN_CHECK(ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64,
        ZYDIS_STACK_WIDTH_64));

    ZyanU32 noise = 0;
    for (ZyanUSize r = 0; r < record_count; ++r)
    {
        ZydisWatchRecordInfo info;
        ZYAN_CHECK(ZydisWatchPlanExtractAccesses(&decoder, &records[r], &info));

        ZyanU8 slot_mask = 0;
        const ZydisWatchAccessEntry* cause = ZYAN_NULL;
        for (ZyanU8 a = 0; a < info.access_count; ++a)
        {
            for (ZyanU8 s = 0; s < plan->slot_count; ++s)
            {
                const ZydisWatchSlot* slot = &plan->slots[s];
                if (ZydisWatchPlanSlotFires(slot->address, slot->length,
                    slot->trigger, &info.accesses[a]))
                {
                    slot_mask |= (ZyanU8)(1u << s);
                    if (!cause)
                    {
                        cause = &info.accesses[a];
                    }
                }
            }
        }

        const ZyanBool triggered = (slot_mask != 0);
        const ZyanBool is_noise =
            triggered && !ZydisWatchPlanIsGenuine(&info, &bytes);
        if (is_noise)
        {
            ++noise;
        }

        if (evals)
        {
            evals[r].triggered = triggered;
            evals[r].is_noise = is_noise;
            evals[r].slot_mask = slot_mask;
            evals[r].access_address = cause ? cause->address : 0;
            evals[r].access_length = cause ? cause->length : 0;
            evals[r].access_class = cause ? cause->access : 0;
        }
    }

    if (noise_count)
    {
        *noise_count = noise;
    }
    return ZYAN_STATUS_SUCCESS;
}

/* ============================================================================================== */

#endif /* ZYDIS_DISABLE_DECODER */
