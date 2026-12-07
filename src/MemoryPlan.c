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
 */

#include <Zycore/Defines.h>
#include <Zycore/LibC.h>
#include <Zycore/Types.h>
#include <Zydis/MemoryPlan.h>
#include <Zydis/Decoder.h>

/* ============================================================================================== */
/* Internal constants and types                                                                   */
/* ============================================================================================== */

#define ZYDIS_MP_MAX_CANDIDATES 256u
#define ZYDIS_MP_MAX_RECORD_ACCESSES 4u

/**
 * A 128-bit bitmap of execution records (two 64-bit words).
 */
typedef struct ZydisMpMask_
{
    ZyanU64 lo;
    ZyanU64 hi;
} ZydisMpMask;

/**
 * A single effective memory access derived from a decoded operand.
 */
typedef struct ZydisMpAccess_
{
    ZyanU64 address;
    ZyanU8 length;
    ZydisMemoryPlanAccess action;
} ZydisMpAccess;

/**
 * The analysed form of an execution record.
 */
typedef struct ZydisMpRecord_
{
    ZyanU32 access_count;
    ZydisMpAccess accesses[ZYDIS_MP_MAX_RECORD_ACCESSES];
} ZydisMpRecord;

/**
 * A distinct target byte with the union of all requested access categories.
 */
typedef struct ZydisMpTargetByte_
{
    ZyanU64 address;
    ZydisMemoryPlanAccess access;
} ZydisMpTargetByte;

/**
 * A candidate watchpoint slot together with its pre-computed cost information.
 */
typedef struct ZydisMpCandidate_
{
    ZyanU64 address;
    ZyanU8 length;
    ZydisMemoryPlanAccess trigger;
    /**
     * Bitmap of target requirements satisfied by the slot. Bit `2*i` is the read requirement of
     * target byte `i`, bit `2*i + 1` the write requirement.
     */
    ZyanU64 coverage_mask;
    /**
     * Bitmap of execution records that trigger this slot.
     */
    ZydisMpMask trigger_mask;
} ZydisMpCandidate;

/* ============================================================================================== */
/* Small helpers                                                                                  */
/* ============================================================================================== */

static ZyanU32 ZydisMpPopCount64(ZyanU64 value)
{
    ZyanU32 count = 0;
    while (value)
    {
        value &= value - 1;
        ++count;
    }
    return count;
}

static ZyanU32 ZydisMpPopCountMask(ZydisMpMask mask)
{
    return ZydisMpPopCount64(mask.lo) + ZydisMpPopCount64(mask.hi);
}

static ZydisMpMask ZydisMpMaskOr(ZydisMpMask a, ZydisMpMask b)
{
    ZydisMpMask result;
    result.lo = a.lo | b.lo;
    result.hi = a.hi | b.hi;
    return result;
}

static ZydisMpMask ZydisMpMaskAndNot(ZydisMpMask value, ZydisMpMask clear)
{
    ZydisMpMask result;
    result.lo = value.lo & ~clear.lo;
    result.hi = value.hi & ~clear.hi;
    return result;
}

static ZyanBool ZydisMpMaskTest(ZydisMpMask mask, ZyanU32 index)
{
    if (index < 64)
    {
        return (mask.lo >> index) & 1u;
    }
    return (mask.hi >> (index - 64)) & 1u;
}

static void ZydisMpMaskSet(ZydisMpMask* mask, ZyanU32 index)
{
    if (index < 64)
    {
        mask->lo |= ((ZyanU64)1u << index);
    }
    else
    {
        mask->hi |= ((ZyanU64)1u << (index - 64));
    }
}

static ZyanBool ZydisMpAddU64(ZyanU64 a, ZyanU64 b, ZyanU64* out)
{
    if (a > (ZyanU64)-1 - b)
    {
        return ZYAN_FALSE;
    }
    *out = a + b;
    return ZYAN_TRUE;
}

static ZyanBool ZydisMpAddU64I64(ZyanU64 a, ZyanI64 b, ZyanU64* out)
{
    if (b >= 0)
    {
        return ZydisMpAddU64(a, (ZyanU64)b, out);
    }
    const ZyanU64 magnitude = (ZyanU64)(-(b + 1)) + 1u;
    if (a < magnitude)
    {
        return ZYAN_FALSE;
    }
    *out = a - magnitude;
    return ZYAN_TRUE;
}

static ZyanBool ZydisMpMulU64(ZyanU64 a, ZyanU64 b, ZyanU64* out)
{
    if (a && (b > (ZyanU64)-1 / a))
    {
        return ZYAN_FALSE;
    }
    *out = a * b;
    return ZYAN_TRUE;
}

static ZyanBool ZydisMpRangeContains(ZyanU64 start, ZyanU8 length, ZyanU64 address)
{
    // The caller guarantees that `start + length - 1` does not overflow.
    return (address >= start) && (address - start < (ZyanU64)length);
}

/**
 * Returns `ZYAN_TRUE` when every byte of `[start, start + length - 1]` is representable.
 *
 * A range may legitimately end at the very last byte of the address space without overrunning
 * it; only a range whose last byte would be `2^64` or beyond is invalid.
 */
static ZyanBool ZydisMpRangeValid(ZyanU64 start, ZyanU64 length)
{
    if (length == 0)
    {
        return ZYAN_FALSE;
    }
    return start <= ((ZyanU64)-1 - (length - 1u));
}

static ZyanU64 ZydisMpRangeLast(ZyanU64 start, ZyanU8 length)
{
    // Only call this for a valid range.
    return start + ((ZyanU64)length - 1u);
}

static ZyanBool ZydisMpRangesOverlap(ZyanU64 a_start, ZyanU8 a_length, ZyanU64 b_start,
    ZyanU8 b_length)
{
    const ZyanU64 a_last = ZydisMpRangeLast(a_start, a_length);
    const ZyanU64 b_last = ZydisMpRangeLast(b_start, b_length);
    return (a_start <= b_last) && (b_start <= a_last);
}

static ZyanU8 ZydisMpLengthFromBits(ZyanU64 bits)
{
    switch (bits)
    {
    case 8:   return 1;
    case 16:  return 2;
    case 32:  return 4;
    case 64:  return 8;
    default:  return 0;
    }
}

/* ============================================================================================== */
/* Instruction support checks                                                                     */
/* ============================================================================================== */

