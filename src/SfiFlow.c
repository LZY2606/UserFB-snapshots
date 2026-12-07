/***************************************************************************************************

  Zydis SFI - abstract interpretation and fixed-point flow analysis.

  For every ordinary GPR (RAX..R13) the analysis keeps an upper bound of the bits that
  may be 1: either a scalar mask or a code-pointer mask (`CodeBase + offset`). Joins
  combine masks with bitwise OR (mixed kinds collapse to scalar unknown), every
  32-byte bundle root is additionally seeded with scalar unknown for all registers,
  and a monotone worklist solves the graph to a fixed point before any verdict is
  chosen. The rules implemented here are exactly those in task_support/contract.md.

***************************************************************************************************/

#include "SfiInternal.h"

#include <stdlib.h>
#include <string.h>

/* ============================================================================================== */
/* Lattice operations                                                                             */
/* ============================================================================================== */

static SfiVal sfi_scalar(ZyanU64 mask)
{
    SfiVal value;
    value.ptr = ZYAN_FALSE;
    value.mask = mask;
    return value;
}

static SfiVal sfi_code_ptr(ZyanU64 offset_mask)
{
    SfiVal value;
    value.ptr = ZYAN_TRUE;
    value.mask = offset_mask;
    return value;
}

static ZyanU64 sfi_width_mask(unsigned width_bits)
{
    if (width_bits >= 64)
    {
        return UINT64_MAX;
    }
    return (UINT64_C(1) << width_bits) - 1;
}

static SfiVal sfi_join_val(const SfiVal* a, const SfiVal* b)
{
    if (a->ptr && b->ptr)
    {
        return sfi_code_ptr(a->mask | b->mask);
    }
    if (!a->ptr && !b->ptr)
    {
        return sfi_scalar(a->mask | b->mask);
    }
    /* A code pointer and a scalar meet: the kind is unknown. */
    return sfi_scalar(UINT64_MAX);
}

static SfiState sfi_root_state(void)
{
    SfiState state;
    state.valid = ZYAN_TRUE;
    for (unsigned i = 0; i < SFI_TRACKED_COUNT; ++i)
    {
        state.regs[i] = sfi_scalar(UINT64_MAX);
    }
    return state;
}

static ZyanBool sfi_state_equal(const SfiState* a, const SfiState* b)
{
    if (a->valid != b->valid)
    {
        return ZYAN_FALSE;
    }
    if (!a->valid)
    {
        return ZYAN_TRUE;
    }
    for (unsigned i = 0; i < SFI_TRACKED_COUNT; ++i)
    {
        if (a->regs[i].ptr != b->regs[i].ptr || a->regs[i].mask != b->regs[i].mask)
        {
            return ZYAN_FALSE;
        }
    }
    return ZYAN_TRUE;
}

/*
 * Reads a register slice. A full 64-bit read preserves a code-pointer tag; reading a
 * sub-slice of a tagged pointer exposes unknown CodeBase bits and yields an unknown
 * scalar of the slice width.
 */
static SfiVal sfi_read_slice(const SfiState* state, const SfiSlice* slice)
{
    /*
     * R14/R15 are the trusted code/data bases, not ordinary tracked registers.
     * Reading one through an ordinary MOV/MOVZX yields an unknown scalar of the
     * selected slice width (the contract: "Reading a base through ordinary MOV
     * gives unknown scalar").
     */
    if (slice->arch >= SFI_TRACKED_COUNT)
    {
        return sfi_scalar(sfi_width_mask(slice->width));
    }
    const SfiVal* old = &state->regs[slice->arch];
    if (slice->width == 64 && slice->lo == 0)
    {
        return *old;
    }
    if (old->ptr)
    {
        return sfi_scalar(sfi_width_mask(slice->width));
    }
    return sfi_scalar((old->mask >> slice->lo) & sfi_width_mask(slice->width));
}

/*
 * Writes a register slice.
 *
 *  - a full 64-bit write replaces the whole value (a tagged source may carry its tag);
 *  - a 32-bit write always zero-extends and therefore clears any pointer identity;
 *  - 8/16-bit writes preserve the untouched bits of a scalar state; writing a slice
 *    of a tagged pointer loses the identity and treats all untouched old bits as
 *    unknown.
 */
static void sfi_write_slice(SfiState* state, const SfiSlice* dst, SfiVal value)
{
    const unsigned arch = dst->arch;

    if (dst->width == 64 && dst->lo == 0)
    {
        state->regs[arch] = value;
        return;
    }

    if (dst->width == 32 && dst->lo == 0)
    {
        state->regs[arch] = sfi_scalar(value.mask & UINT32_MAX);
        return;
    }

    const ZyanU64 slice_bits = sfi_width_mask(dst->width) << dst->lo;
    ZyanU64 preserved;
    if (state->regs[arch].ptr)
    {
        preserved = UINT64_MAX & ~slice_bits;
    }
    else
    {
        preserved = state->regs[arch].mask & ~slice_bits;
    }
    const ZyanU64 written =
        (value.mask & sfi_width_mask(dst->width)) << dst->lo;
    state->regs[arch] = sfi_scalar(preserved | written);
}

