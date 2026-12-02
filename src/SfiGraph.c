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
 * Structural SFI preflight: linear decoding of every byte, bundle boundary checks, direct
 * branch target resolution, prefix and operand-form filtering and reserved-register write
 * detection. All findings are structural; data-window and indirect-target proofs live in
 * @ref SfiFlow.c.
 */

#include <Zycore/LibC.h>
#include <Zydis/Internal/Sfi.h>
#include <Zydis/Mnemonic.h>

/* ============================================================================================== */
/* Internal types                                                                                 */
/* ============================================================================================== */

/**
 * Structural finding for one instruction. Only the strongest finding per instruction is kept;
 * the numeric values follow the contract priority (lower wins on an offset tie).
 */
typedef enum ZydisSfiStructural_
{
    ZYDIS_SFI_STRUCT_NONE = 0,
    ZYDIS_SFI_STRUCT_BOUNDARY,
    ZYDIS_SFI_STRUCT_UNSUPPORTED,
    ZYDIS_SFI_STRUCT_RESERVED
} ZydisSfiStructural;

/* ============================================================================================== */
/* Helpers                                                                                        */
/* ============================================================================================== */

static ZyanBool ZydisSfiIsConditionalJump(ZydisMnemonic mnemonic)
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
    case ZYDIS_MNEMONIC_JNO:
    case ZYDIS_MNEMONIC_JNP:
    case ZYDIS_MNEMONIC_JNS:
    case ZYDIS_MNEMONIC_JNZ:
    case ZYDIS_MNEMONIC_JO:
    case ZYDIS_MNEMONIC_JP:
    case ZYDIS_MNEMONIC_JS:
    case ZYDIS_MNEMONIC_JZ:
        return ZYAN_TRUE;
    default:
        return ZYAN_FALSE;
    }
}

static ZyanBool ZydisSfiMnemonicAllowed(ZydisMnemonic mnemonic)
{
    switch (mnemonic)
    {
    case ZYDIS_MNEMONIC_MOV:
    case ZYDIS_MNEMONIC_MOVZX:
    case ZYDIS_MNEMONIC_AND:
    case ZYDIS_MNEMONIC_XOR:
    case ZYDIS_MNEMONIC_ADD:
    case ZYDIS_MNEMONIC_SUB:
    case ZYDIS_MNEMONIC_LEA:
    case ZYDIS_MNEMONIC_CMP:
    case ZYDIS_MNEMONIC_TEST:
    case ZYDIS_MNEMONIC_NOP:
    case ZYDIS_MNEMONIC_JMP:
        return ZYAN_TRUE;
    default:
        return ZydisSfiIsConditionalJump(mnemonic);
    }
}

/**
 * Rejects every prefix the SFI model does not allow. Ordinary operand-size (0x66) and REX
 * prefixes remain allowed.
 */
static ZyanBool ZydisSfiHasForbiddenPrefix(const ZydisDecodedInstruction* insn)
{
    if (insn->encoding != ZYDIS_INSTRUCTION_ENCODING_LEGACY)
    {
        // VEX/EVEX/XOP/REX2 vector or extended-GPR forms.
        return ZYAN_TRUE;
    }

    static const ZyanU64 forbidden_attributes =
        ZYDIS_ATTRIB_HAS_LOCK |
        ZYDIS_ATTRIB_HAS_REP |
        ZYDIS_ATTRIB_HAS_REPNE |
        ZYDIS_ATTRIB_HAS_BND |
        ZYDIS_ATTRIB_HAS_SEGMENT |
        ZYDIS_ATTRIB_HAS_ADDRESSSIZE |
        ZYDIS_ATTRIB_HAS_REX2;
    if (insn->attributes & forbidden_attributes)
    {
        return ZYAN_TRUE;
    }

    // Some prefixes (e.g. an ignored segment override on NOP) are not reflected in the attribute
    // bits, so inspect the raw legacy prefix bytes as well.
    for (ZyanU8 i = 0; i < insn->raw.prefix_count; ++i)
    {
        const ZyanU8 value = insn->raw.prefixes[i].value;
        switch (value)
        {
        case 0xF0: // LOCK
        case 0xF2: // REPNE/BND
        case 0xF3: // REP/REPE
        case 0x2E: // CS
        case 0x36: // SS
        case 0x3E: // DS/notrack
        case 0x26: // ES
        case 0x64: // FS
        case 0x65: // GS
        case 0x67: // address-size override
            return ZYAN_TRUE;
        default:
            break;
        }
    }

    return ZYAN_FALSE;
}