static ZyanBool ZydisMpIsWhitelistedMnemonic(ZydisMnemonic mnemonic)
{
    switch (mnemonic)
    {
    case ZYDIS_MNEMONIC_MOV:
    case ZYDIS_MNEMONIC_MOVZX:
    case ZYDIS_MNEMONIC_MOVSX:
    case ZYDIS_MNEMONIC_MOVSXD:
    case ZYDIS_MNEMONIC_MOVBE:
    case ZYDIS_MNEMONIC_MOVNTI:
    case ZYDIS_MNEMONIC_ADD:
    case ZYDIS_MNEMONIC_ADC:
    case ZYDIS_MNEMONIC_SUB:
    case ZYDIS_MNEMONIC_SBB:
    case ZYDIS_MNEMONIC_CMP:
    case ZYDIS_MNEMONIC_INC:
    case ZYDIS_MNEMONIC_DEC:
    case ZYDIS_MNEMONIC_NEG:
    case ZYDIS_MNEMONIC_MUL:
    case ZYDIS_MNEMONIC_IMUL:
    case ZYDIS_MNEMONIC_DIV:
    case ZYDIS_MNEMONIC_IDIV:
    case ZYDIS_MNEMONIC_AND:
    case ZYDIS_MNEMONIC_OR:
    case ZYDIS_MNEMONIC_XOR:
    case ZYDIS_MNEMONIC_NOT:
    case ZYDIS_MNEMONIC_TEST:
    case ZYDIS_MNEMONIC_SHL:
    case ZYDIS_MNEMONIC_SHR:
    case ZYDIS_MNEMONIC_SAR:
    case ZYDIS_MNEMONIC_ROL:
    case ZYDIS_MNEMONIC_ROR:
    case ZYDIS_MNEMONIC_RCL:
    case ZYDIS_MNEMONIC_RCR:
    case ZYDIS_MNEMONIC_XCHG:
        return ZYAN_TRUE;
    default:
        return ZYAN_FALSE;
    }
}

static ZydisMemoryPlanAccess ZydisMpNormalizeActions(ZydisOperandActions actions)
{
    ZydisMemoryPlanAccess access = ZYDIS_MEMORY_PLAN_ACCESS_NONE;
    if (actions & ZYDIS_OPERAND_ACTION_MASK_READ)
    {
        access = (ZydisMemoryPlanAccess)(access | ZYDIS_MEMORY_PLAN_ACCESS_READ);
    }
    if (actions & ZYDIS_OPERAND_ACTION_MASK_WRITE)
    {
        access = (ZydisMemoryPlanAccess)(access | ZYDIS_MEMORY_PLAN_ACCESS_WRITE);
    }
    return access;
}

/* ============================================================================================== */
/* Diagnostics                                                                                    */
/* ============================================================================================== */

static void ZydisMpAddDiagnostic(ZydisMemoryPlan* result, ZyanU32 record_index,
    ZyanU32 target_index, ZyanU8 operand_index, ZydisMemoryPlanUnsupportedReason reason)
{
    if (!result || result->diagnostic_count >= ZYDIS_MEMORY_PLAN_MAX_DIAGNOSTICS)
    {
        return;
    }
    ZydisMemoryPlanDiagnostic* diag = &result->diagnostics[result->diagnostic_count++];
    diag->record_index  = record_index;
    diag->target_index  = target_index;
    diag->operand_index = operand_index;
    diag->reason        = reason;
}

/* ============================================================================================== */
/* Effective address evaluation                                                                   */
/* ============================================================================================== */

static ZyanStatus ZydisMpGetGpr(const ZydisMemoryPlanRecord* record, ZydisRegister reg,
    ZyanU64* value)
{
    if (reg == ZYDIS_REGISTER_NONE)
    {
        return ZYAN_STATUS_SUCCESS;
    }
    if (!record->gpr_valid)
    {
        return ZYDIS_STATUS_MEMORY_PLAN_UNSUPPORTED;
    }
    const ZyanI8 id = ZydisRegisterGetId(reg);
    if ((id < 0) || (id >= (ZyanI8)ZYDIS_MEMORY_PLAN_GPR_COUNT))
    {
        return ZYDIS_STATUS_MEMORY_PLAN_UNSUPPORTED;
    }
    const ZydisRegisterClass reg_class = ZydisRegisterGetClass(reg);
    if ((reg_class != ZYDIS_REGCLASS_GPR8) && (reg_class != ZYDIS_REGCLASS_GPR16) &&
        (reg_class != ZYDIS_REGCLASS_GPR32) && (reg_class != ZYDIS_REGCLASS_GPR64))
    {
        return ZYDIS_STATUS_MEMORY_PLAN_UNSUPPORTED;
    }
    if (!(record->gpr_valid & ((ZyanU16)1u << id)))
    {
        return ZYDIS_STATUS_MEMORY_PLAN_UNSUPPORTED;
    }
    *value = record->gpr[id];
    return ZYAN_STATUS_SUCCESS;
}

