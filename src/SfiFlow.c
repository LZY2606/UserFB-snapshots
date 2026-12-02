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
 * Abstract flow analysis for the offline SFI model.
 *
 * Each ordinary GPR carries either a scalar bit mask (all possible values have no 1-bits
 * outside the mask) or a code-pointer fact (`CodeBase + offset` with an offset mask). Facts are
 * merged at control-flow joins by intersection of the proven zero bits; every bundle root
 * additionally merges unknown external state. The graph is solved to a fixed point before any
 * data-window or indirect-target finding is selected.
 */

#include <Zycore/LibC.h>
#include <Zydis/Internal/Sfi.h>
#include <Zydis/Mnemonic.h>

/* ============================================================================================== */
/* Internal types                                                                                 */
/* ============================================================================================== */

#define ZYDIS_SFI_SLOT_NONE    0xFFFFFFFFu

/**
 * Mutable analysis state for one instruction node.
 */
typedef struct ZydisSfiState_
{
    ZydisSfiFact regs[ZYDIS_SFI_GPR_COUNT];
    ZyanBool reachable;
    ZyanBool scheduled;
} ZydisSfiState;

/* ============================================================================================== */
/* Fact construction and joins                                                                    */
/* ============================================================================================== */

static ZydisSfiFact ZydisSfiScalar(ZyanU64 mask)
{
    ZydisSfiFact fact;
    fact.kind = ZYDIS_SFI_FACT_SCALAR;
    fact.mask = mask;
    return fact;
}

static ZydisSfiFact ZydisSfiPointer(ZyanU64 mask)
{
    ZydisSfiFact fact;
    fact.kind = ZYDIS_SFI_FACT_POINTER;
    fact.mask = mask;
    return fact;
}

static ZydisSfiFact ZydisSfiUnknown(void)
{
    return ZydisSfiScalar((ZyanU64)-1);
}

/**
 * Joins two facts along an incoming edge: proven zero bits are intersected.
 */
static ZydisSfiFact ZydisSfiJoinFact(ZydisSfiFact a, ZydisSfiFact b)
{
    if (a.kind == ZYDIS_SFI_FACT_UNREACHABLE)
    {
        return b;
    }
    if (b.kind == ZYDIS_SFI_FACT_UNREACHABLE)
    {
        return a;
    }
    if ((a.kind == ZYDIS_SFI_FACT_POINTER) && (b.kind == ZYDIS_SFI_FACT_POINTER))
    {
        return ZydisSfiPointer(a.mask | b.mask);
    }
    if ((a.kind == ZYDIS_SFI_FACT_SCALAR) && (b.kind == ZYDIS_SFI_FACT_SCALAR))
    {
        return ZydisSfiScalar(a.mask | b.mask);
    }
    // Mixed kinds lose every proven fact.
    return ZydisSfiUnknown();
}

/* ============================================================================================== */
/* Slice reads and writes                                                                         */
/* ============================================================================================== */

/**
 * Reads the numeric bit pattern of a register slice. Sub-64-bit reads of a tagged pointer yield
 * an ordinary scalar, since pointer identity only survives a full 64-bit MOV.
 */
static ZydisSfiFact ZydisSfiReadSlice(const ZydisSfiFact* fact, ZydisRegister reg)
{
    const ZyanU16 width = ZydisRegisterGetWidth(ZYDIS_MACHINE_MODE_LONG_64, reg);
    if (width == 64)
    {
        return *fact;
    }

    ZyanU64 bits = fact->mask;
    if (ZydisSfiIsHighByte(reg))
    {
        bits >>= 8;
    }
    switch (width)
    {
    case 8:
        bits &= 0xFFu;
        break;
    case 16:
        bits &= 0xFFFFu;
        break;
    default:
        bits &= 0xFFFFFFFFu;
        break;
    }
    return ZydisSfiScalar(bits);
}

/**
 * Writes a register slice with a scalar value. Partial writes to a tagged pointer first lose
 * pointer identity and treat the old bits as unknown. A 32-bit write always zeroes the high
 * 32 bits; 8/16-bit writes preserve the surrounding bits.
 */