/**
 * Scans every operand, including hidden ones, for a write to an R14/R15 alias.
 */
static ZyanBool ZydisSfiWritesReserved(const ZydisDecodedInstruction* insn,
    const ZydisDecodedOperand* ops)
{
    for (ZyanU8 i = 0; i < insn->operand_count; ++i)
    {
        if (ops[i].type != ZYDIS_OPERAND_TYPE_REGISTER)
        {
            continue;
        }
        if ((ops[i].actions & ZYDIS_OPERAND_ACTION_MASK_WRITE) &&
            ZydisSfiIsReserved(ops[i].reg.value))
        {
            return ZYAN_TRUE;
        }
    }
    return ZYAN_FALSE;
}

static const ZydisDecodedOperand* ZydisSfiExplicitOperand(
    const ZydisDecodedInstruction* insn, const ZydisDecodedOperand* ops, ZyanU8 index)
{
    ZyanU8 seen = 0;
    for (ZyanU8 i = 0; i < insn->operand_count; ++i)
    {
        if (ops[i].visibility != ZYDIS_OPERAND_VISIBILITY_EXPLICIT)
        {
            continue;
        }
        if (seen == index)
        {
            return &ops[i];
        }
        ++seen;
    }
    return ZYAN_NULL;
}

static ZyanBool ZydisSfiIsExplicitGpr(const ZydisDecodedOperand* op)
{
    return op && (op->type == ZYDIS_OPERAND_TYPE_REGISTER) &&
           ZydisSfiIsOrdinaryGpr(op->reg.value);
}

/**
 * Checks the structural shape of an explicit memory operand. The r15-base, scale-1,
 * non-negative displacement and 64-bit addressing rules are part of the supported form; the
 * numeric data-window proof itself happens during flow analysis.
 */
static ZyanBool ZydisSfiMemoryShapeOk(const ZydisDecodedInstruction* insn,
    const ZydisDecodedOperand* op)
{
    if (!op || (op->type != ZYDIS_OPERAND_TYPE_MEMORY))
    {
        return ZYAN_FALSE;
    }
    if (op->mem.type != ZYDIS_MEMOP_TYPE_MEM)
    {
        return ZYAN_FALSE;
    }
    if (insn->address_width != 64)
    {
        return ZYAN_FALSE;
    }
    if (op->mem.base != ZYDIS_REGISTER_R15)
    {
        return ZYAN_FALSE;
    }
    // Zydis reports scale 0 when no index register is encoded; an explicit index requires
    // scale 1.
    if ((op->mem.index != ZYDIS_REGISTER_NONE) && (op->mem.scale != 1))
    {
        return ZYAN_FALSE;
    }
    if (op->mem.disp.value < 0)
    {
        return ZYAN_FALSE;
    }
    if (op->mem.index != ZYDIS_REGISTER_NONE)
    {
        if (!ZydisSfiIsOrdinaryGpr(op->mem.index) ||
            (ZydisRegisterGetClass(op->mem.index) != ZYDIS_REGCLASS_GPR64))
        {
            return ZYAN_FALSE;
        }
    }
    switch (op->size)
    {
    case 8:
    case 16:
    case 32:
    case 64:
        return ZYAN_TRUE;
    default:
        return ZYAN_FALSE;
    }
}

/**
 * Validates the operand forms of an already prefix- and mnemonic-checked instruction.
 */