static ZyanStatus ZydisMpComputeAddress(const ZydisDecodedInstruction* instruction,
    const ZydisDecodedOperand* operand, const ZydisMemoryPlanRecord* record,
    ZyanU64* result_address, ZydisMemoryPlanUnsupportedReason* reason)
{
    const ZyanU8 address_width = instruction->address_width;
    if ((address_width != 32) && (address_width != 64))
    {
        *reason = ZYDIS_MEMORY_PLAN_UNSUPPORTED_MACHINE_MODE;
        return ZYDIS_STATUS_MEMORY_PLAN_UNSUPPORTED;
    }

    const ZydisRegister base  = operand->mem.base;
    const ZydisRegister index = operand->mem.index;
    const ZyanI64 displacement = operand->mem.disp.value;
    ZyanU64 offset = 0;

    if ((base == ZYDIS_REGISTER_NONE) && (index == ZYDIS_REGISTER_NONE))
    {
        // Absolute address. The displacement's physical width determines its interpretation:
        // a 32-bit displacement must be zero-extended (Zydis stores it sign-extended), while a
        // 64-bit displacement already holds the full address bit pattern.
        if (operand->mem.disp.size == 64)
        {
            offset = (ZyanU64)displacement;
        }
        else if (operand->mem.disp.size == 32)
        {
            offset = (ZyanU64)(ZyanU32)(ZyanU64)displacement;
        }
        else
        {
            // Absolute addressing in 64-bit mode only uses disp32/disp64. Smaller displacements
            // cannot be reached without a base/index register, so this should not occur.
            offset = (ZyanU64)(ZyanU32)(ZyanU64)displacement;
        }
    }
    else if ((base == ZYDIS_REGISTER_RIP) || (base == ZYDIS_REGISTER_EIP))
    {
        ZyanU64 next_address = 0;
        if (!ZydisMpAddU64(record->instruction_address, instruction->length, &next_address))
        {
            *reason = ZYDIS_MEMORY_PLAN_UNSUPPORTED_ADDRESS_OVERFLOW;
            return ZYDIS_STATUS_MEMORY_PLAN_ADDRESS_OVERFLOW;
        }
        if (base == ZYDIS_REGISTER_EIP)
        {
            // 32-bit address width: wrap modulo 2^32, then zero-extend.
            const ZyanU32 next32 = (ZyanU32)next_address;
            const ZyanU32 disp32 = (ZyanU32)(ZyanU64)displacement;
            const ZyanU32 sum32  = (ZyanU32)(next32 + disp32);
            offset = sum32;
        }
        else
        {
            if (!ZydisMpAddU64I64(next_address, displacement, &offset))
            {
                *reason = ZYDIS_MEMORY_PLAN_UNSUPPORTED_ADDRESS_OVERFLOW;
                return ZYDIS_STATUS_MEMORY_PLAN_ADDRESS_OVERFLOW;
            }
        }
    }
    else if (address_width == 32)
    {
        // 32-bit address size: registers are truncated to 32 bits, arithmetic wraps modulo
        // 2^32 and the final offset is zero-extended.
        ZyanU32 sum32 = 0;
        ZyanU64 reg_value = 0;
        const ZyanStatus status = ZydisMpGetGpr(record, base, &reg_value);
        if (!ZYAN_SUCCESS(status))
        {
            *reason = ZYDIS_MEMORY_PLAN_UNSUPPORTED_UNKNOWN_REGISTER;
            return ZYDIS_STATUS_MEMORY_PLAN_UNSUPPORTED;
        }
        if (base != ZYDIS_REGISTER_NONE)
        {
            sum32 = (ZyanU32)(sum32 + (ZyanU32)reg_value);
        }
        const ZyanStatus index_status = ZydisMpGetGpr(record, index, &reg_value);
        if (!ZYAN_SUCCESS(index_status))
        {
            *reason = ZYDIS_MEMORY_PLAN_UNSUPPORTED_UNKNOWN_REGISTER;
            return ZYDIS_STATUS_MEMORY_PLAN_UNSUPPORTED;
        }
        if (index != ZYDIS_REGISTER_NONE)
        {
            const ZyanU32 scaled = (ZyanU32)((ZyanU32)reg_value *
                (ZyanU32)operand->mem.scale);
            sum32 = (ZyanU32)(sum32 + scaled);
        }
        sum32 = (ZyanU32)(sum32 + (ZyanU32)(ZyanU64)displacement);
        offset = sum32;
    }
    else
    {
        // 64-bit address size: checked arithmetic, overflow is rejected instead of wrapped.
        ZyanU64 reg_value = 0;
        const ZyanStatus status = ZydisMpGetGpr(record, base, &reg_value);
        if (!ZYAN_SUCCESS(status))
        {
            *reason = ZYDIS_MEMORY_PLAN_UNSUPPORTED_UNKNOWN_REGISTER;
            return ZYDIS_STATUS_MEMORY_PLAN_UNSUPPORTED;
        }
        if (base != ZYDIS_REGISTER_NONE)
        {
            if (!ZydisMpAddU64(offset, reg_value, &offset))
            {
                *reason = ZYDIS_MEMORY_PLAN_UNSUPPORTED_ADDRESS_OVERFLOW;
                return ZYDIS_STATUS_MEMORY_PLAN_ADDRESS_OVERFLOW;
            }
        }
        const ZyanStatus index_status = ZydisMpGetGpr(record, index, &reg_value);
        if (!ZYAN_SUCCESS(index_status))
        {
            *reason = ZYDIS_MEMORY_PLAN_UNSUPPORTED_UNKNOWN_REGISTER;
            return ZYDIS_STATUS_MEMORY_PLAN_UNSUPPORTED;
        }
        if (index != ZYDIS_REGISTER_NONE)
        {
            ZyanU64 scaled = 0;
            if (!ZydisMpMulU64(reg_value, (ZyanU64)operand->mem.scale, &scaled) ||
                !ZydisMpAddU64(offset, scaled, &offset))
            {
                *reason = ZYDIS_MEMORY_PLAN_UNSUPPORTED_ADDRESS_OVERFLOW;
                return ZYDIS_STATUS_MEMORY_PLAN_ADDRESS_OVERFLOW;
            }
        }
        if (!ZydisMpAddU64I64(offset, displacement, &offset))
        {
            *reason = ZYDIS_MEMORY_PLAN_UNSUPPORTED_ADDRESS_OVERFLOW;
            return ZYDIS_STATUS_MEMORY_PLAN_ADDRESS_OVERFLOW;
        }
    }

    // Add the segment base (only FS/GS have a non-zero base in 64-bit mode).
    ZyanU64 segment_base = 0;
    if (operand->mem.segment == ZYDIS_REGISTER_FS)
    {
        if (!(record->segment_valid & 0x01u))
        {
            *reason = ZYDIS_MEMORY_PLAN_UNSUPPORTED_SEGMENT_BASE;
            return ZYDIS_STATUS_MEMORY_PLAN_UNSUPPORTED;
        }
        segment_base = record->fs_base;
    }
    else if (operand->mem.segment == ZYDIS_REGISTER_GS)
    {
        if (!(record->segment_valid & 0x02u))
        {
            *reason = ZYDIS_MEMORY_PLAN_UNSUPPORTED_SEGMENT_BASE;
            return ZYDIS_STATUS_MEMORY_PLAN_UNSUPPORTED;
        }
        segment_base = record->gs_base;
    }

    if (!ZydisMpAddU64(offset, segment_base, result_address))
    {
        *reason = ZYDIS_MEMORY_PLAN_UNSUPPORTED_ADDRESS_OVERFLOW;
        return ZYDIS_STATUS_MEMORY_PLAN_ADDRESS_OVERFLOW;
    }
    return ZYAN_STATUS_SUCCESS;
}

/* ============================================================================================== */
/* Execution record analysis                                                                      */
/* ============================================================================================== */