static void ZydisSfiWriteSlice(ZydisSfiFact* fact, ZydisRegister reg, ZyanU64 value_mask)
{
    const ZyanU16 width = ZydisRegisterGetWidth(ZYDIS_MACHINE_MODE_LONG_64, reg);

    if (width == 64)
    {
        *fact = ZydisSfiScalar(value_mask);
        return;
    }

    ZyanU64 old = fact->mask;
    if (fact->kind == ZYDIS_SFI_FACT_POINTER)
    {
        old = (ZyanU64)-1;
    }

    ZyanU64 base;
    ZyanU64 written;
    switch (width)
    {
    case 32:
        // High 32 bits are architecturally zeroed.
        fact->kind = ZYDIS_SFI_FACT_SCALAR;
        fact->mask = value_mask & 0xFFFFFFFFu;
        return;
    case 16:
        base = old & ~(ZyanU64)0xFFFFu;
        written = value_mask & 0xFFFFu;
        break;
    default:
        if (ZydisSfiIsHighByte(reg))
        {
            base = old & ~(ZyanU64)0xFF00u;
            written = (value_mask & 0xFFu) << 8;
        }
        else
        {
            base = old & ~(ZyanU64)0xFFu;
            written = value_mask & 0xFFu;
        }
        break;
    }
    fact->kind = ZYDIS_SFI_FACT_SCALAR;
    fact->mask = base | written;
}

/* ============================================================================================== */
/* Operand helpers                                                                                */
/* ============================================================================================== */