static ZyanBool ZydisSfiFormOk(const ZydisDecodedInstruction* insn,
    const ZydisDecodedOperand* ops)
{
    const ZydisMnemonic mnemonic = insn->mnemonic;

    if (mnemonic == ZYDIS_MNEMONIC_NOP)
    {
        // Conventional multi-byte NOPs carry an address-generation memory operand that performs
        // no real access; that is an allowed form.
        return ZYAN_TRUE;
    }

    if (ZydisSfiIsConditionalJump(mnemonic))
    {
        const ZydisDecodedOperand* target = ZydisSfiExplicitOperand(insn, ops, 0);
        return target && (target->type == ZYDIS_OPERAND_TYPE_IMMEDIATE) &&
               target->imm.is_relative &&
               (insn->meta.branch_type != ZYDIS_BRANCH_TYPE_FAR);
    }

    if (mnemonic == ZYDIS_MNEMONIC_JMP)
    {
        const ZydisDecodedOperand* target = ZydisSfiExplicitOperand(insn, ops, 0);
        if (!target)
        {
            return ZYAN_FALSE;
        }
        if (target->type == ZYDIS_OPERAND_TYPE_IMMEDIATE)
        {
            return target->imm.is_relative &&
                   (insn->meta.branch_type != ZYDIS_BRANCH_TYPE_FAR);
        }
        if (target->type == ZYDIS_OPERAND_TYPE_REGISTER)
        {
            return ZydisSfiIsExplicitGpr(target) &&
                   (ZydisRegisterGetClass(target->reg.value) == ZYDIS_REGCLASS_GPR64);
        }
        // Memory-indirect and far jumps are unsupported.
        return ZYAN_FALSE;
    }

    const ZydisDecodedOperand* dst;
    const ZydisDecodedOperand* src;
    ZydisSfiLogicalPair(insn, ops, &dst, &src);
    if (!dst || !src)
    {
        return ZYAN_FALSE;
    }

    switch (mnemonic)
    {
    case ZYDIS_MNEMONIC_MOV:
        if (dst->type == ZYDIS_OPERAND_TYPE_REGISTER)
        {
            if (!ZydisSfiIsOrdinaryGpr(dst->reg.value))
            {
                return ZYAN_FALSE; // segment/control/debug registers and vectors
            }
            if (src->type == ZYDIS_OPERAND_TYPE_REGISTER)
            {
                return ZydisSfiIsOrdinaryGpr(src->reg.value);
            }
            if (src->type == ZYDIS_OPERAND_TYPE_IMMEDIATE)
            {
                return ZYAN_TRUE;
            }
            if (src->type == ZYDIS_OPERAND_TYPE_MEMORY)
            {
                return ZydisSfiMemoryShapeOk(insn, src);
            }
            return ZYAN_FALSE;
        }
        if (dst->type == ZYDIS_OPERAND_TYPE_MEMORY)
        {
            if (!ZydisSfiMemoryShapeOk(insn, dst))
            {
                return ZYAN_FALSE;
            }
            // Memory-to-memory is unsupported; the store value must be an ordinary GPR.
            return ZydisSfiIsExplicitGpr(src);
        }
        return ZYAN_FALSE;

    case ZYDIS_MNEMONIC_MOVZX:
        if (!ZydisSfiIsExplicitGpr(dst) || (dst->size <= src->size))
        {
            return ZYAN_FALSE;
        }
        if (src->type == ZYDIS_OPERAND_TYPE_REGISTER)
        {
            return ZydisSfiIsOrdinaryGpr(src->reg.value) &&
                   ((src->size == 8) || (src->size == 16));
        }
        if (src->type == ZYDIS_OPERAND_TYPE_MEMORY)
        {
            return ZydisSfiMemoryShapeOk(insn, src) &&
                   ((src->size == 8) || (src->size == 16));
        }
        return ZYAN_FALSE;

    case ZYDIS_MNEMONIC_AND:
        return ZydisSfiIsExplicitGpr(dst) &&
               (src->type == ZYDIS_OPERAND_TYPE_IMMEDIATE);

    case ZYDIS_MNEMONIC_XOR:
        return ZydisSfiIsExplicitGpr(dst) && ZydisSfiIsExplicitGpr(src) &&
               (dst->size == src->size);

    case ZYDIS_MNEMONIC_ADD:
    case ZYDIS_MNEMONIC_SUB:
        if (!ZydisSfiIsExplicitGpr(dst))
        {
            return ZYAN_FALSE;
        }
        if (src->type == ZYDIS_OPERAND_TYPE_IMMEDIATE)
        {
            return ZYAN_TRUE;
        }
        return ZydisSfiIsExplicitGpr(src) && (dst->size == src->size);

    case ZYDIS_MNEMONIC_LEA:
        return ZydisSfiIsExplicitGpr(dst) &&
               (ZydisRegisterGetClass(dst->reg.value) == ZYDIS_REGCLASS_GPR64) &&
               (src->type == ZYDIS_OPERAND_TYPE_MEMORY) &&
               (insn->address_width == 64);

    case ZYDIS_MNEMONIC_CMP:
    case ZYDIS_MNEMONIC_TEST:
        if (!ZydisSfiIsExplicitGpr(dst))
        {
            return ZYAN_FALSE;
        }
        if (src->type == ZYDIS_OPERAND_TYPE_IMMEDIATE)
        {
            return ZYAN_TRUE;
        }
        return ZydisSfiIsExplicitGpr(src) && (dst->size == src->size);

    default:
        return ZYAN_FALSE;
    }
}

