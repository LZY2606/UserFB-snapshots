/***************************************************************************************************

  Zydis SFI - graph construction and public validation entry point.

  This module performs the linear Zydis decode of the whole code window, validates the
  exact operand forms allowed by task_support/contract.md using the real decoded
  operands, builds the instruction-level CFG and runs the abstract interpretation
  implemented in SfiFlow.c. No guest code is ever executed.

***************************************************************************************************/

#include "SfiInternal.h"

#include <stdlib.h>
#include <string.h>

/* ============================================================================================== */
/* Small helpers                                                                                  */
/* ============================================================================================== */

static ZyanBool sfi_power_of_two_range(ZyanU64 value, ZyanU64 low, ZyanU64 high)
{
    return value >= low && value <= high && (value & (value - 1)) == 0;
}

static ZyanU64 sfi_width_mask(unsigned width_bits)
{
    if (width_bits >= 64)
    {
        return UINT64_MAX;
    }
    return (UINT64_C(1) << width_bits) - 1;
}

/*
 * Maps any ordinary RAX..R15 alias to its architectural index (0..15) and slice
 * descriptor. Returns `ZYAN_FALSE` for anything outside the 16 ordinary GPRs
 * (R16..R31, vector, segment, RIP, ...).
 */
static ZyanBool sfi_reg_slice(ZydisRegister reg, SfiSlice* slice)
{
    ZydisRegister largest = ZydisRegisterGetLargestEnclosing(
        ZYDIS_MACHINE_MODE_LONG_64, reg);

    unsigned arch;
    switch (largest)
    {
    case ZYDIS_REGISTER_RAX: arch = 0;  break;
    case ZYDIS_REGISTER_RCX: arch = 1;  break;
    case ZYDIS_REGISTER_RDX: arch = 2;  break;
    case ZYDIS_REGISTER_RBX: arch = 3;  break;
    case ZYDIS_REGISTER_RSP: arch = 4;  break;
    case ZYDIS_REGISTER_RBP: arch = 5;  break;
    case ZYDIS_REGISTER_RSI: arch = 6;  break;
    case ZYDIS_REGISTER_RDI: arch = 7;  break;
    case ZYDIS_REGISTER_R8:  arch = 8;  break;
    case ZYDIS_REGISTER_R9:  arch = 9;  break;
    case ZYDIS_REGISTER_R10: arch = 10; break;
    case ZYDIS_REGISTER_R11: arch = 11; break;
    case ZYDIS_REGISTER_R12: arch = 12; break;
    case ZYDIS_REGISTER_R13: arch = 13; break;
    case ZYDIS_REGISTER_R14: arch = 14; break;
    case ZYDIS_REGISTER_R15: arch = 15; break;
    default:
        return ZYAN_FALSE;
    }

    ZydisRegisterWidth width = ZydisRegisterGetWidth(
        ZYDIS_MACHINE_MODE_LONG_64, reg);
    unsigned width_bits;
    switch (width)
    {
    case 8:  width_bits = 8;  break;
    case 16: width_bits = 16; break;
    case 32: width_bits = 32; break;
    case 64: width_bits = 64; break;
    default:
        return ZYAN_FALSE;
    }

    unsigned lo = 0;
    /* AH/CH/DH/BH address bits 8..15. */
    if (width_bits == 8 && (reg == ZYDIS_REGISTER_AH || reg == ZYDIS_REGISTER_CH ||
                            reg == ZYDIS_REGISTER_DH || reg == ZYDIS_REGISTER_BH))
    {
        lo = 8;
    }

    slice->arch = (ZyanU8)arch;
    slice->lo = (ZyanU8)lo;
    slice->width = (ZyanU8)width_bits;
    return ZYAN_TRUE;
}

static ZyanBool sfi_is_jcc(ZydisMnemonic mnemonic)
{
    switch (mnemonic)
    {
    case ZYDIS_MNEMONIC_JB:
    case ZYDIS_MNEMONIC_JBE:
    case ZYDIS_MNEMONIC_JL:
    case ZYDIS_MNEMONIC_JLE:
    case ZYDIS_MNEMONIC_JNB:
    case ZYDIS_MNEMONIC_JNBE:
    case ZYDIS_MNEMONIC_JNL:
    case ZYDIS_MNEMONIC_JNLE:
    case ZYDIS_MNEMONIC_JO:
    case ZYDIS_MNEMONIC_JP:
    case ZYDIS_MNEMONIC_JNO:
    case ZYDIS_MNEMONIC_JNP:
    case ZYDIS_MNEMONIC_JNS:
    case ZYDIS_MNEMONIC_JNZ:
    case ZYDIS_MNEMONIC_JS:
    case ZYDIS_MNEMONIC_JZ:
        return ZYAN_TRUE;
    default:
        return ZYAN_FALSE;
    }
}