static ZyanStatus ZydisMpAnalyzeRecord(const ZydisDecoder* decoder,
    const ZydisMemoryPlanRecord* record, ZyanU32 record_index, ZydisMpRecord* analysis,
    ZydisMemoryPlan* result)
{
    ZYAN_MEMSET(analysis, 0, sizeof(*analysis));

    ZydisDecodedInstruction instruction;
    ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];
    const ZyanStatus decode_status = ZydisDecoderDecodeFull(decoder, record->instruction_bytes,
        record->instruction_length, &instruction, operands);
    if (!ZYAN_SUCCESS(decode_status))
    {
        ZydisMpAddDiagnostic(result, record_index, ZYDIS_MEMORY_PLAN_INDEX_NONE,
            ZYDIS_MEMORY_PLAN_OPERAND_NONE, ZYDIS_MEMORY_PLAN_UNSUPPORTED_DECODE_ERROR);
        return ZYDIS_STATUS_MEMORY_PLAN_UNSUPPORTED;
    }
    if (instruction.machine_mode != ZYDIS_MACHINE_MODE_LONG_64)
    {
        ZydisMpAddDiagnostic(result, record_index, ZYDIS_MEMORY_PLAN_INDEX_NONE,
            ZYDIS_MEMORY_PLAN_OPERAND_NONE, ZYDIS_MEMORY_PLAN_UNSUPPORTED_MACHINE_MODE);
        return ZYDIS_STATUS_MEMORY_PLAN_UNSUPPORTED;
    }
    if ((instruction.address_width != 32) && (instruction.address_width != 64))
    {
        ZydisMpAddDiagnostic(result, record_index, ZYDIS_MEMORY_PLAN_INDEX_NONE,
            ZYDIS_MEMORY_PLAN_OPERAND_NONE, ZYDIS_MEMORY_PLAN_UNSUPPORTED_MACHINE_MODE);
        return ZYDIS_STATUS_MEMORY_PLAN_UNSUPPORTED;
    }

    // Classify the memory operands that the record contains.
    ZyanBool has_memory = ZYAN_FALSE;
    ZyanBool has_implicit_memory = ZYAN_FALSE;
    ZyanU8 first_memory_operand = ZYDIS_MEMORY_PLAN_OPERAND_NONE;
    for (ZyanU8 i = 0; i < instruction.operand_count; ++i)
    {
        if (operands[i].type != ZYDIS_OPERAND_TYPE_MEMORY)
        {
            continue;
        }
        if (first_memory_operand == ZYDIS_MEMORY_PLAN_OPERAND_NONE)
        {
            first_memory_operand = i;
        }
        has_memory = ZYAN_TRUE;
        if (operands[i].visibility != ZYDIS_OPERAND_VISIBILITY_EXPLICIT)
        {
            has_implicit_memory = ZYAN_TRUE;
        }
    }

    const ZyanU64 rep_mask = ZYDIS_ATTRIB_HAS_REP | ZYDIS_ATTRIB_HAS_REPE |
        ZYDIS_ATTRIB_HAS_REPNE;
    const ZyanBool is_repeated = (instruction.attributes & rep_mask) != 0;
    if (is_repeated && has_memory)
    {
        ZydisMpAddDiagnostic(result, record_index, ZYDIS_MEMORY_PLAN_INDEX_NONE,
            has_memory ? first_memory_operand : ZYDIS_MEMORY_PLAN_OPERAND_NONE,
            ZYDIS_MEMORY_PLAN_UNSUPPORTED_STRING_REPEAT);
        return ZYDIS_STATUS_MEMORY_PLAN_UNSUPPORTED;
    }
    if (has_implicit_memory)
    {
        ZydisMpAddDiagnostic(result, record_index, ZYDIS_MEMORY_PLAN_INDEX_NONE,
            first_memory_operand, ZYDIS_MEMORY_PLAN_UNSUPPORTED_IMPLICIT_MEMORY);
        return ZYDIS_STATUS_MEMORY_PLAN_UNSUPPORTED;
    }

    if (!has_memory)
    {
        // No memory operand at all: nothing to observe, and no access to hide.
        return ZYAN_STATUS_SUCCESS;
    }

    if (instruction.mnemonic == ZYDIS_MNEMONIC_LEA)
    {
        // Address generation only, not a memory access.
        return ZYAN_STATUS_SUCCESS;
    }

    const ZyanBool whitelisted = ZydisMpIsWhitelistedMnemonic(instruction.mnemonic);
    if (!whitelisted)
    {
        // A memory operand on an instruction outside the supported set cannot be classified and
        // must never be silently treated as access-free.
        ZydisMpAddDiagnostic(result, record_index, ZYDIS_MEMORY_PLAN_INDEX_NONE,
            first_memory_operand, ZYDIS_MEMORY_PLAN_UNSUPPORTED_INSTRUCTION);
        return ZYDIS_STATUS_MEMORY_PLAN_UNSUPPORTED;
    }

    for (ZyanU8 i = 0; i < instruction.operand_count; ++i)
    {
        if (operands[i].type != ZYDIS_OPERAND_TYPE_MEMORY)
        {
            continue;
        }

        if (operands[i].mem.type != ZYDIS_MEMOP_TYPE_MEM)
        {
            ZydisMpAddDiagnostic(result, record_index, ZYDIS_MEMORY_PLAN_INDEX_NONE, i,
                ZYDIS_MEMORY_PLAN_UNSUPPORTED_MEMORY_TYPE);
            return ZYDIS_STATUS_MEMORY_PLAN_UNSUPPORTED;
        }
        if ((operands[i].element_count != 1) ||
            ((operands[i].size != 8) && (operands[i].size != 16) &&
             (operands[i].size != 32) && (operands[i].size != 64)))
        {
            ZydisMpAddDiagnostic(result, record_index, ZYDIS_MEMORY_PLAN_INDEX_NONE, i,
                ZYDIS_MEMORY_PLAN_UNSUPPORTED_WIDTH);
            return ZYDIS_STATUS_MEMORY_PLAN_UNSUPPORTED;
        }
        const ZydisMemoryPlanAccess action = ZydisMpNormalizeActions(operands[i].actions);
        if (action == ZYDIS_MEMORY_PLAN_ACCESS_NONE)
        {
            ZydisMpAddDiagnostic(result, record_index, ZYDIS_MEMORY_PLAN_INDEX_NONE, i,
                ZYDIS_MEMORY_PLAN_UNSUPPORTED_INSTRUCTION);
            return ZYDIS_STATUS_MEMORY_PLAN_UNSUPPORTED;
        }

        ZyanU64 address = 0;
        ZydisMemoryPlanUnsupportedReason reason = ZYDIS_MEMORY_PLAN_UNSUPPORTED_NONE;
        const ZyanStatus address_status = ZydisMpComputeAddress(&instruction, &operands[i],
            record, &address, &reason);
        if (!ZYAN_SUCCESS(address_status))
        {
            ZydisMpAddDiagnostic(result, record_index, ZYDIS_MEMORY_PLAN_INDEX_NONE, i, reason);
            return address_status;
        }

        const ZyanU8 length = ZydisMpLengthFromBits(operands[i].size);
        if (!ZydisMpRangeValid(address, length))
        {
            ZydisMpAddDiagnostic(result, record_index, ZYDIS_MEMORY_PLAN_INDEX_NONE, i,
                ZYDIS_MEMORY_PLAN_UNSUPPORTED_ADDRESS_OVERFLOW);
            return ZYDIS_STATUS_MEMORY_PLAN_ADDRESS_OVERFLOW;
        }

        if (analysis->access_count >= ZYDIS_MP_MAX_RECORD_ACCESSES)
        {
            ZydisMpAddDiagnostic(result, record_index, ZYDIS_MEMORY_PLAN_INDEX_NONE, i,
                ZYDIS_MEMORY_PLAN_UNSUPPORTED_INSTRUCTION);
            return ZYDIS_STATUS_MEMORY_PLAN_UNSUPPORTED;
        }
        ZydisMpAccess* access = &analysis->accesses[analysis->access_count++];
        access->address = address;
        access->length  = length;
        access->action  = action;
    }

    return ZYAN_STATUS_SUCCESS;
}

/* ============================================================================================== */
/* Target expansion                                                                               */
/* ============================================================================================== */

typedef struct ZydisMpTargets_
{
    ZydisMpTargetByte bytes[ZYDIS_MEMORY_PLAN_MAX_TARGET_BYTES];
    ZyanU32 byte_count;
    ZyanU64 requirement_mask;
} ZydisMpTargets;