/* ============================================================================================== */
/* Graph construction                                                                             */
/* ============================================================================================== */

void ZydisSfiProgramDestroy(ZydisSfiProgram* program)
{
    if (!program)
    {
        return;
    }
    if (program->nodes)
    {
        ZYAN_FREE(program->nodes);
        program->nodes = ZYAN_NULL;
    }
    program->node_count = 0;
    program->node_capacity = 0;
}

static ZyanStatus ZydisSfiAppendNode(ZydisSfiProgram* program, const ZydisSfiNode* node)
{
    if (program->node_count == program->node_capacity)
    {
        const ZyanUSize new_capacity = program->node_capacity ?
            program->node_capacity * 2u : 64u;
        ZydisSfiNode* const grown = (ZydisSfiNode*)ZYAN_REALLOC(program->nodes,
            new_capacity * sizeof(ZydisSfiNode));
        if (!grown)
        {
            return ZYAN_STATUS_NOT_ENOUGH_MEMORY;
        }
        program->nodes = grown;
        program->node_capacity = new_capacity;
    }
    program->nodes[program->node_count++] = *node;
    return ZYAN_STATUS_SUCCESS;
}

/**
 * Resolves a relative branch target and validates it against the instruction-start map.
 */
static ZyanBool ZydisSfiResolveRelative(const ZydisSfiNode* node,
    const ZydisDecodedOperand* target, const ZyanU8* starts, ZyanUSize length,
    ZyanUSize* resolved)
{
    const ZyanI64 absolute = (ZyanI64)node->offset + (ZyanI64)node->length +
        target->imm.value.s;
    if ((absolute < 0) || (absolute >= (ZyanI64)length))
    {
        return ZYAN_FALSE;
    }
    const ZyanUSize candidate = (ZyanUSize)absolute;
    if (!starts[candidate])
    {
        return ZYAN_FALSE;
    }
    *resolved = candidate;
    return ZYAN_TRUE;
}