/*
 * The contract only allows legacy encodings with ordinary operand-size/REX prefixes.
 * LOCK, REP/REPE/REPNE, segment overrides, address-size overrides and REX2 /
 * vector / extended encodings are unsupported.
 */
static ZyanBool sfi_has_banned_prefix(const ZydisDecodedInstruction* insn)
{
    if (insn->encoding != ZYDIS_INSTRUCTION_ENCODING_LEGACY)
    {
        return ZYAN_TRUE;
    }
    const ZydisInstructionAttributes attr = insn->attributes;
    const ZydisInstructionAttributes banned =
        ZYDIS_ATTRIB_HAS_LOCK |
        ZYDIS_ATTRIB_HAS_REP |
        ZYDIS_ATTRIB_HAS_REPE |
        ZYDIS_ATTRIB_HAS_REPNE |
        ZYDIS_ATTRIB_HAS_SEGMENT |
        ZYDIS_ATTRIB_HAS_ADDRESSSIZE |
        ZYDIS_ATTRIB_HAS_REX2;
    return (attr & banned) != 0;
}

/*
 * Validates the exact data-window memory form `[r15 + index + disp]`, scale 1,
 * displacement non-negative, no segment override (the latter is enforced through the
 * instruction attributes). An omitted index is recorded as 0xFF and means zero.
 */
static ZyanBool sfi_parse_data_mem(const ZydisDecodedOperandMem* mem, SfiSem* sem)
{
    if (mem->type != ZYDIS_MEMOP_TYPE_MEM)
    {
        return ZYAN_FALSE;
    }
    if (mem->base != ZYDIS_REGISTER_R15)
    {
        return ZYAN_FALSE;
    }
    if (mem->disp.value < 0)
    {
        return ZYAN_FALSE;
    }

    if (mem->index == ZYDIS_REGISTER_NONE)
    {
        /* No SIB index: the scale field is irrelevant / reported as zero. */
        sem->mem_index_arch = 0xFF;
    }
    else
    {
        SfiSlice index_slice;
        if (!sfi_reg_slice(mem->index, &index_slice) || index_slice.width != 64)
        {
            return ZYAN_FALSE;
        }
        /* The index must be an ordinary tracked GPR64; R14/R15 are trusted bases. */
        if (index_slice.arch >= SFI_TRACKED_COUNT)
        {
            return ZYAN_FALSE;
        }
        if (mem->scale != 1)
        {
            return ZYAN_FALSE;
        }
        sem->mem_index_arch = index_slice.arch;
    }

    /*
     * The access width and displacement are taken from the decoded operand by the
     * caller (`operand.size` and `mem.disp.value`); this helper only validates the
     * addressing form and records the index register.
     */
    return ZYAN_TRUE;
}

/*
 * Scans every decoded operand (including implicit/hidden ones) for a write to any
 * alias of the reserved R14/R15 bases.
 */
static ZydisSfiReason sfi_scan_reserved_writes(const ZydisDecodedOperand* operands,
    ZyanU8 operand_count)
{
    for (ZyanU8 i = 0; i < operand_count; ++i)
    {
        const ZydisDecodedOperand* op = &operands[i];
        if (op->type != ZYDIS_OPERAND_TYPE_REGISTER)
        {
            continue;
        }
        if ((op->actions & ZYDIS_OPERAND_ACTION_MASK_WRITE) == 0)
        {
            continue;
        }
        SfiSlice slice;
        if (sfi_reg_slice(op->reg.value, &slice) &&
            (slice.arch == SFI_ARCH_R14 || slice.arch == SFI_ARCH_R15))
        {
            return ZYDIS_SFI_RESERVED_WRITE;
        }
    }
    return ZYDIS_SFI_SAFE;
}

/* ============================================================================================== */
/* Instruction form classification                                                                */
/* ============================================================================================== */

/*
 * Classifies one decoded instruction and fills `sem`. Returns
 * `ZYDIS_SFI_SAFE` when the form is accepted (the caller still combines the bundle
 * boundary verdict), or `ZYDIS_SFI_UNSUPPORTED` / `ZYDIS_SFI_RESERVED_WRITE`.
 */