static ZyanStatus ZydisMpExpandTargets(const ZydisMemoryPlanTarget* targets,
    ZyanU32 target_count, ZydisMpTargets* out, ZydisMemoryPlan* result)
{
    ZYAN_MEMSET(out, 0, sizeof(*out));

    for (ZyanU32 t = 0; t < target_count; ++t)
    {
        const ZydisMemoryPlanTarget* target = &targets[t];
        if ((target->length == 0) ||
            ((target->access != ZYDIS_MEMORY_PLAN_ACCESS_READ) &&
             (target->access != ZYDIS_MEMORY_PLAN_ACCESS_WRITE) &&
             (target->access != ZYDIS_MEMORY_PLAN_ACCESS_READWRITE)))
        {
            return ZYAN_STATUS_INVALID_ARGUMENT;
        }

        if (!ZydisMpRangeValid(target->address, target->length))
        {
            // The last byte of the range is not representable in the 64-bit address space.
            ZydisMpAddDiagnostic(result, ZYDIS_MEMORY_PLAN_INDEX_NONE, t,
                ZYDIS_MEMORY_PLAN_OPERAND_NONE,
                ZYDIS_MEMORY_PLAN_UNSUPPORTED_ADDRESS_OVERFLOW);
            return ZYDIS_STATUS_MEMORY_PLAN_ADDRESS_OVERFLOW;
        }

        for (ZyanU32 offset = 0; offset < target->length; ++offset)
        {
            const ZyanU64 address = target->address + offset;
            ZyanU32 index = 0;
            while ((index < out->byte_count) && (out->bytes[index].address != address))
            {
                ++index;
            }
            if (index == out->byte_count)
            {
                if (out->byte_count >= ZYDIS_MEMORY_PLAN_MAX_TARGET_BYTES)
                {
                    return ZYAN_STATUS_INVALID_ARGUMENT;
                }
                out->bytes[out->byte_count].address = address;
                out->bytes[out->byte_count].access  = ZYDIS_MEMORY_PLAN_ACCESS_NONE;
                ++out->byte_count;
            }
            out->bytes[index].access =
                (ZydisMemoryPlanAccess)(out->bytes[index].access | target->access);
        }
    }

    // Sort target bytes by address for deterministic output and stable requirement bit indices.
    for (ZyanU32 i = 1; i < out->byte_count; ++i)
    {
        const ZydisMpTargetByte value = out->bytes[i];
        ZyanU32 j = i;
        while ((j > 0) && (out->bytes[j - 1].address > value.address))
        {
            out->bytes[j] = out->bytes[j - 1];
            --j;
        }
        out->bytes[j] = value;
    }

    for (ZyanU32 i = 0; i < out->byte_count; ++i)
    {
        if (out->bytes[i].access & ZYDIS_MEMORY_PLAN_ACCESS_READ)
        {
            out->requirement_mask |= ((ZyanU64)1u << (2u * i));
        }
        if (out->bytes[i].access & ZYDIS_MEMORY_PLAN_ACCESS_WRITE)
        {
            out->requirement_mask |= ((ZyanU64)1u << (2u * i + 1u));
        }
    }
    return ZYAN_STATUS_SUCCESS;
}

/* ============================================================================================== */
/* Candidate slots                                                                                */
/* ============================================================================================== */

static ZyanBool ZydisMpTriggerFires(ZydisMemoryPlanAccess trigger,
    ZydisMemoryPlanAccess access)
{
    // A `WRITE` slot only fires on accesses that write; a `READWRITE` slot fires on any access
    // (read-only accesses are caught by hardware data-watchpoints on read/write configurations).
    if (trigger == ZYDIS_MEMORY_PLAN_ACCESS_WRITE)
    {
        return (access & ZYDIS_MEMORY_PLAN_ACCESS_WRITE) != 0;
    }
    return access != ZYDIS_MEMORY_PLAN_ACCESS_NONE;
}

static ZyanBool ZydisMpSlotCoversByteWithTrigger(const ZydisMemoryPlanSlot* slot,
    ZyanU64 address, ZydisMemoryPlanAccess required)
{
    if (!ZydisMpRangeContains(slot->address, slot->length, address))
    {
        return ZYAN_FALSE;
    }
    if (required & ZYDIS_MEMORY_PLAN_ACCESS_READ)
    {
        if (slot->trigger != ZYDIS_MEMORY_PLAN_ACCESS_READWRITE)
        {
            return ZYAN_FALSE;
        }
    }
    // A write requirement is satisfied by both `WRITE` and `READWRITE` triggers.
    return ZYAN_TRUE;
}

static ZyanU64 ZydisMpCandidateCoverage(const ZydisMpTargets* targets,
    ZyanU64 address, ZyanU8 length, ZydisMemoryPlanAccess trigger)
{
    ZydisMemoryPlanSlot slot;
    slot.address = address;
    slot.length  = length;
    slot.trigger = trigger;

    ZyanU64 mask = 0;
    for (ZyanU32 i = 0; i < targets->byte_count; ++i)
    {
        const ZydisMpTargetByte* byte = &targets->bytes[i];
        if (!ZydisMpSlotCoversByteWithTrigger(&slot, byte->address, byte->access))
        {
            continue;
        }
        if (byte->access & ZYDIS_MEMORY_PLAN_ACCESS_READ)
        {
            mask |= ((ZyanU64)1u << (2u * i));
        }
        if (byte->access & ZYDIS_MEMORY_PLAN_ACCESS_WRITE)
        {
            mask |= ((ZyanU64)1u << (2u * i + 1u));
        }
    }
    return mask;
}

static ZyanStatus ZydisMpEnumerateCandidates(const ZydisMpTargets* targets,
    const ZydisMpRecord* records, ZyanU32 record_count, ZydisMpCandidate* candidates,
    ZyanU32* candidate_count)
{
    static const ZyanU8 lengths[4] = { 1u, 2u, 4u, 8u };
    static const ZydisMemoryPlanAccess triggers[2] =
        { ZYDIS_MEMORY_PLAN_ACCESS_WRITE, ZYDIS_MEMORY_PLAN_ACCESS_READWRITE };

    *candidate_count = 0;
    for (ZyanU32 t = 0; t < targets->byte_count; ++t)
    {
        for (ZyanU32 l = 0; l < 4; ++l)
        {
            const ZyanU8 length = lengths[l];
            const ZyanU64 address = targets->bytes[t].address &
                ~((ZyanU64)length - 1u);
            if (!ZydisMpRangeValid(address, length))
            {
                // The watchpoint window would extend past the address space; no hardware slot
                // can represent it, so the candidate is simply unavailable.
                continue;
            }
            for (ZyanU32 g = 0; g < 2; ++g)
            {
                const ZydisMemoryPlanAccess trigger = triggers[g];
                const ZyanU64 coverage = ZydisMpCandidateCoverage(targets, address, length,
                    trigger);
                if (!coverage)
                {
                    continue;
                }

                // Deduplicate identical (address, length, trigger) candidates.
                ZyanU32 index = 0;
                while ((index < *candidate_count) &&
                    !((candidates[index].address == address) &&
                      (candidates[index].length == length) &&
                      (candidates[index].trigger == trigger)))
                {
                    ++index;
                }
                if (index == *candidate_count)
                {
                    if (*candidate_count >= ZYDIS_MP_MAX_CANDIDATES)
                    {
                        return ZYAN_STATUS_OUT_OF_RESOURCES;
                    }
                    ZydisMpCandidate* candidate = &candidates[*candidate_count];
                    candidate->address       = address;
                    candidate->length        = length;
                    candidate->trigger       = trigger;
                    candidate->coverage_mask = coverage;
                    candidate->trigger_mask.lo = 0;
                    candidate->trigger_mask.hi = 0;
                    ++(*candidate_count);
                    index = *candidate_count - 1;
                }

                // Pre-compute the set of records triggered by this slot.
                for (ZyanU32 r = 0; r < record_count; ++r)
                {
                    for (ZyanU32 a = 0; a < records[r].access_count; ++a)
                    {
                        const ZydisMpAccess* access = &records[r].accesses[a];
                        if (!ZydisMpTriggerFires(trigger, access->action))
                        {
                            continue;
                        }
                        if (ZydisMpRangesOverlap(address, length, access->address,
                            access->length))
                        {
                            ZydisMpMaskSet(&candidates[index].trigger_mask, r);
                            break;
                        }
                    }
                }
            }
        }
    }

    // Sort candidates by (address, length, trigger) for deterministic search order.
    for (ZyanU32 i = 1; i < *candidate_count; ++i)
    {
        const ZydisMpCandidate value = candidates[i];
        ZyanU32 j = i;
        while (j > 0)
        {
            const ZydisMpCandidate* previous = &candidates[j - 1];
            const ZyanBool ordered = (previous->address < value.address) ||
                ((previous->address == value.address) && (previous->length < value.length)) ||
                ((previous->address == value.address) && (previous->length == value.length) &&
                 (previous->trigger < value.trigger));
            if (ordered)
            {
                break;
            }
            candidates[j] = candidates[j - 1];
            --j;
        }
        candidates[j] = value;
    }
    return ZYAN_STATUS_SUCCESS;
}