static ZyanBool sfi_same_slice(const SfiSlice* a, const SfiSlice* b)
{
    return a->arch == b->arch && a->lo == b->lo && a->width == b->width;
}

/* ============================================================================================== */
/* Transfer function                                                                              */
/* ============================================================================================== */

static SfiState sfi_transfer(const SfiInsn* ins, const SfiState* in, ZyanUSize code_length)
{
    SfiState out = *in;
    const SfiSem* sem = &ins->sem;

    switch (sem->op)
    {
    case SFI_OP_NOP:
    case SFI_OP_CMP_REG:
    case SFI_OP_CMP_IMM:
    case SFI_OP_TEST_REG:
    case SFI_OP_TEST_IMM:
    case SFI_OP_JCC:
    case SFI_OP_JMP_DIRECT:
    case SFI_OP_JMP_INDIRECT:
    case SFI_OP_MOV_STORE:
        /* Flags/branches do not refine register facts; a store writes memory only. */
        break;

    case SFI_OP_MOV_REG_IMM:
        sfi_write_slice(&out, &sem->dst, sfi_scalar(sem->imm_mask));
        break;

    case SFI_OP_MOV_REG_REG:
        sfi_write_slice(&out, &sem->dst, sfi_read_slice(in, &sem->src));
        break;

    case SFI_OP_MOV_LOAD:
        /* The loaded memory contents are not modeled: the destination slice is unknown. */
        sfi_write_slice(&out, &sem->dst, sfi_scalar(sfi_width_mask(sem->dst.width)));
        break;

    case SFI_OP_MOVZX_REG:
    {
        SfiVal src = sfi_read_slice(in, &sem->src);
        /* Zero-extension makes every bit above the source width in the destination zero. */
        sfi_write_slice(&out, &sem->dst,
            sfi_scalar(src.mask & sfi_width_mask(sem->src.width)));
        break;
    }

    case SFI_OP_MOVZX_MEM:
        /* Unknown source bytes/words, zero-extended into the wider destination. */
        sfi_write_slice(&out, &sem->dst,
            sfi_scalar(sfi_width_mask((unsigned)sem->mem_width * 8u)));
        break;

    case SFI_OP_AND_IMM:
    {
        SfiVal old = sfi_read_slice(in, &sem->dst);
        sfi_write_slice(&out, &sem->dst, sfi_scalar(old.mask & sem->imm_mask));
        break;
    }

    case SFI_OP_XOR_REG_REG:
        if (sfi_same_slice(&sem->dst, &sem->src))
        {
            /* XOR of exactly the same architectural slice yields zero. */
            sfi_write_slice(&out, &sem->dst, sfi_scalar(0));
        }
        else
        {
            /* Non-self XOR conservatively discards all known zero bits of the slice. */
            sfi_write_slice(&out, &sem->dst,
                sfi_scalar(sfi_width_mask(sem->dst.width)));
        }
        break;

    case SFI_OP_ADD_IMM:
    case SFI_OP_ADD_REG:
    case SFI_OP_SUB_IMM:
    case SFI_OP_SUB_REG:
        /* ADD/SUB conservatively make the written slice unknown, even for ADD zero. */
        sfi_write_slice(&out, &sem->dst,
            sfi_scalar(sfi_width_mask(sem->dst.width)));
        break;

    case SFI_OP_LEA_CODE:
    {
        const SfiVal* index = &in->regs[sem->lea_index_arch];
        /*
         * The special `[r14 + index]` form yields a code pointer only when the scalar
         * index mask is provably below the code length and 32-byte aligned. A tagged
         * index or an unproven bound falls back to an unknown scalar.
         */
        if (!index->ptr &&
            index->mask < code_length &&
            (index->mask & (SFI_BUNDLE_SIZE - 1)) == 0)
        {
            sfi_write_slice(&out, &sem->dst, sfi_code_ptr(index->mask));
        }
        else
        {
            sfi_write_slice(&out, &sem->dst, sfi_scalar(UINT64_MAX));
        }
        break;
    }

    case SFI_OP_LEA_OTHER:
        /* Every other LEA produces an unknown scalar. */
        sfi_write_slice(&out, &sem->dst, sfi_scalar(UINT64_MAX));
        break;

    case SFI_OP_NONE:
    default:
        /* Unreachable for a graph that passed preflight. */
        break;
    }

    return out;
}

/* ============================================================================================== */
/* Fixed-point worklist                                                                           */
/* ============================================================================================== */