static ZydisSfiReason sfi_classify(const ZydisDecodedInstruction* insn,
    const ZydisDecodedOperand* operands, SfiSem* sem)
{
    memset(sem, 0, sizeof(*sem));
    sem->op = SFI_OP_NONE;
    sem->branch = SFI_BRANCH_NONE;
    sem->mem_index_arch = 0xFF;
    sem->lea_index_arch = 0xFF;

    if (sfi_has_banned_prefix(insn))
    {
        return ZYDIS_SFI_UNSUPPORTED;
    }

    /*
     * Form operands are the explicit/implicit ones; hidden operands (RFLAGS, RIP on
     * branches) are skipped here and covered by the reserved-write scan.
     */
    const ZydisDecodedOperand* form[ZYDIS_MAX_OPERAND_COUNT];
    unsigned form_count = 0;
    for (ZyanU8 i = 0; i < insn->operand_count && i < ZYDIS_MAX_OPERAND_COUNT; ++i)
    {
        if (operands[i].visibility != ZYDIS_OPERAND_VISIBILITY_HIDDEN)
        {
            form[form_count++] = &operands[i];
        }
    }

    ZydisSfiReason reserved = ZYDIS_SFI_SAFE;

    switch (insn->mnemonic)
    {
    case ZYDIS_MNEMONIC_NOP:
        /*
         * NOP has no effective operation; multi-byte NOP addressing syntax never
         * accesses memory. Prefix restrictions above still apply.
         */
        sem->op = SFI_OP_NOP;
        return sfi_scan_reserved_writes(operands, insn->operand_count);

    case ZYDIS_MNEMONIC_JB:
    case ZYDIS_MNEMONIC_JBE:
    case ZYDIS_MNEMONIC_JL:
    case ZYDIS_MNEMONIC_JLE:
    case ZYDIS_MNEMONIC_JNB:
    case ZYDIS_MNEMONIC_JNBE:
    case ZYDIS_MNEMONIC_JNL:
    case ZYDIS_MNEMONIC_JNLE:
    case ZYDIS_MNEMONIC_JO:
    case ZYDIS_MNEMONIC_JP:
    case ZYDIS_MNEMONIC_JNO:
    case ZYDIS_MNEMONIC_JNP:
    case ZYDIS_MNEMONIC_JNS:
    case ZYDIS_MNEMONIC_JNZ:
    case ZYDIS_MNEMONIC_JS:
    case ZYDIS_MNEMONIC_JZ:
        if (form_count != 1 || form[0]->type != ZYDIS_OPERAND_TYPE_IMMEDIATE)
        {
            return ZYDIS_SFI_UNSUPPORTED;
        }
        sem->op = SFI_OP_JCC;
        sem->branch = SFI_BRANCH_JCC;
        /* The decoder already sign-extends the relative displacement to 64 bits. */
        sem->imm_mask = (ZyanU64)form[0]->imm.value.s;
        return sfi_scan_reserved_writes(operands, insn->operand_count);

    case ZYDIS_MNEMONIC_JMP:
    {
        if (form_count != 1)
        {
            return ZYDIS_SFI_UNSUPPORTED;
        }
        const ZydisDecodedOperand* target = form[0];
        if (target->type == ZYDIS_OPERAND_TYPE_IMMEDIATE)
        {
            sem->op = SFI_OP_JMP_DIRECT;
            sem->branch = SFI_BRANCH_DIRECT_JMP;
            sem->imm_mask = (ZyanU64)target->imm.value.s;
            return sfi_scan_reserved_writes(operands, insn->operand_count);
        }
        if (target->type == ZYDIS_OPERAND_TYPE_REGISTER)
        {
            SfiSlice reg;
            if (!sfi_reg_slice(target->reg.value, &reg) || reg.width != 64)
            {
                return ZYDIS_SFI_UNSUPPORTED;
            }
            sem->op = SFI_OP_JMP_INDIRECT;
            sem->branch = SFI_BRANCH_INDIRECT_JMP;
            sem->jmp_reg = reg;
            return sfi_scan_reserved_writes(operands, insn->operand_count);
        }
        /* Memory-indirect JMP, pointer operands and anything else are unsupported. */
        return ZYDIS_SFI_UNSUPPORTED;
    }

    case ZYDIS_MNEMONIC_MOV:
    {
        if (form_count != 2)
        {
            return ZYDIS_SFI_UNSUPPORTED;
        }
        const ZydisDecodedOperand* dst = form[0];
        const ZydisDecodedOperand* src = form[1];

        if (dst->type == ZYDIS_OPERAND_TYPE_REGISTER &&
            src->type == ZYDIS_OPERAND_TYPE_REGISTER)
        {
            SfiSlice dst_slice, src_slice;
            if (!sfi_reg_slice(dst->reg.value, &dst_slice) ||
                !sfi_reg_slice(src->reg.value, &src_slice))
            {
                return ZYDIS_SFI_UNSUPPORTED;
            }
            if (dst->size != src->size)
            {
                return ZYDIS_SFI_UNSUPPORTED;
            }
            sem->op = SFI_OP_MOV_REG_REG;
            sem->dst = dst_slice;
            sem->src = src_slice;
        }
        else if (dst->type == ZYDIS_OPERAND_TYPE_REGISTER &&
                 src->type == ZYDIS_OPERAND_TYPE_IMMEDIATE)
        {
            SfiSlice dst_slice;
            if (!sfi_reg_slice(dst->reg.value, &dst_slice))
            {
                return ZYDIS_SFI_UNSUPPORTED;
            }
            sem->op = SFI_OP_MOV_REG_IMM;
            sem->dst = dst_slice;
            sem->imm_mask = src->imm.value.u & sfi_width_mask(dst_slice.width);
        }
        else if (dst->type == ZYDIS_OPERAND_TYPE_MEMORY &&
                 src->type == ZYDIS_OPERAND_TYPE_REGISTER)
        {
            /* MOV [data window], GPR */
            SfiSlice src_slice;
            if (!sfi_reg_slice(src->reg.value, &src_slice))
            {
                return ZYDIS_SFI_UNSUPPORTED;
            }
            if (!sfi_parse_data_mem(&dst->mem, sem))
            {
                return ZYDIS_SFI_UNSUPPORTED;
            }
            if (dst->size != src->size || dst->size < 8 || dst->size > 64 ||
                (dst->size & (dst->size - 1)) != 0)
            {
                return ZYDIS_SFI_UNSUPPORTED;
            }
            sem->mem_width = (ZyanU8)(dst->size / 8);
            sem->mem_disp = (ZyanU64)dst->mem.disp.value;
            sem->op = SFI_OP_MOV_STORE;
            sem->src = src_slice;
        }
        else if (dst->type == ZYDIS_OPERAND_TYPE_REGISTER &&
                 src->type == ZYDIS_OPERAND_TYPE_MEMORY)
        {
            /* MOV GPR, [data window] */
            SfiSlice dst_slice;
            if (!sfi_reg_slice(dst->reg.value, &dst_slice))
            {
                return ZYDIS_SFI_UNSUPPORTED;
            }
            if (!sfi_parse_data_mem(&src->mem, sem))
            {
                return ZYDIS_SFI_UNSUPPORTED;
            }
            if (dst->size != src->size || src->size < 8 || src->size > 64 ||
                (src->size & (src->size - 1)) != 0)
            {
                return ZYDIS_SFI_UNSUPPORTED;
            }
            sem->mem_width = (ZyanU8)(src->size / 8);
            sem->mem_disp = (ZyanU64)src->mem.disp.value;
            sem->op = SFI_OP_MOV_LOAD;
            sem->dst = dst_slice;
        }
        else
        {
            /* Memory-to-memory and all other forms are unsupported. */
            return ZYDIS_SFI_UNSUPPORTED;
        }

        reserved = sfi_scan_reserved_writes(operands, insn->operand_count);
        return reserved;
    }

    case ZYDIS_MNEMONIC_MOVZX:
    {
        if (form_count != 2 || form[0]->type != ZYDIS_OPERAND_TYPE_REGISTER)
        {
            return ZYDIS_SFI_UNSUPPORTED;
        }
        const ZydisDecodedOperand* dst = form[0];
        const ZydisDecodedOperand* src = form[1];
        SfiSlice dst_slice;
        if (!sfi_reg_slice(dst->reg.value, &dst_slice))
        {
            return ZYDIS_SFI_UNSUPPORTED;
        }

        if (src->type == ZYDIS_OPERAND_TYPE_REGISTER)
        {
            SfiSlice src_slice;
            if (!sfi_reg_slice(src->reg.value, &src_slice))
            {
                return ZYDIS_SFI_UNSUPPORTED;
            }
            if ((src_slice.width != 8 && src_slice.width != 16) ||
                dst_slice.width <= src_slice.width)
            {
                return ZYDIS_SFI_UNSUPPORTED;
            }
            sem->op = SFI_OP_MOVZX_REG;
            sem->dst = dst_slice;
            sem->src = src_slice;
        }
        else if (src->type == ZYDIS_OPERAND_TYPE_MEMORY)
        {
            if (!sfi_parse_data_mem(&src->mem, sem))
            {
                return ZYDIS_SFI_UNSUPPORTED;
            }
            if (src->size != 8 && src->size != 16)
            {
                return ZYDIS_SFI_UNSUPPORTED;
            }
            if (dst->size <= src->size)
            {
                return ZYDIS_SFI_UNSUPPORTED;
            }
            sem->mem_width = (ZyanU8)(src->size / 8);
            sem->mem_disp = (ZyanU64)src->mem.disp.value;
            sem->op = SFI_OP_MOVZX_MEM;
            sem->dst = dst_slice;
        }
        else
        {
            return ZYDIS_SFI_UNSUPPORTED;
        }

        return sfi_scan_reserved_writes(operands, insn->operand_count);
    }

    case ZYDIS_MNEMONIC_AND:
    {
        /* AND is only accepted in the GPR-destination / immediate form. */
        if (form_count != 2 || form[0]->type != ZYDIS_OPERAND_TYPE_REGISTER ||
            form[1]->type != ZYDIS_OPERAND_TYPE_IMMEDIATE)
        {
            return ZYDIS_SFI_UNSUPPORTED;
        }
        SfiSlice dst_slice;
        if (!sfi_reg_slice(form[0]->reg.value, &dst_slice))
        {
            return ZYDIS_SFI_UNSUPPORTED;
        }
        sem->op = SFI_OP_AND_IMM;
        sem->dst = dst_slice;
        sem->imm_mask = form[1]->imm.value.u & sfi_width_mask(dst_slice.width);
        return sfi_scan_reserved_writes(operands, insn->operand_count);
    }

    case ZYDIS_MNEMONIC_XOR:
    {
        if (form_count != 2 || form[0]->type != ZYDIS_OPERAND_TYPE_REGISTER ||
            form[1]->type != ZYDIS_OPERAND_TYPE_REGISTER)
        {
            return ZYDIS_SFI_UNSUPPORTED;
        }
        SfiSlice dst_slice, src_slice;
        if (!sfi_reg_slice(form[0]->reg.value, &dst_slice) ||
            !sfi_reg_slice(form[1]->reg.value, &src_slice) ||
            form[0]->size != form[1]->size)
        {
            return ZYDIS_SFI_UNSUPPORTED;
        }
        sem->op = SFI_OP_XOR_REG_REG;
        sem->dst = dst_slice;
        sem->src = src_slice;
        return sfi_scan_reserved_writes(operands, insn->operand_count);
    }

    case ZYDIS_MNEMONIC_ADD:
    case ZYDIS_MNEMONIC_SUB:
    {
        const SfiOpKind reg_op = (insn->mnemonic == ZYDIS_MNEMONIC_ADD)
            ? SFI_OP_ADD_REG : SFI_OP_SUB_REG;
        const SfiOpKind imm_op = (insn->mnemonic == ZYDIS_MNEMONIC_ADD)
            ? SFI_OP_ADD_IMM : SFI_OP_SUB_IMM;

        if (form_count != 2 || form[0]->type != ZYDIS_OPERAND_TYPE_REGISTER)
        {
            return ZYDIS_SFI_UNSUPPORTED;
        }
        SfiSlice dst_slice;
        if (!sfi_reg_slice(form[0]->reg.value, &dst_slice))
        {
            return ZYDIS_SFI_UNSUPPORTED;
        }
        if (form[1]->type == ZYDIS_OPERAND_TYPE_REGISTER)
        {
            SfiSlice src_slice;
            if (!sfi_reg_slice(form[1]->reg.value, &src_slice) ||
                form[0]->size != form[1]->size)
            {
                return ZYDIS_SFI_UNSUPPORTED;
            }
            sem->op = reg_op;
            sem->dst = dst_slice;
            sem->src = src_slice;
        }
        else if (form[1]->type == ZYDIS_OPERAND_TYPE_IMMEDIATE)
        {
            sem->op = imm_op;
            sem->dst = dst_slice;
            sem->imm_mask = form[1]->imm.value.u & sfi_width_mask(dst_slice.width);
        }
        else
        {
            return ZYDIS_SFI_UNSUPPORTED;
        }
        return sfi_scan_reserved_writes(operands, insn->operand_count);
    }

    case ZYDIS_MNEMONIC_LEA:
    {
        if (form_count != 2 || form[0]->type != ZYDIS_OPERAND_TYPE_REGISTER ||
            form[1]->type != ZYDIS_OPERAND_TYPE_MEMORY)
        {
            return ZYDIS_SFI_UNSUPPORTED;
        }
        SfiSlice dst_slice;
        if (!sfi_reg_slice(form[0]->reg.value, &dst_slice) || dst_slice.width != 64)
        {
            /* The contract only accepts a 64-bit GPR destination. */
            return ZYDIS_SFI_UNSUPPORTED;
        }
        const ZydisDecodedOperandMem* mem = &form[1]->mem;
        /* LEA never accesses memory; Zydis marks the address operand as AGEN. */
        if (mem->type != ZYDIS_MEMOP_TYPE_AGEN)
        {
            return ZYDIS_SFI_UNSUPPORTED;
        }

        sem->dst = dst_slice;
        if (mem->base == ZYDIS_REGISTER_R14 && mem->index != ZYDIS_REGISTER_NONE &&
            mem->scale == 1 && mem->disp.value == 0)
        {
            SfiSlice index_slice;
            if (sfi_reg_slice(mem->index, &index_slice) && index_slice.width == 64 &&
                index_slice.arch < SFI_TRACKED_COUNT)
            {
                sem->op = SFI_OP_LEA_CODE;
                sem->lea_index_arch = index_slice.arch;
            }
            else
            {
                sem->op = SFI_OP_LEA_OTHER;
            }
        }
        else
        {
            sem->op = SFI_OP_LEA_OTHER;
        }
        return sfi_scan_reserved_writes(operands, insn->operand_count);
    }

    case ZYDIS_MNEMONIC_CMP:
    case ZYDIS_MNEMONIC_TEST:
    {
        if (form_count != 2 || form[0]->type != ZYDIS_OPERAND_TYPE_REGISTER)
        {
            return ZYDIS_SFI_UNSUPPORTED;
        }
        SfiSlice dst_slice;
        if (!sfi_reg_slice(form[0]->reg.value, &dst_slice))
        {
            return ZYDIS_SFI_UNSUPPORTED;
        }
        SfiOpKind reg_op = (insn->mnemonic == ZYDIS_MNEMONIC_CMP)
            ? SFI_OP_CMP_REG : SFI_OP_TEST_REG;
        SfiOpKind imm_op = (insn->mnemonic == ZYDIS_MNEMONIC_CMP)
            ? SFI_OP_CMP_IMM : SFI_OP_TEST_IMM;

        if (form[1]->type == ZYDIS_OPERAND_TYPE_REGISTER)
        {
            SfiSlice src_slice;
            if (!sfi_reg_slice(form[1]->reg.value, &src_slice) ||
                form[0]->size != form[1]->size)
            {
                return ZYDIS_SFI_UNSUPPORTED;
            }
            sem->op = reg_op;
            sem->dst = dst_slice;
            sem->src = src_slice;
        }
        else if (form[1]->type == ZYDIS_OPERAND_TYPE_IMMEDIATE)
        {
            sem->op = imm_op;
            sem->dst = dst_slice;
            sem->imm_mask = form[1]->imm.value.u & sfi_width_mask(dst_slice.width);
        }
        else
        {
            /* CMP/TEST with an explicit memory operand are not allowed. */
            return ZYDIS_SFI_UNSUPPORTED;
        }
        return sfi_scan_reserved_writes(operands, insn->operand_count);
    }

    default:
        /* RET, CALL, LOOP, JRCXZ/JCXZ, JMPABS, all vector/extension mnemonics... */
        return ZYDIS_SFI_UNSUPPORTED;
    }
}