/* ============================================================================================== */
/* Plan comparison                                                                                */
/* ============================================================================================== */

typedef struct ZydisMpSearchResult_
{
    ZyanU32 noise;
    ZyanU8 count;
    ZyanU32 bytes;
    ZyanU8 indices[ZYDIS_MEMORY_PLAN_MAX_SLOTS];
} ZydisMpSearchResult;

static void ZydisMpSortSlotIndices(const ZydisMpCandidate* candidates, ZyanU8* indices,
    ZyanU8 count)
{
    for (ZyanU8 i = 1; i < count; ++i)
    {
        const ZyanU8 value = indices[i];
        const ZydisMpCandidate* candidate = &candidates[value];
        ZyanU8 j = i;
        while (j > 0)
        {
            const ZydisMpCandidate* previous = &candidates[indices[j - 1]];
            const ZyanBool ordered = (previous->address < candidate->address) ||
                ((previous->address == candidate->address) &&
                 (previous->length < candidate->length)) ||
                ((previous->address == candidate->address) &&
                 (previous->length == candidate->length) &&
                 (previous->trigger < candidate->trigger));
            if (ordered)
            {
                break;
            }
            indices[j] = indices[j - 1];
            --j;
        }
        indices[j] = value;
    }
}

/**
 * Compares two plans. Returns `ZYAN_TRUE` if `left` is strictly better than `right`.
 *
 * Ordering: fewer noise records, then fewer slots, then fewer watched bytes, then
 * lexicographic order of the (address, length, trigger) slot sequence.
 */
static ZyanBool ZydisMpBetter(const ZydisMpCandidate* candidates,
    const ZydisMpSearchResult* left, const ZydisMpSearchResult* right)
{
    if (left->noise != right->noise)
    {
        return left->noise < right->noise;
    }
    if (left->count != right->count)
    {
        return left->count < right->count;
    }
    if (left->bytes != right->bytes)
    {
        return left->bytes < right->bytes;
    }
    for (ZyanU8 i = 0; i < left->count; ++i)
    {
        const ZydisMpCandidate* a = &candidates[left->indices[i]];
        const ZydisMpCandidate* b = &candidates[right->indices[i]];
        if (a->address != b->address)
        {
            return a->address < b->address;
        }
        if (a->length != b->length)
        {
            return a->length < b->length;
        }
        if (a->trigger != b->trigger)
        {
            return a->trigger < b->trigger;
        }
    }
    return ZYAN_FALSE;
}

/* ============================================================================================== */
/* Exact search                                                                                   */
/* ============================================================================================== */

typedef struct ZydisMpSearchState_
{
    const ZydisMpCandidate* candidates;
    ZyanU32 candidate_count;
    ZyanU64 requirement_mask;
    ZydisMpMask target_hit_mask;
    ZyanU8 max_slots;
    ZyanU8 chosen[ZYDIS_MEMORY_PLAN_MAX_SLOTS];
    ZydisMpSearchResult best;
    ZyanBool has_best;
} ZydisMpSearchState;

static void ZydisMpConsider(ZydisMpSearchState* state, ZydisMpMask trigger_union,
    ZyanU32 bytes, ZyanU8 count)
{
    ZyanU8 sorted_indices[ZYDIS_MEMORY_PLAN_MAX_SLOTS];
    for (ZyanU8 i = 0; i < count; ++i)
    {
        sorted_indices[i] = state->chosen[i];
    }
    ZydisMpSortSlotIndices(state->candidates, sorted_indices, count);

    ZydisMpSearchResult candidate;
    candidate.noise = ZydisMpPopCountMask(ZydisMpMaskAndNot(trigger_union,
        state->target_hit_mask));
    candidate.count = count;
    candidate.bytes = bytes;
    for (ZyanU8 i = 0; i < count; ++i)
    {
        candidate.indices[i] = sorted_indices[i];
    }
    for (ZyanU8 i = count; i < ZYDIS_MEMORY_PLAN_MAX_SLOTS; ++i)
    {
        candidate.indices[i] = 0;
    }

    if (!state->has_best || ZydisMpBetter(state->candidates, &candidate, &state->best))
    {
        state->best = candidate;
        state->has_best = ZYAN_TRUE;
    }
}

static void ZydisMpSearch(ZydisMpSearchState* state, ZyanU64 covered, ZyanU32 bytes,
    ZydisMpMask trigger_union, ZyanU8 depth)
{
    if (covered == state->requirement_mask)
    {
        ZydisMpConsider(state, trigger_union, bytes, depth);
        return;
    }
    if (depth >= state->max_slots)
    {
        return;
    }

    // Branch on the lowest currently-uncovered requirement bit. Every valid plan has to cover
    // this requirement with some candidate, so restricting the branch to those candidates is
    // exhaustive.
    ZyanU32 bit = 0;
    while (((covered >> bit) & 1u) || !(state->requirement_mask & ((ZyanU64)1u << bit)))
    {
        ++bit;
    }
    const ZyanU64 bit_mask = ((ZyanU64)1u << bit);

    for (ZyanU32 c = 0; c < state->candidate_count; ++c)
    {
        const ZydisMpCandidate* candidate = &state->candidates[c];
        if (!(candidate->coverage_mask & bit_mask))
        {
            continue;
        }
        const ZyanU64 new_covered = covered | candidate->coverage_mask;
        if (new_covered == covered)
        {
            continue;
        }
        state->chosen[depth] = (ZyanU8)c;
        ZydisMpSearch(state, new_covered, bytes + candidate->length,
            ZydisMpMaskOr(trigger_union, candidate->trigger_mask), depth + 1u);
    }
}

/* ============================================================================================== */
/* Analysis context and finalization                                                              */
/* ============================================================================================== */