ZyanStatus ZydisSfiGraphBuild(ZydisSfiProgram* program, const ZyanU8* code, ZyanUSize length,
    ZyanU64 data_size, ZydisSfiReport* report)
{
    ZyanStatus status;

    program->code = code;
    program->length = length;
    program->data_size = data_size;
    program->nodes = ZYAN_NULL;
    program->node_count = 0;
    program->node_capacity = 0;
    status = ZydisDecoderInit(&program->decoder, ZYDIS_MACHINE_MODE_LONG_64,
        ZYDIS_STACK_WIDTH_64);
    if (!ZYAN_SUCCESS(status))
    {
        return status;
    }

    ZyanU8* const starts = (ZyanU8*)ZYAN_CALLOC(length, sizeof(ZyanU8));
    if (!starts)
    {
        return ZYAN_STATUS_NOT_ENOUGH_MEMORY;
    }

    /* -------------------------------------------------------------------------------------- */
    /* Pass 1: linear decode of every byte plus prefix/form/reserved filtering.               */
    /* -------------------------------------------------------------------------------------- */

    // Best structural finding; lower priority values win on offset ties.
    ZyanUSize best_offset = length;
    ZydisSfiStructural best_reason = ZYDIS_SFI_STRUCT_NONE;
    ZyanUSize decode_failure_offset = length;

    ZyanUSize offset = 0;
    while (offset < length)
    {
        ZydisSfiNode node;
        ZYAN_MEMSET(&node, 0, sizeof(node));
        node.offset = offset;
        node.edge_kind = ZYDIS_SFI_EDGE_FALL;
        node.fall_target = ZYDIS_SFI_NO_EDGE;
        node.taken_target = ZYDIS_SFI_NO_EDGE;
        node.is_bundle_root = (ZyanU8)((offset % ZYDIS_SFI_BUNDLE_SIZE) == 0);

        status = ZydisDecoderDecodeFull(&program->decoder, code + offset, length - offset,
            &node.insn, node.ops);
        if (!ZYAN_SUCCESS(status))
        {
            decode_failure_offset = offset;
            break;
        }
        node.length = node.insn.length;
        starts[offset] = 1;

        ZydisSfiStructural finding = ZYDIS_SFI_STRUCT_NONE;
        const ZydisDecodedInstruction* const insn = &node.insn;
        const ZydisDecodedOperand* const ops = node.ops;

        // Bundle crossing is always a boundary error.
        if ((offset % ZYDIS_SFI_BUNDLE_SIZE) + node.length > ZYDIS_SFI_BUNDLE_SIZE)
        {
            finding = ZYDIS_SFI_STRUCT_BOUNDARY;
        }

        if (finding == ZYDIS_SFI_STRUCT_NONE)
        {
            if (!ZydisSfiMnemonicAllowed(insn->mnemonic) ||
                ZydisSfiHasForbiddenPrefix(insn) ||
                !ZydisSfiFormOk(insn, ops))
            {
                finding = ZYDIS_SFI_STRUCT_UNSUPPORTED;
            }
            else if (ZydisSfiWritesReserved(insn, ops))
            {
                finding = ZYDIS_SFI_STRUCT_RESERVED;
            }
        }

        if ((finding != ZYDIS_SFI_STRUCT_NONE) &&
            ((offset < best_offset) ||
             ((offset == best_offset) && (finding < best_reason))))
        {
            best_offset = offset;
            best_reason = finding;
        }

        status = ZydisSfiAppendNode(program, &node);
        if (!ZYAN_SUCCESS(status))
        {
            ZYAN_FREE(starts);
            return status;
        }

        offset += node.length;
    }

    report->instruction_count = program->node_count;

    /* -------------------------------------------------------------------------------------- */
    /* Pass 2: branch topology and target validation against the complete start map.          */
    /* -------------------------------------------------------------------------------------- */

    if (decode_failure_offset == length)
    {
        for (ZyanUSize i = 0; i < program->node_count; ++i)
        {
            ZydisSfiNode* const node = &program->nodes[i];
            const ZydisDecodedInstruction* const insn = &node->insn;
            const ZydisDecodedOperand* const ops = node->ops;
            ZydisSfiStructural finding = ZYDIS_SFI_STRUCT_NONE;

            if (ZydisSfiIsConditionalJump(insn->mnemonic))
            {
                const ZydisDecodedOperand* const target =
                    ZydisSfiExplicitOperand(insn, ops, 0);
                node->edge_kind = ZYDIS_SFI_EDGE_COND;
                node->fall_target = node->offset + node->length;
                if (!ZydisSfiResolveRelative(node, target, starts, length,
                        &node->taken_target))
                {
                    finding = ZYDIS_SFI_STRUCT_BOUNDARY;
                }
            }
            else if (insn->mnemonic == ZYDIS_MNEMONIC_JMP)
            {
                const ZydisDecodedOperand* const target =
                    ZydisSfiExplicitOperand(insn, ops, 0);
                if (target->type == ZYDIS_OPERAND_TYPE_IMMEDIATE)
                {
                    node->edge_kind = ZYDIS_SFI_EDGE_DIRECT_JMP;
                    if (!ZydisSfiResolveRelative(node, target, starts, length,
                            &node->taken_target))
                    {
                        finding = ZYDIS_SFI_STRUCT_BOUNDARY;
                    }
                }
                else
                {
                    // Indirect jump: no ordinary successors.
                    node->edge_kind = ZYDIS_SFI_EDGE_NONE;
                }
            }
            else
            {
                // Every ordinary instruction has a fallthrough successor; falling past the
                // last byte is rejected below.
                node->edge_kind = ZYDIS_SFI_EDGE_FALL;
                node->fall_target = node->offset + node->length;
            }

            // A fallthrough past the last byte is a boundary error.
            if (finding == ZYDIS_SFI_STRUCT_NONE &&
                (node->edge_kind == ZYDIS_SFI_EDGE_FALL ||
                 node->edge_kind == ZYDIS_SFI_EDGE_COND) &&
                (node->offset + node->length == length))
            {
                finding = ZYDIS_SFI_STRUCT_BOUNDARY;
            }

            if (finding != ZYDIS_SFI_STRUCT_NONE)
            {
                const ZyanUSize at = node->offset;
                if ((at < best_offset) ||
                    ((at == best_offset) && (finding < best_reason)))
                {
                    best_offset = at;
                    best_reason = finding;
                }
            }
        }
    }

    /* -------------------------------------------------------------------------------------- */
    /* Report selection. A decode failure wins over every structural finding at later bytes.  */
    /* -------------------------------------------------------------------------------------- */

    if (decode_failure_offset < best_offset)
    {
        report->safe = ZYAN_FALSE;
        report->reason = ZYDIS_SFI_DECODE;
        report->offset = decode_failure_offset;
    }
    else if (best_reason != ZYDIS_SFI_STRUCT_NONE)
    {
        report->safe = ZYAN_FALSE;
        report->offset = best_offset;
        switch (best_reason)
        {
        case ZYDIS_SFI_STRUCT_BOUNDARY:
            report->reason = ZYDIS_SFI_BOUNDARY;
            break;
        case ZYDIS_SFI_STRUCT_UNSUPPORTED:
            report->reason = ZYDIS_SFI_UNSUPPORTED;
            break;
        case ZYDIS_SFI_STRUCT_RESERVED:
            report->reason = ZYDIS_SFI_RESERVED_WRITE;
            break;
        default:
            report->reason = ZYDIS_SFI_UNSUPPORTED;
            break;
        }
    }

    ZYAN_FREE(starts);

    if (report->reason != ZYDIS_SFI_SAFE)
    {
        // Structural failures terminate the pipeline before flow analysis.
        return ZYAN_STATUS_SUCCESS;
    }

    return ZydisSfiFlowAnalyze(program, report);
}