/* ============================================================================================== */
/* Graph storage                                                                                  */
/* ============================================================================================== */

static SfiInsn* sfi_graph_push(SfiGraph* graph, ZyanUSize offset, ZyanU8 length)
{
    if (graph->count == graph->cap)
    {
        ZyanUSize new_cap = graph->cap == 0 ? 64 : graph->cap * 2;
        if (new_cap < graph->cap)
        {
            return ZYAN_NULL;
        }
        SfiInsn* grown = (SfiInsn*)realloc(graph->insns, new_cap * sizeof(SfiInsn));
        if (grown == ZYAN_NULL)
        {
            return ZYAN_NULL;
        }
        graph->insns = grown;
        graph->cap = new_cap;
    }
    SfiInsn* rec = &graph->insns[graph->count++];
    memset(rec, 0, sizeof(*rec));
    rec->offset = offset;
    rec->length = length;
    rec->pre_reason = ZYDIS_SFI_SAFE;
    return rec;
}

void SfiGraph_Destroy(SfiGraph* graph)
{
    if (graph == ZYAN_NULL)
    {
        return;
    }
    free(graph->insns);
    free(graph->start_index);
    graph->insns = ZYAN_NULL;
    graph->start_index = ZYAN_NULL;
    graph->count = 0;
    graph->cap = 0;
}