typedef struct ZydisMpContext_
{
    ZydisDecoder decoder;
    ZydisMpRecord records[ZYDIS_MEMORY_PLAN_MAX_RECORDS];
    ZyanU32 record_count;
    ZydisMpMask target_hit_mask;
    ZydisMpTargets targets;
    ZyanU32 access_count;
} ZydisMpContext;

static ZyanStatus ZydisMpAnalyzeAll(ZydisMpContext* ctx, const ZydisMemoryPlanRecord* records,
    ZyanU32 record_count, ZydisMemoryPlan* result)
{
    ZYAN_MEMSET(ctx, 0, sizeof(*ctx));
    ctx->record_count = record_count;
    const ZyanStatus init_status = ZydisDecoderInit(&ctx->decoder,
        ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    if (!ZYAN_SUCCESS(init_status))
    {
        return init_status;
    }

    for (ZyanU32 r = 0; r < record_count; ++r)
    {
        if ((records[r].instruction_bytes == ZYAN_NULL) ||
            (records[r].instruction_length == 0) ||
            (records[r].instruction_length > ZYDIS_MAX_INSTRUCTION_LENGTH))
        {
            return ZYAN_STATUS_INVALID_ARGUMENT;
        }
        const ZyanStatus status = ZydisMpAnalyzeRecord(&ctx->decoder, &records[r], r,
            &ctx->records[r], result);
        if (!ZYAN_SUCCESS(status))
        {
            return status;
        }
        ctx->access_count += ctx->records[r].access_count;
    }
    return ZYAN_STATUS_SUCCESS;
}

/**
 * Marks all records that genuinely access at least one target byte. Such records never count as
 * noise, independent of the access category.
 */
static void ZydisMpComputeTargetHits(ZydisMpContext* ctx)
{
    ctx->target_hit_mask.lo = 0;
    ctx->target_hit_mask.hi = 0;
    for (ZyanU32 r = 0; r < ctx->record_count; ++r)
    {
        for (ZyanU32 a = 0; a < ctx->records[r].access_count; ++a)
        {
            const ZydisMpAccess* access = &ctx->records[r].accesses[a];
            for (ZyanU32 t = 0; t < ctx->targets.byte_count; ++t)
            {
                if (ZydisMpRangeContains(access->address, access->length,
                    ctx->targets.bytes[t].address))
                {
                    ZydisMpMaskSet(&ctx->target_hit_mask, r);
                    break;
                }
            }
        }
    }
}

static ZyanBool ZydisMpAccessIntersectsSlot(const ZydisMpAccess* access,
    const ZydisMemoryPlanSlot* slot)
{
    if (!ZydisMpTriggerFires(slot->trigger, access->action))
    {
        return ZYAN_FALSE;
    }
    return ZydisMpRangesOverlap(slot->address, slot->length, access->address,
        access->length);
}

static void ZydisMpSortSlots(ZydisMemoryPlanSlot* slots, ZyanU8 count)
{
    for (ZyanU8 i = 1; i < count; ++i)
    {
        const ZydisMemoryPlanSlot value = slots[i];
        ZyanU8 j = i;
        while (j > 0)
        {
            const ZydisMemoryPlanSlot* previous = &slots[j - 1];
            const ZyanBool ordered = (previous->address < value.address) ||
                ((previous->address == value.address) && (previous->length < value.length)) ||
                ((previous->address == value.address) && (previous->length == value.length) &&
                 (previous->trigger < value.trigger));
            if (ordered)
            {
                break;
            }
            slots[j] = slots[j - 1];
            --j;
        }
        slots[j] = value;
    }
}

static ZyanStatus ZydisMpValidateSlot(const ZydisMemoryPlanSlot* slot)
{
    if ((slot->length != 1) && (slot->length != 2) && (slot->length != 4) &&
        (slot->length != 8))
    {
        return ZYAN_STATUS_INVALID_ARGUMENT;
    }
    if (slot->address & ((ZyanU64)slot->length - 1u))
    {
        return ZYAN_STATUS_INVALID_ARGUMENT;
    }
    if ((slot->trigger != ZYDIS_MEMORY_PLAN_ACCESS_WRITE) &&
        (slot->trigger != ZYDIS_MEMORY_PLAN_ACCESS_READWRITE))
    {
        return ZYAN_STATUS_INVALID_ARGUMENT;
    }
    if (!ZydisMpRangeValid(slot->address, slot->length))
    {
        return ZYAN_STATUS_INVALID_ARGUMENT;
    }
    return ZYAN_STATUS_SUCCESS;
}

/**
 * Fills the complete result (slots, coverage, noise evidence, counters) from a set of validated
 * slots. This is the single code path used by both `ZydisMemoryPlanBuild` and
 * `ZydisMemoryPlanEvaluate`, guaranteeing that re-applying a plan reproduces the same cost.
 */
static ZyanStatus ZydisMpFinalize(ZydisMpContext* ctx, const ZydisMemoryPlanSlot* input_slots,
    ZyanU8 slot_count, ZydisMemoryPlan* result)
{
    ZYAN_MEMSET(result->slots, 0, sizeof(result->slots));
    ZYAN_MEMSET(result->coverage, 0, sizeof(result->coverage));
    ZYAN_MEMSET(result->noise, 0, sizeof(result->noise));
    result->slot_count = slot_count;
    result->target_byte_count = (ZyanU8)ctx->targets.byte_count;
    result->record_count = ctx->record_count;
    result->access_count = ctx->access_count;
    result->noise_record_count = 0;
    result->watched_byte_count = 0;

    for (ZyanU8 s = 0; s < slot_count; ++s)
    {
        result->slots[s] = input_slots[s];
        result->watched_byte_count += input_slots[s].length;
    }
    ZydisMpSortSlots(result->slots, slot_count);

    // Coverage evidence.
    ZyanU64 covered = 0;
    for (ZyanU32 t = 0; t < ctx->targets.byte_count; ++t)
    {
        ZydisMemoryPlanCoverage* coverage = &result->coverage[t];
        coverage->address = ctx->targets.bytes[t].address;
        coverage->access  = ctx->targets.bytes[t].access;
        coverage->slot_count = 0;
        for (ZyanU8 s = 0; s < slot_count; ++s)
        {
            if (!ZydisMpSlotCoversByteWithTrigger(&result->slots[s], coverage->address,
                coverage->access))
            {
                continue;
            }
            coverage->slot_indices[coverage->slot_count++] = s;
            if (coverage->access & ZYDIS_MEMORY_PLAN_ACCESS_READ)
            {
                covered |= ((ZyanU64)1u << (2u * t));
            }
            if (coverage->access & ZYDIS_MEMORY_PLAN_ACCESS_WRITE)
            {
                covered |= ((ZyanU64)1u << (2u * t + 1u));
            }
        }
    }
    if (covered != ctx->targets.requirement_mask)
    {
        return ZYDIS_STATUS_MEMORY_PLAN_NO_SOLUTION;
    }

    // Noise evidence.
    for (ZyanU32 r = 0; r < ctx->record_count; ++r)
    {
        ZyanU8 slot_mask = 0;
        ZyanU8 representative = ZYDIS_MEMORY_PLAN_OPERAND_NONE;
        for (ZyanU8 s = 0; s < slot_count; ++s)
        {
            for (ZyanU32 a = 0; a < ctx->records[r].access_count; ++a)
            {
                if (ZydisMpAccessIntersectsSlot(&ctx->records[r].accesses[a],
                    &result->slots[s]))
                {
                    slot_mask |= ((ZyanU8)1u << s);
                    if (representative == ZYDIS_MEMORY_PLAN_OPERAND_NONE)
                    {
                        representative = (ZyanU8)a;
                    }
                    break;
                }
            }
        }
        if (!slot_mask || ZydisMpMaskTest(ctx->target_hit_mask, r))
        {
            continue;
        }
        if (result->noise_record_count >= ZYDIS_MEMORY_PLAN_MAX_RECORDS)
        {
            return ZYAN_STATUS_OUT_OF_RESOURCES;
        }
        ZydisMemoryPlanNoise* noise = &result->noise[result->noise_record_count++];
        noise->record_index = r;
        noise->slot_mask    = slot_mask;
        const ZydisMpAccess* access = &ctx->records[r].accesses[representative];
        noise->access_address = access->address;
        noise->access_length  = access->length;
        noise->access_action  = access->action;
    }
    return ZYAN_STATUS_SUCCESS;
}

static ZyanStatus ZydisMpPrepareContext(ZydisMpContext* ctx, ZydisMemoryPlan* result,
    const ZydisMemoryPlanRecord* records, ZyanU32 record_count,
    const ZydisMemoryPlanTarget* targets, ZyanU32 target_count)
{
    ZyanStatus status = ZydisMpAnalyzeAll(ctx, records, record_count, result);
    if (!ZYAN_SUCCESS(status))
    {
        return status;
    }
    status = ZydisMpExpandTargets(targets, target_count, &ctx->targets, result);
    if (!ZYAN_SUCCESS(status))
    {
        return status;
    }
    ZydisMpComputeTargetHits(ctx);
    return ZYAN_STATUS_SUCCESS;
}

/* ============================================================================================== */
/* Public API                                                                                     */
/* ============================================================================================== */

ZyanStatus ZydisMemoryPlanBuild(const ZydisMemoryPlanRecord* records, ZyanU32 record_count,
    const ZydisMemoryPlanTarget* targets, ZyanU32 target_count, ZyanU8 max_slots,
    ZydisMemoryPlan* result)
{
    if ((record_count > ZYDIS_MEMORY_PLAN_MAX_RECORDS) ||
        (target_count > ZYDIS_MEMORY_PLAN_MAX_TARGET_RANGES) ||
        (max_slots > ZYDIS_MEMORY_PLAN_MAX_SLOTS) ||
        (!result) || (record_count && !records) || (target_count && !targets))
    {
        return ZYAN_STATUS_INVALID_ARGUMENT;
    }
    ZYAN_MEMSET(result, 0, sizeof(*result));

    ZydisMpContext ctx;
    const ZyanStatus status = ZydisMpPrepareContext(&ctx, result, records, record_count,
        targets, target_count);
    if (!ZYAN_SUCCESS(status))
    {
        return status;
    }

    if (ctx.targets.byte_count == 0)
    {
        return ZydisMpFinalize(&ctx, ZYAN_NULL, 0, result);
    }
    if (max_slots == 0)
    {
        return ZYDIS_STATUS_MEMORY_PLAN_NO_SOLUTION;
    }

    ZydisMpCandidate candidates[ZYDIS_MP_MAX_CANDIDATES];
    ZyanU32 candidate_count = 0;
    const ZyanStatus enumerate_status = ZydisMpEnumerateCandidates(&ctx.targets, ctx.records,
        ctx.record_count, candidates, &candidate_count);
    if (!ZYAN_SUCCESS(enumerate_status))
    {
        return enumerate_status;
    }

    ZydisMpSearchState search;
    ZYAN_MEMSET(&search, 0, sizeof(search));
    search.candidates      = candidates;
    search.candidate_count = candidate_count;
    search.requirement_mask = ctx.targets.requirement_mask;
    search.target_hit_mask = ctx.target_hit_mask;
    search.max_slots       = max_slots;
    ZydisMpMask empty_mask;
    empty_mask.lo = 0;
    empty_mask.hi = 0;
    ZydisMpSearch(&search, 0, 0, empty_mask, 0);

    if (!search.has_best)
    {
        return ZYDIS_STATUS_MEMORY_PLAN_NO_SOLUTION;
    }

    ZydisMemoryPlanSlot slots[ZYDIS_MEMORY_PLAN_MAX_SLOTS];
    for (ZyanU8 i = 0; i < search.best.count; ++i)
    {
        const ZydisMpCandidate* candidate = &candidates[search.best.indices[i]];
        slots[i].address = candidate->address;
        slots[i].length  = candidate->length;
        slots[i].trigger = candidate->trigger;
    }
    const ZyanStatus finalize_status = ZydisMpFinalize(&ctx, slots, search.best.count, result);
    if (!ZYAN_SUCCESS(finalize_status))
    {
        return finalize_status;
    }

    // Internal consistency: the finalization path must reproduce the search cost exactly.
    if ((result->noise_record_count != search.best.noise) ||
        (result->slot_count != search.best.count) ||
        (result->watched_byte_count != search.best.bytes))
    {
        return ZYAN_STATUS_FAILED;
    }
    return ZYAN_STATUS_SUCCESS;
}

ZyanStatus ZydisMemoryPlanEvaluate(const ZydisMemoryPlanRecord* records, ZyanU32 record_count,
    const ZydisMemoryPlanTarget* targets, ZyanU32 target_count,
    const ZydisMemoryPlanSlot* slots, ZyanU8 slot_count, ZydisMemoryPlan* result)
{
    if ((record_count > ZYDIS_MEMORY_PLAN_MAX_RECORDS) ||
        (target_count > ZYDIS_MEMORY_PLAN_MAX_TARGET_RANGES) ||
        (slot_count > ZYDIS_MEMORY_PLAN_MAX_SLOTS) ||
        (!result) || (record_count && !records) || (target_count && !targets) ||
        (slot_count && !slots))
    {
        return ZYAN_STATUS_INVALID_ARGUMENT;
    }
    ZYAN_MEMSET(result, 0, sizeof(*result));

    ZydisMemoryPlanSlot validated[ZYDIS_MEMORY_PLAN_MAX_SLOTS];
    for (ZyanU8 i = 0; i < slot_count; ++i)
    {
        const ZyanStatus status = ZydisMpValidateSlot(&slots[i]);
        if (!ZYAN_SUCCESS(status))
        {
            return status;
        }
        validated[i] = slots[i];
    }

    ZydisMpContext ctx;
    const ZyanStatus status = ZydisMpPrepareContext(&ctx, result, records, record_count,
        targets, target_count);
    if (!ZYAN_SUCCESS(status))
    {
        return status;
    }
    return ZydisMpFinalize(&ctx, validated, slot_count, result);
}

/* ============================================================================================== */