static const ZydisDecodedOperand* ZydisSfiGetExplicit(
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

/**
 * @return The GPR index of an ordinary register operand, or -1 for R14/R15 aliases which are
 *         trusted identities rather than lattice facts.
 */
static ZyanI8 ZydisSfiFactIndex(ZydisRegister reg)
{
    if (!ZydisSfiIsOrdinaryGpr(reg))
    {
        return -1;
    }
    const ZyanU8 id = ZydisSfiGprIndex(reg);
    return (id < 14) ? (ZyanI8)id : -1;
}

/**
 * Reads a register source as a scalar fact. Reserved base registers and unknown slices produce
 * an unconstrained scalar.
 */
static ZydisSfiFact ZydisSfiReadReg(const ZydisSfiState* state, ZydisRegister reg)
{
    const ZyanI8 id = ZydisSfiFactIndex(reg);
    if (id < 0)
    {
        return ZydisSfiUnknown();
    }
    return ZydisSfiReadSlice(&state->regs[id], reg);
}

/**
 * Materializes the true bit pattern of an immediate inside a destination of the given width.
 */
static ZyanU64 ZydisSfiImmediateMask(const ZydisDecodedOperand* op, ZyanU16 width)
{
    const ZyanU64 raw = op->imm.value.u;
    switch (width)
    {
    case 8:
        return raw & 0xFFu;
    case 16:
        return raw & 0xFFFFu;
    case 32:
        return raw & 0xFFFFFFFFu;
    default:
        return raw;
    }
}

/* ============================================================================================== */
/* Instruction transfer                                                                           */
/* ============================================================================================== */

static void ZydisSfiTransferMov(const ZydisDecodedInstruction* insn,
    const ZydisDecodedOperand* ops, ZydisSfiState* state)
{
    const ZydisDecodedOperand* dst;
    const ZydisDecodedOperand* src;
    ZydisSfiLogicalPair(insn, ops, &dst, &src);

    if (dst->type == ZYDIS_OPERAND_TYPE_MEMORY)
    {
        // Stores change no register facts.
        return;
    }

    const ZyanI8 dst_id = ZydisSfiFactIndex(dst->reg.value);
    if (dst_id < 0)
    {
        return; // Writes to R14/R15 were rejected during preflight.
    }

    if (src->type == ZYDIS_OPERAND_TYPE_REGISTER)
    {
        const ZyanU16 dst_width =
            ZydisRegisterGetWidth(ZYDIS_MACHINE_MODE_LONG_64, dst->reg.value);
        if ((dst_width == 64) &&
            ZydisSfiIsOrdinaryGpr(src->reg.value) &&
            (ZydisRegisterGetClass(src->reg.value) == ZYDIS_REGCLASS_GPR64))
        {
            const ZyanI8 src_id = ZydisSfiFactIndex(src->reg.value);
            if (src_id >= 0)
            {
                // A full 64-bit MOV is the only operation that preserves pointer identity.
                state->regs[dst_id] = state->regs[src_id];
                return;
            }
        }
        const ZydisSfiFact value = ZydisSfiReadReg(state, src->reg.value);
        ZydisSfiWriteSlice(&state->regs[dst_id], dst->reg.value, value.mask);
        return;
    }

    if (src->type == ZYDIS_OPERAND_TYPE_IMMEDIATE)
    {
        const ZyanU16 dst_width =
            ZydisRegisterGetWidth(ZYDIS_MACHINE_MODE_LONG_64, dst->reg.value);
        ZydisSfiWriteSlice(&state->regs[dst_id], dst->reg.value,
            ZydisSfiImmediateMask(src, dst_width));
        return;
    }

    // Loads read unconstrained memory contents.
    ZydisSfiWriteSlice(&state->regs[dst_id], dst->reg.value, (ZyanU64)-1);
}

static void ZydisSfiTransferMovzx(const ZydisDecodedInstruction* insn,
    const ZydisDecodedOperand* ops, ZydisSfiState* state)
{
    const ZydisDecodedOperand* dst;
    const ZydisDecodedOperand* src;
    ZydisSfiLogicalPair(insn, ops, &dst, &src);
    const ZyanI8 dst_id = ZydisSfiFactIndex(dst->reg.value);
    if (dst_id < 0)
    {
        return;
    }

    ZyanU64 source_mask;
    if (src->type == ZYDIS_OPERAND_TYPE_REGISTER)
    {
        source_mask = ZydisSfiReadReg(state, src->reg.value).mask;
    }
    else
    {
        source_mask = (ZyanU64)-1;
    }
    switch (src->size)
    {
    case 8:
        source_mask &= 0xFFu;
        break;
    default:
        source_mask &= 0xFFFFu;
        break;
    }
    ZydisSfiWriteSlice(&state->regs[dst_id], dst->reg.value, source_mask);
}

static void ZydisSfiTransferAnd(const ZydisDecodedInstruction* insn,
    const ZydisDecodedOperand* ops, ZydisSfiState* state)
{
    const ZydisDecodedOperand* dst;
    const ZydisDecodedOperand* src;
    ZydisSfiLogicalPair(insn, ops, &dst, &src);
    const ZyanI8 dst_id = ZydisSfiFactIndex(dst->reg.value);
    if (dst_id < 0)
    {
        return;
    }
    const ZydisSfiFact current = ZydisSfiReadReg(state, dst->reg.value);
    const ZyanU64 imm = ZydisSfiImmediateMask(src, dst->size);
    ZydisSfiWriteSlice(&state->regs[dst_id], dst->reg.value, current.mask & imm);
}

static void ZydisSfiTransferXor(const ZydisDecodedInstruction* insn,
    const ZydisDecodedOperand* ops, ZydisSfiState* state)
{
    const ZydisDecodedOperand* dst;
    const ZydisDecodedOperand* src;
    ZydisSfiLogicalPair(insn, ops, &dst, &src);
    const ZyanI8 dst_id = ZydisSfiFactIndex(dst->reg.value);
    if (dst_id < 0)
    {
        return;
    }

    ZyanBool self_xor = ZYAN_FALSE;
    if ((src->type == ZYDIS_OPERAND_TYPE_REGISTER) &&
        ZydisSfiIsOrdinaryGpr(src->reg.value) &&
        (ZydisSfiGprIndex(dst->reg.value) == ZydisSfiGprIndex(src->reg.value)) &&
        (dst->size == src->size))
    {
        self_xor = ZYAN_TRUE;
    }

    if (self_xor)
    {
        ZydisSfiWriteSlice(&state->regs[dst_id], dst->reg.value, 0);
    }
    else
    {
        ZydisSfiWriteSlice(&state->regs[dst_id], dst->reg.value, (ZyanU64)-1);
    }
}

static void ZydisSfiTransferAddSub(const ZydisDecodedInstruction* insn,
    const ZydisDecodedOperand* ops, ZydisSfiState* state)
{
    const ZydisDecodedOperand* dst;
    const ZydisDecodedOperand* src;
    ZydisSfiLogicalPair(insn, ops, &dst, &src);
    const ZyanI8 dst_id = ZydisSfiFactIndex(dst->reg.value);
    if (dst_id < 0)
    {
        return;
    }
    // ADD/SUB deliberately discard known zero bits, even for immediate zero.
    ZydisSfiWriteSlice(&state->regs[dst_id], dst->reg.value, (ZyanU64)-1);
}

static void ZydisSfiTransferLea(const ZydisDecodedInstruction* insn,
    const ZydisDecodedOperand* ops, const ZydisSfiProgram* program, ZydisSfiState* state)
{
    const ZydisDecodedOperand* dst;
    const ZydisDecodedOperand* src;
    ZydisSfiLogicalPair(insn, ops, &dst, &src);
    const ZyanI8 dst_id = ZydisSfiFactIndex(dst->reg.value);
    if (dst_id < 0)
    {
        return;
    }

    ZyanBool code_form = ZYAN_FALSE;
    if ((src->mem.base == ZYDIS_REGISTER_R14) &&
        (src->mem.scale == 1) && (src->mem.disp.value == 0) &&
        (src->mem.index != ZYDIS_REGISTER_NONE) &&
        ZydisSfiIsOrdinaryGpr(src->mem.index) &&
        (ZydisRegisterGetClass(src->mem.index) == ZYDIS_REGCLASS_GPR64))
    {
        const ZyanI8 idx_id = ZydisSfiFactIndex(src->mem.index);
        if ((idx_id >= 0) &&
            (state->regs[idx_id].kind == ZYDIS_SFI_FACT_SCALAR))
        {
            const ZyanU64 mask = state->regs[idx_id].mask;
            if ((mask < (ZyanU64)program->length) && ((mask & 0x1Fu) == 0))
            {
                state->regs[dst_id] = ZydisSfiPointer(mask);
                code_form = ZYAN_TRUE;
            }
        }
    }

    if (!code_form)
    {
        // Any other LEA produces an unconstrained ordinary scalar.
        state->regs[dst_id] = ZydisSfiUnknown();
    }
}

static void ZydisSfiTransfer(const ZydisSfiProgram* program, const ZydisSfiNode* node,
    ZydisSfiState* state)
{
    const ZydisDecodedInstruction* const insn = &node->insn;
    const ZydisDecodedOperand* const ops = node->ops;

    switch (insn->mnemonic)
    {
    case ZYDIS_MNEMONIC_MOV:
        ZydisSfiTransferMov(insn, ops, state);
        break;
    case ZYDIS_MNEMONIC_MOVZX:
        ZydisSfiTransferMovzx(insn, ops, state);
        break;
    case ZYDIS_MNEMONIC_AND:
        ZydisSfiTransferAnd(insn, ops, state);
        break;
    case ZYDIS_MNEMONIC_XOR:
        ZydisSfiTransferXor(insn, ops, state);
        break;
    case ZYDIS_MNEMONIC_ADD:
    case ZYDIS_MNEMONIC_SUB:
        ZydisSfiTransferAddSub(insn, ops, state);
        break;
    case ZYDIS_MNEMONIC_LEA:
        ZydisSfiTransferLea(insn, ops, program, state);
        break;
    default:
        // CMP, TEST, NOP and all branches preserve register facts.
        break;
    }
}

/* ============================================================================================== */
/* Safety checks against stable facts                                                             */
/* ============================================================================================== */

/**
 * Proves one `[r15 + index + disp]` access against the data window without wrap.
 */
static ZyanBool ZydisSfiCheckMemory(const ZydisSfiState* state,
    const ZydisDecodedOperand* op, ZyanU64 data_size)
{
    const ZyanU64 access_bytes = (ZyanU64)op->size / 8u;
    const ZyanU64 disp = (ZyanU64)op->mem.disp.value;

    ZyanU64 index_mask = 0;
    if (op->mem.index != ZYDIS_REGISTER_NONE)
    {
        const ZyanI8 idx_id = ZydisSfiFactIndex(op->mem.index);
        if ((idx_id < 0) ||
            (state->regs[idx_id].kind != ZYDIS_SFI_FACT_SCALAR))
        {
            // Tagged pointers and trusted bases are not data offsets.
            return ZYAN_FALSE;
        }
        index_mask = state->regs[idx_id].mask;
    }

    if (index_mask > data_size)
    {
        return ZYAN_FALSE;
    }
    const ZyanU64 room_after_index = data_size - index_mask;
    if (disp > room_after_index)
    {
        return ZYAN_FALSE;
    }
    return access_bytes <= (room_after_index - disp);
}

/**
 * Proves an indirect jump through a tagged code pointer with in-range, 32-byte aligned offset
 * mask.
 */
static ZyanBool ZydisSfiCheckIndirect(const ZydisSfiState* state,
    const ZydisDecodedOperand* op, ZyanUSize length)
{
    const ZyanI8 id = ZydisSfiFactIndex(op->reg.value);
    if ((id < 0) || (state->regs[id].kind != ZYDIS_SFI_FACT_POINTER))
    {
        return ZYAN_FALSE;
    }
    const ZyanU64 mask = state->regs[id].mask;
    return (mask < (ZyanU64)length) && ((mask & 0x1Fu) == 0);
}

/* ============================================================================================== */
/* Fixed-point analysis                                                                           */
/* ============================================================================================== */

ZyanStatus ZydisSfiFlowAnalyze(ZydisSfiProgram* program, ZydisSfiReport* report)
{
    const ZyanUSize count = program->node_count;

    ZydisSfiState* const states =
        (ZydisSfiState*)ZYAN_CALLOC(count, sizeof(ZydisSfiState));
    ZyanU32* const slot_of =
        (ZyanU32*)ZYAN_CALLOC(program->length + 1u, sizeof(ZyanU32));
    ZyanUSize* const queue =
        (ZyanUSize*)ZYAN_MALLOC(count * sizeof(ZyanUSize));
    if (!states || !slot_of || !queue)
    {
        ZYAN_FREE(states);
        ZYAN_FREE(slot_of);
        ZYAN_FREE(queue);
        return ZYAN_STATUS_NOT_ENOUGH_MEMORY;
    }
    for (ZyanUSize i = 0; i <= program->length; ++i)
    {
        slot_of[i] = ZYDIS_SFI_SLOT_NONE;
    }
    for (ZyanUSize i = 0; i < count; ++i)
    {
        slot_of[program->nodes[i].offset] = (ZyanU32)i;
    }

    ZyanUSize head = 0;
    ZyanUSize queued = 0;

    // Every bundle start is a root entered with fully unknown ordinary registers.
    for (ZyanUSize i = 0; i < count; ++i)
    {
        if (!program->nodes[i].is_bundle_root)
        {
            continue;
        }
        for (ZyanU8 r = 0; r < ZYDIS_SFI_GPR_COUNT; ++r)
        {
            states[i].regs[r] = ZydisSfiUnknown();
        }
        states[i].reachable = ZYAN_TRUE;
        states[i].scheduled = ZYAN_TRUE;
        queue[queued++] = i;
    }

    while (queued > 0)
    {
        const ZyanUSize i = queue[head];
        head = (head + 1u == count) ? 0u : head + 1u;
        --queued;
        ZydisSfiState* const state = &states[i];
        state->scheduled = ZYAN_FALSE;

        ZydisSfiState outgoing = *state;
        ZydisSfiTransfer(program, &program->nodes[i], &outgoing);

        const ZydisSfiNode* const node = &program->nodes[i];
        ZyanUSize targets[2];
        ZyanU8 target_count = 0;
        switch (node->edge_kind)
        {
        case ZYDIS_SFI_EDGE_FALL:
            targets[target_count++] = node->fall_target;
            break;
        case ZYDIS_SFI_EDGE_COND:
            targets[target_count++] = node->fall_target;
            targets[target_count++] = node->taken_target;
            break;
        case ZYDIS_SFI_EDGE_DIRECT_JMP:
            targets[target_count++] = node->taken_target;
            break;
        default:
            break;
        }

        for (ZyanU8 e = 0; e < target_count; ++e)
        {
            const ZyanU32 slot = slot_of[targets[e]];
            if (slot == ZYDIS_SFI_SLOT_NONE)
            {
                continue;
            }
            ZydisSfiState* const succ = &states[slot];
            ZydisSfiState merged;
            merged.reachable = ZYAN_TRUE;
            merged.scheduled = succ->scheduled;
            ZyanBool changed = !succ->reachable;
            for (ZyanU8 r = 0; r < ZYDIS_SFI_GPR_COUNT; ++r)
            {
                merged.regs[r] = ZydisSfiJoinFact(succ->regs[r], outgoing.regs[r]);
                if ((merged.regs[r].kind != succ->regs[r].kind) ||
                    (merged.regs[r].mask != succ->regs[r].mask))
                {
                    changed = ZYAN_TRUE;
                }
            }
            if (changed)
            {
                *succ = merged;
                succ->reachable = ZYAN_TRUE;
                if (!succ->scheduled)
                {
                    succ->scheduled = ZYAN_TRUE;
                    queue[(head + queued) % count] = slot;
                    ++queued;
                }
            }
        }
    }

    /* -------------------------------------------------------------------------------------- */
    /* Fixed point reached: select the least reachable flow violation.                        */
    /* -------------------------------------------------------------------------------------- */

    ZyanUSize data_offset = program->length;
    ZyanUSize indirect_offset = program->length;

    for (ZyanUSize i = 0; i < count; ++i)
    {
        const ZydisSfiNode* const node = &program->nodes[i];
        const ZydisSfiState* const state = &states[i];
        if (!state->reachable)
        {
            continue;
        }
        const ZydisDecodedInstruction* const insn = &node->insn;
        const ZydisDecodedOperand* const ops = node->ops;

        if ((insn->mnemonic == ZYDIS_MNEMONIC_MOV) ||
            (insn->mnemonic == ZYDIS_MNEMONIC_MOVZX))
        {
            for (ZyanU8 o = 0; o < insn->operand_count; ++o)
            {
                if ((ops[o].type == ZYDIS_OPERAND_TYPE_MEMORY) &&
                    (ops[o].visibility == ZYDIS_OPERAND_VISIBILITY_EXPLICIT) &&
                    !ZydisSfiCheckMemory(state, &ops[o], program->data_size))
                {
                    if (node->offset < data_offset)
                    {
                        data_offset = node->offset;
                    }
                }
            }
        }
        else if (insn->mnemonic == ZYDIS_MNEMONIC_JMP)
        {
            const ZydisDecodedOperand* const target = ZydisSfiGetExplicit(insn, ops, 0);
            if ((target->type == ZYDIS_OPERAND_TYPE_REGISTER) &&
                !ZydisSfiCheckIndirect(state, target, program->length))
            {
                if (node->offset < indirect_offset)
                {
                    indirect_offset = node->offset;
                }
            }
        }
    }

    ZYAN_FREE(states);
    ZYAN_FREE(slot_of);
    ZYAN_FREE(queue);

    if (data_offset <= indirect_offset)
    {
        if (data_offset < program->length)
        {
            report->safe = ZYAN_FALSE;
            report->reason = ZYDIS_SFI_DATA_WINDOW;
            report->offset = data_offset;
            return ZYAN_STATUS_SUCCESS;
        }
        if (indirect_offset < program->length)
        {
            report->safe = ZYAN_FALSE;
            report->reason = ZYDIS_SFI_INDIRECT_TARGET;
            report->offset = indirect_offset;
            return ZYAN_STATUS_SUCCESS;
        }
    }
    else
    {
        report->safe = ZYAN_FALSE;
        report->reason = ZYDIS_SFI_INDIRECT_TARGET;
        report->offset = indirect_offset;
        return ZYAN_STATUS_SUCCESS;
    }

    report->safe = ZYAN_TRUE;
    report->reason = ZYDIS_SFI_SAFE;
    report->offset = 0;
    return ZYAN_STATUS_SUCCESS;
}