/* ============================================================================================== */
/* Preflight graph finalization: targets, edges, bundle/fallthrough boundaries                    */
/* ============================================================================================== */

static ZyanBool sfi_signed_add_in_range(ZyanI64 base, ZyanI64 displacement,
    ZyanUSize length, ZyanUSize* target)
{
    /* The values involved are tiny, but do the arithmetic checked anyway. */
    if (displacement > (ZyanI64)length + 16 || displacement < -(ZyanI64)length - 16)
    {
        return ZYAN_FALSE;
    }
    ZyanI64 result = base + displacement;
    if (result < 0 || (ZyanU64)result >= (ZyanU64)length)
    {
        return ZYAN_FALSE;
    }
    *target = (ZyanUSize)result;
    return ZYAN_TRUE;
}

/*
 * Builds the offset -> instruction index map, validates every direct target and the
 * fallthrough rule, and fills the successor lists. Returns `ZYAN_FALSE` on allocation
 * failure. Any boundary problem is recorded on the offending instruction.
 */
static ZyanBool sfi_graph_finalize(SfiGraph* graph)
{
    graph->start_index = (ZyanUSize*)malloc((size_t)graph->length * sizeof(ZyanUSize));
    if (graph->start_index == ZYAN_NULL)
    {
        return ZYAN_FALSE;
    }
    memset(graph->start_index, 0xFF, (size_t)graph->length * sizeof(ZyanUSize));

    for (ZyanUSize i = 0; i < graph->count; ++i)
    {
        SfiInsn* ins = &graph->insns[i];
        if (ins->offset >= graph->length ||
            graph->start_index[ins->offset] != (ZyanUSize)-1)
        {
            /* Decode loop guarantees unique in-range starts; this is defensive. */
            ins->pre_reason = ZYDIS_SFI_BOUNDARY;
            continue;
        }
        graph->start_index[ins->offset] = i;
    }

    /* Every 32-byte bundle start must be a real instruction start. */
    for (ZyanUSize root = 0; root < graph->length; root += SFI_BUNDLE_SIZE)
    {
        if (graph->start_index[root] == (ZyanUSize)-1)
        {
            /*
             * With contiguous tiling and the crossing check above this cannot happen;
             * if it does, the instruction spanning the root crossed a bundle and is
             * already flagged BOUNDARY. Mark the spanning instruction defensively.
             */
            for (ZyanUSize i = 0; i < graph->count; ++i)
            {
                if (graph->insns[i].offset <= root &&
                    graph->insns[i].offset + graph->insns[i].length > root)
                {
                    graph->insns[i].pre_reason = ZYDIS_SFI_BOUNDARY;
                    break;
                }
            }
        }
    }

    for (ZyanUSize i = 0; i < graph->count; ++i)
    {
        SfiInsn* ins = &graph->insns[i];
        SfiSem* sem = &ins->sem;

        /* Direct branch target validation (signed relative arithmetic). */
        if (sem->branch == SFI_BRANCH_JCC || sem->branch == SFI_BRANCH_DIRECT_JMP)
        {
            ZyanI64 rel = (ZyanI64)sem->imm_mask;
            ZyanUSize target = 0;
            ZyanI64 base = (ZyanI64)ins->offset + (ZyanI64)ins->length;
            if (!sfi_signed_add_in_range(base, rel, graph->length, &target) ||
                graph->start_index[target] == (ZyanUSize)-1)
            {
                ins->pre_reason = ZYDIS_SFI_BOUNDARY;
            }
            else
            {
                sem->target_offset = target;
            }
        }

        /* Fallthrough beyond the last byte. */
        ZyanBool has_fallthrough =
            (sem->branch == SFI_BRANCH_NONE || sem->branch == SFI_BRANCH_JCC);
        if (has_fallthrough && ins->offset + ins->length >= graph->length)
        {
            ins->pre_reason = ZYDIS_SFI_BOUNDARY;
        }
    }

    /* Build successor lists for graphs that passed all preflight checks. */
    for (ZyanUSize i = 0; i < graph->count; ++i)
    {
        SfiInsn* ins = &graph->insns[i];
        SfiSem* sem = &ins->sem;
        ins->succ_count = 0;

        if (sem->branch == SFI_BRANCH_DIRECT_JMP)
        {
            if (ins->pre_reason == ZYDIS_SFI_SAFE)
            {
                ins->succ[ins->succ_count++] = graph->start_index[sem->target_offset];
            }
        }
        else if (sem->branch == SFI_BRANCH_JCC)
        {
            if (ins->pre_reason == ZYDIS_SFI_SAFE)
            {
                ins->succ[ins->succ_count++] = graph->start_index[sem->target_offset];
                if (i + 1 < graph->count)
                {
                    ins->succ[ins->succ_count++] = i + 1;
                }
                else
                {
                    ins->pre_reason = ZYDIS_SFI_BOUNDARY;
                }
            }
        }
        else if (sem->branch == SFI_BRANCH_NONE)
        {
            if (i + 1 < graph->count)
            {
                ins->succ[ins->succ_count++] = i + 1;
            }
            else
            {
                ins->pre_reason = ZYDIS_SFI_BOUNDARY;
            }
        }
        /* Indirect JMP has no ordinary successors. */
    }

    return ZYAN_TRUE;
}