/* ============================================================================================== */
/* Public API                                                                                     */
/* ============================================================================================== */

static ZyanBool ZydisSfiIsPowerOfTwoInRange(ZyanU64 value, ZyanU64 minimum, ZyanU64 maximum)
{
    return (value >= minimum) && (value <= maximum) && ((value & (value - 1u)) == 0u);
}

ZyanStatus ZydisSfiValidate(const ZyanU8* code, ZyanUSize length, ZyanU64 data_size,
    ZydisSfiReport** report)
{
    if (!report)
    {
        return ZYAN_STATUS_INVALID_ARGUMENT;
    }
    *report = ZYAN_NULL;

    if (!code ||
        !ZydisSfiIsPowerOfTwoInRange(length, 32u, 65536u) ||
        !ZydisSfiIsPowerOfTwoInRange(data_size, 32u, 1073741824u))
    {
        return ZYAN_STATUS_INVALID_ARGUMENT;
    }

    ZydisSfiReport* const owned = (ZydisSfiReport*)ZYAN_MALLOC(sizeof(ZydisSfiReport));
    if (!owned)
    {
        return ZYAN_STATUS_NOT_ENOUGH_MEMORY;
    }
    owned->safe = ZYAN_TRUE;
    owned->offset = 0;
    owned->reason = ZYDIS_SFI_SAFE;
    owned->instruction_count = 0;

    ZydisSfiProgram program;
    ZYAN_MEMSET(&program, 0, sizeof(program));

    const ZyanStatus status = ZydisSfiGraphBuild(&program, code, length, data_size, owned);
    ZydisSfiProgramDestroy(&program);
    if (!ZYAN_SUCCESS(status))
    {
        // No half-finished report escapes on allocation failure.
        ZYAN_FREE(owned);
        return status;
    }

    *report = owned;
    return ZYAN_STATUS_SUCCESS;
}

void ZydisSfiFree(ZydisSfiReport* report)
{
    ZYAN_FREE(report);
}