ZyanStatus SfiFlow_Run(const SfiGraph* graph, SfiFlowViolation* violation)
{
    violation->found = ZYAN_FALSE;
    violation->reason = ZYDIS_SFI_SAFE;
    violation->offset = 0;

    const ZyanUSize n = graph->count;

    SfiState* in_states = (SfiState*)calloc((size_t)n, sizeof(SfiState));
    SfiState* out_states = (SfiState*)calloc((size_t)n, sizeof(SfiState));
    ZyanBool* queued = (ZyanBool*)calloc((size_t)n, sizeof(ZyanBool));
    ZyanUSize* queue = (ZyanUSize*)malloc((size_t)n * sizeof(ZyanUSize));
    if (in_states == ZYAN_NULL || out_states == ZYAN_NULL ||
        queued == ZYAN_NULL || queue == ZYAN_NULL)
    {
        free(in_states);
        free(out_states);
        free(queued);
        free(queue);
        return ZYAN_STATUS_NOT_ENOUGH_MEMORY;
    }

    /* Circular worklist; each node is pending at most once. */
    ZyanUSize q_head = 0;
    ZyanUSize q_tail = 0;
    ZyanUSize q_count = 0;

    #define SFI_QUEUE_PUSH(index_) do { \
        queue[q_tail] = (index_); \
        q_tail = (q_tail + 1) % n; \
        ++q_count; \
        queued[(index_)] = ZYAN_TRUE; \
    } while (0)

    #define SFI_QUEUE_POP(index_) do { \
        (index_) = queue[q_head]; \
        q_head = (q_head + 1) % n; \
        --q_count; \
        queued[(index_)] = ZYAN_FALSE; \
    } while (0)

    /*
     * Every 32-byte bundle start is an external entry: merge scalar unknown for all
     * ordinary GPRs even if internal predecessors carry better facts.
     */
    for (ZyanUSize i = 0; i < n; ++i)
    {
        if ((graph->insns[i].offset & (SFI_BUNDLE_SIZE - 1)) == 0)
        {
            in_states[i] = sfi_root_state();
            SFI_QUEUE_PUSH(i);
        }
    }

    while (q_count != 0)
    {
        ZyanUSize i;
        SFI_QUEUE_POP(i);

        const SfiInsn* ins = &graph->insns[i];
        SfiState next_out = sfi_transfer(ins, &in_states[i], graph->length);

        if (sfi_state_equal(&next_out, &out_states[i]))
        {
            continue;
        }
        out_states[i] = next_out;

        for (ZyanU8 e = 0; e < ins->succ_count; ++e)
        {
            ZyanUSize s = ins->succ[e];
            SfiState candidate;
            if (!in_states[s].valid)
            {
                candidate = next_out;
            }
            else
            {
                candidate.valid = ZYAN_TRUE;
                for (unsigned r = 0; r < SFI_TRACKED_COUNT; ++r)
                {
                    candidate.regs[r] = sfi_join_val(&in_states[s].regs[r],
                        &next_out.regs[r]);
                }
            }

            if (!sfi_state_equal(&candidate, &in_states[s]))
            {
                in_states[s] = candidate;
                if (!queued[s])
                {
                    SFI_QUEUE_PUSH(s);
                }
            }
        }
    }

    #undef SFI_QUEUE_PUSH
    #undef SFI_QUEUE_POP

    /* ========================================================================================== */
    /* Safety scan over reachable instructions, in ascending offset order.                        */
    /* ========================================================================================== */

    for (ZyanUSize i = 0; i < n; ++i)
    {
        const SfiInsn* ins = &graph->insns[i];
        if (!in_states[i].valid)
        {
            continue;
        }
        const SfiSem* sem = &ins->sem;

        if (sem->op == SFI_OP_MOV_LOAD || sem->op == SFI_OP_MOV_STORE ||
            sem->op == SFI_OP_MOVZX_MEM)
        {
            ZyanU64 mask = 0;
            if (sem->mem_index_arch != 0xFF)
            {
                const SfiVal* index = &in_states[i].regs[sem->mem_index_arch];
                if (index->ptr)
                {
                    /* A tagged code pointer is not a data offset. */
                    violation->found = ZYAN_TRUE;
                    violation->reason = ZYDIS_SFI_DATA_WINDOW;
                    violation->offset = ins->offset;
                    break;
                }
                mask = index->mask;
            }

            /* Prove M + disp + access_bytes <= data_size without wrap. */
            ZyanU64 limit_sum;
            if (__builtin_add_overflow(mask, sem->mem_disp, &limit_sum) ||
                __builtin_add_overflow(limit_sum, (ZyanU64)sem->mem_width, &limit_sum) ||
                limit_sum > graph->data_size)
            {
                violation->found = ZYAN_TRUE;
                violation->reason = ZYDIS_SFI_DATA_WINDOW;
                violation->offset = ins->offset;
                break;
            }
        }
        else if (sem->op == SFI_OP_JMP_INDIRECT)
        {
            const SfiSlice* jump_reg = &sem->jmp_reg;
            ZyanBool proven = ZYAN_FALSE;
            if (jump_reg->arch < SFI_TRACKED_COUNT)
            {
                const SfiVal* target = &in_states[i].regs[jump_reg->arch];
                if (target->ptr && target->mask < graph->length &&
                    (target->mask & (SFI_BUNDLE_SIZE - 1)) == 0)
                {
                    proven = ZYAN_TRUE;
                }
            }
            if (!proven)
            {
                violation->found = ZYAN_TRUE;
                violation->reason = ZYDIS_SFI_INDIRECT_TARGET;
                violation->offset = ins->offset;
                break;
            }
        }
    }

    free(in_states);
    free(out_states);
    free(queued);
    free(queue);
    return ZYAN_STATUS_SUCCESS;
}