/* ============================================================================================== */
/* Public API                                                                                     */
/* ============================================================================================== */

void ZydisSfiFree(ZydisSfiReport* report)
{
    free(report);
}

ZyanStatus ZydisSfiValidate(const ZyanU8* code, ZyanUSize length,
    ZyanU64 data_size, ZydisSfiReport** report)
{
    if (report == ZYAN_NULL)
    {
        return ZYAN_STATUS_INVALID_ARGUMENT;
    }
    *report = ZYAN_NULL;

    if (code == ZYAN_NULL)
    {
        return ZYAN_STATUS_INVALID_ARGUMENT;
    }
    if (!sfi_power_of_two_range((ZyanU64)length, 32, 65536) ||
        !sfi_power_of_two_range(data_size, 32, 1073741824ULL))
    {
        return ZYAN_STATUS_INVALID_ARGUMENT;
    }

    SfiGraph graph;
    memset(&graph, 0, sizeof(graph));
    graph.length = length;
    graph.data_size = data_size;

    ZydisDecoder decoder;
    if (!ZYAN_SUCCESS(ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64,
            ZYDIS_STACK_WIDTH_64)))
    {
        SfiGraph_Destroy(&graph);
        return ZYAN_STATUS_NOT_ENOUGH_MEMORY;
    }

    /*
     * Phase 1: linear decode from offset 0 over the whole window. Every decoded
     * instruction is classified against the allowed forms using its real operands.
     * A decode failure stops the phase and yields DECODE at the failing offset.
     */
    ZyanUSize offset = 0;
    while (offset < length)
    {
        ZydisDecodedInstruction decoded;
        ZydisDecodedOperand operands[ZYDIS_MAX_OPERAND_COUNT];

        ZyanStatus status = ZydisDecoderDecodeFull(&decoder, code + offset,
            length - offset, &decoded, operands);
        if (!ZYAN_SUCCESS(status))
        {
            graph.decode_failed = ZYAN_TRUE;
            graph.decode_error_offset = offset;
            break;
        }

        SfiInsn* rec = sfi_graph_push(&graph, offset, decoded.length);
        if (rec == ZYAN_NULL)
        {
            SfiGraph_Destroy(&graph);
            return ZYAN_STATUS_NOT_ENOUGH_MEMORY;
        }
        rec->mnemonic = decoded.mnemonic;

        ZydisSfiReason reason = ZYDIS_SFI_SAFE;
        /* No instruction may cross a 32-byte bundle boundary. */
        if (((offset & (SFI_BUNDLE_SIZE - 1)) + (ZyanUSize)decoded.length) >
            SFI_BUNDLE_SIZE)
        {
            reason = ZYDIS_SFI_BOUNDARY;
        }

        ZydisSfiReason classified = sfi_classify(&decoded, operands, &rec->sem);
        /* At one offset the priority is DECODE > BOUNDARY > UNSUPPORTED > RESERVED_WRITE. */
        if (reason == ZYDIS_SFI_SAFE)
        {
            reason = classified;
        }
        rec->pre_reason = reason;

        offset += (ZyanUSize)decoded.length;
    }

    /* Allocate the owned report up front-ish; any failure leaves *report null. */
    ZydisSfiReport* result = (ZydisSfiReport*)calloc(1, sizeof(ZydisSfiReport));
    if (result == ZYAN_NULL)
    {
        SfiGraph_Destroy(&graph);
        return ZYAN_STATUS_NOT_ENOUGH_MEMORY;
    }

    if (graph.decode_failed)
    {
        result->safe = ZYAN_FALSE;
        result->offset = graph.decode_error_offset;
        result->reason = ZYDIS_SFI_DECODE;
        result->instruction_count = graph.count;
        *report = result;
        SfiGraph_Destroy(&graph);
        return ZYAN_STATUS_SUCCESS;
    }

    /* Phase 2: graph/finalize checks (targets, bundles, fallthrough, edges). */
    if (!sfi_graph_finalize(&graph))
    {
        free(result);
        SfiGraph_Destroy(&graph);
        return ZYAN_STATUS_NOT_ENOUGH_MEMORY;
    }

    /* Earliest preflight problem in offset order (records are stored in address order). */
    for (ZyanUSize i = 0; i < graph.count; ++i)
    {
        ZydisSfiReason reason = graph.insns[i].pre_reason;
        if (reason != ZYDIS_SFI_SAFE)
        {
            result->safe = ZYAN_FALSE;
            result->offset = graph.insns[i].offset;
            result->reason = reason;
            result->instruction_count = graph.count;
            *report = result;
            SfiGraph_Destroy(&graph);
            return ZYAN_STATUS_SUCCESS;
        }
    }

    /* Phase 3: fixed-point abstract interpretation and safety scan. */
    SfiFlowViolation violation;
    ZyanStatus flow_status = SfiFlow_Run(&graph, &violation);
    if (!ZYAN_SUCCESS(flow_status))
    {
        free(result);
        SfiGraph_Destroy(&graph);
        return flow_status;
    }

    result->instruction_count = graph.count;
    if (violation.found)
    {
        result->safe = ZYAN_FALSE;
        result->offset = violation.offset;
        result->reason = violation.reason;
    }
    else
    {
        result->safe = ZYAN_TRUE;
        result->offset = 0;
        result->reason = ZYDIS_SFI_SAFE;
    }

    *report = result;
    SfiGraph_Destroy(&graph);
    return ZYAN_STATUS_SUCCESS;
}
