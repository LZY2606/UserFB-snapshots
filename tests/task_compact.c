/***************************************************************************************************

  Task tests for the symbolic source-lifting API (Zydis/SymbolSources.h).

  The production graph is built exactly once per scenario and then re-evaluated with several
  concrete entry-mask assignments. A small, independent per-lane reference simulator (which is
  allowed to enumerate concrete values because it lives only in the test) replays the same byte
  stream and its results are compared lane-by-lane, bit-by-bit and cell-by-cell.

***************************************************************************************************/

#include "../task_support/check.h"
#include "../task_support/compact-inputs.h"

#include <Zydis/SymbolSources.h>
#include <Zydis/Zydis.h>

#include <Zycore/LibC.h>

#include <string.h>

/* ============================================================================================== */
/* Reference simulator                                                                            */
/* ============================================================================================== */

#define REF_VEC_REGS    32
#define REF_MASK_REGS   8
#define REF_LANES       16
#define REF_MAX_CELLS   64

typedef enum RefTagKind_
{
    REF_ZERO = 0,
    REF_VLEAF,
    REF_MLEAF
} RefTagKind;

typedef struct RefTag_
{
    RefTagKind kind;
    ZyanU8 reg;
    ZyanU8 lane;
    ZyanU32 cell;
} RefTag;

typedef struct RefState_
{
    RefTag vec[REF_VEC_REGS][REF_LANES];
    ZyanU16 mask[REF_MASK_REGS];
    RefTag mem[REF_MAX_CELLS];
    ZyanU32 cell_count;
    ZyanU64 region_base;
} RefState;

static RefTag ref_vleaf(ZyanU8 reg, ZyanU8 lane)
{
    RefTag t;
    t.kind = REF_VLEAF;
    t.reg = reg;
    t.lane = lane;
    t.cell = 0;
    return t;
}

static RefTag ref_mleaf(ZyanU32 cell)
{
    RefTag t;
    t.kind = REF_MLEAF;
    t.reg = 0;
    t.lane = 0;
    t.cell = cell;
    return t;
}

static RefTag ref_zero(void)
{
    RefTag t;
    t.kind = REF_ZERO;
    t.reg = 0;
    t.lane = 0;
    t.cell = 0;
    return t;
}

static void ref_init(RefState* ref, ZyanU64 region_base, ZyanU32 cell_count,
    const ZyanU16 entry_masks[REF_MASK_REGS])
{
    ZYAN_MEMSET(ref, 0, sizeof(*ref));
    for (ZyanU8 r = 0; r < REF_VEC_REGS; ++r)
    {
        for (ZyanU8 l = 0; l < REF_LANES; ++l)
        {
            ref->vec[r][l] = ref_vleaf(r, l);
        }
    }
    for (ZyanU8 k = 0; k < REF_MASK_REGS; ++k)
    {
        ref->mask[k] = entry_masks[k];
    }
    ref->cell_count = cell_count;
    ref->region_base = region_base;
    for (ZyanU32 c = 0; c < cell_count; ++c)
    {
        ref->mem[c] = ref_mleaf(c);
    }
}

static ZyanU8 ref_reg_id(ZydisRegister reg)
{
    return (ZyanU8)ZydisRegisterGetId(reg);
}

/* Effective writemask word for a vector instruction: K0 / disabled means all selected. */
static ZyanU16 ref_effective_mask(const RefState* ref, const ZydisDecodedInstruction* instr)
{
    if (instr->avx.mask.mode == ZYDIS_MASK_MODE_DISABLED ||
        instr->avx.mask.reg == ZYDIS_REGISTER_K0 ||
        instr->avx.mask.reg == ZYDIS_REGISTER_NONE)
    {
        return 0xFFFFu;
    }
    return ref->mask[ref_reg_id(instr->avx.mask.reg)];
}

static ZyanStatus ref_step(RefState* ref, const unsigned char* bytes, ZyanUSize length,
    ZyanU64 va, ZyanUSize* consumed)
{
    static ZydisDecoder decoder;
    static int initialized = 0;
    if (!initialized)
    {
        ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
        initialized = 1;
    }
    ZydisDecodedInstruction instr;
    ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
    if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, bytes, length, &instr, ops)))
    {
        return ZYDIS_STATUS_DECODING_ERROR;
    }
    *consumed = instr.length;

    switch (instr.mnemonic)
    {
    case ZYDIS_MNEMONIC_KMOVW:
        ref->mask[ref_reg_id(ops[0].reg.value)] = ref->mask[ref_reg_id(ops[1].reg.value)];
        break;
    case ZYDIS_MNEMONIC_KANDW:
        ref->mask[ref_reg_id(ops[0].reg.value)] =
            ref->mask[ref_reg_id(ops[1].reg.value)] & ref->mask[ref_reg_id(ops[2].reg.value)];
        break;
    case ZYDIS_MNEMONIC_KORW:
        ref->mask[ref_reg_id(ops[0].reg.value)] =
            ref->mask[ref_reg_id(ops[1].reg.value)] | ref->mask[ref_reg_id(ops[2].reg.value)];
        break;
    case ZYDIS_MNEMONIC_KXORW:
        ref->mask[ref_reg_id(ops[0].reg.value)] =
            ref->mask[ref_reg_id(ops[1].reg.value)] ^ ref->mask[ref_reg_id(ops[2].reg.value)];
        break;
    case ZYDIS_MNEMONIC_KNOTW:
        ref->mask[ref_reg_id(ops[0].reg.value)] =
            (ZyanU16)(~ref->mask[ref_reg_id(ops[1].reg.value)] & 0xFFFFu);
        break;
    case ZYDIS_MNEMONIC_KSHIFTLW:
        ref->mask[ref_reg_id(ops[0].reg.value)] =
            (ZyanU16)((ref->mask[ref_reg_id(ops[1].reg.value)] << ops[2].imm.value.u) & 0xFFFFu);
        break;
    case ZYDIS_MNEMONIC_KSHIFTRW:
        ref->mask[ref_reg_id(ops[0].reg.value)] =
            (ZyanU16)(ref->mask[ref_reg_id(ops[1].reg.value)] >> ops[2].imm.value.u);
        break;
    default:
        break;
    }

    switch (instr.mnemonic)
    {
    case ZYDIS_MNEMONIC_KMOVW:
    case ZYDIS_MNEMONIC_KANDW:
    case ZYDIS_MNEMONIC_KORW:
    case ZYDIS_MNEMONIC_KXORW:
    case ZYDIS_MNEMONIC_KNOTW:
    case ZYDIS_MNEMONIC_KSHIFTLW:
    case ZYDIS_MNEMONIC_KSHIFTRW:
        return ZYAN_STATUS_SUCCESS;
    default:
        break;
    }

    if (instr.mnemonic == ZYDIS_MNEMONIC_VMOVDQU32)
    {
        const ZyanU8 dst = ref_reg_id(ops[0].reg.value);
        const ZyanU8 src = ref_reg_id(ops[2].reg.value);
        const ZyanU8 n = (ZyanU8)(instr.avx.vector_length / 32u);
        const ZyanBool zeroing = (instr.avx.mask.mode == ZYDIS_MASK_MODE_ZEROING);
        const ZyanBool unmasked = (instr.avx.mask.mode == ZYDIS_MASK_MODE_DISABLED);
        const ZyanU16 m = unmasked ? 0xFFFFu : ref_effective_mask(ref, &instr);
        for (ZyanU8 i = 0; i < REF_LANES; ++i)
        {
            if (i >= n)
            {
                ref->vec[dst][i] = ref_zero();
            }
            else if (unmasked)
            {
                ref->vec[dst][i] = ref->vec[src][i];
            }
            else if ((m >> i) & 1u)
            {
                ref->vec[dst][i] = ref->vec[src][i];
            }
            else if (zeroing)
            {
                ref->vec[dst][i] = ref_zero();
            }
        }
        return ZYAN_STATUS_SUCCESS;
    }

    if (instr.mnemonic == ZYDIS_MNEMONIC_VPCOMPRESSD ||
        instr.mnemonic == ZYDIS_MNEMONIC_VPEXPANDD)
    {
        const ZyanBool is_compress = (instr.mnemonic == ZYDIS_MNEMONIC_VPCOMPRESSD);
        const ZyanBool to_mem = is_compress
            ? (ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY)
            : (ops[2].type == ZYDIS_OPERAND_TYPE_MEMORY);
        const ZyanU8 n = (ZyanU8)(instr.avx.vector_length / 32u);
        const ZyanBool zeroing = (instr.avx.mask.mode == ZYDIS_MASK_MODE_ZEROING);
        const ZyanU16 m = ref_effective_mask(ref, &instr);

        if (!to_mem)
        {
            const ZyanU8 dst = ref_reg_id(ops[0].reg.value);
            const ZyanU8 src = ref_reg_id(is_compress ? ops[2].reg.value : ops[2].reg.value);
            RefTag old_dst[REF_LANES];
            RefTag src_lanes[REF_LANES];
            for (ZyanU8 i = 0; i < REF_LANES; ++i)
            {
                old_dst[i] = ref->vec[dst][i];
                src_lanes[i] = ref->vec[src][i];
            }
            RefTag out[REF_LANES];
            for (ZyanU8 i = 0; i < REF_LANES; ++i) out[i] = ref_zero();
            if (is_compress)
            {
                ZyanU8 write_pos = 0;
                for (ZyanU8 s = 0; s < n; ++s)
                {
                    if ((m >> s) & 1u)
                    {
                        out[write_pos++] = src_lanes[s];
                    }
                }
                for (ZyanU8 d = 0; d < n; ++d)
                {
                    if (d >= write_pos && !zeroing)
                    {
                        out[d] = old_dst[d];
                    }
                }
            }
            else
            {
                ZyanU8 read_pos = 0;
                for (ZyanU8 d = 0; d < n; ++d)
                {
                    if ((m >> d) & 1u)
                    {
                        out[d] = src_lanes[read_pos++];
                    }
                    else
                    {
                        out[d] = zeroing ? ref_zero() : old_dst[d];
                    }
                }
            }
            for (ZyanU8 i = 0; i < REF_LANES; ++i) ref->vec[dst][i] = out[i];
            return ZYAN_STATUS_SUCCESS;
        }

        /* Memory forms. */
        const ZydisDecodedOperand* memop = is_compress ? &ops[0] : &ops[2];
        ZyanU64 address;
        if (!ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&instr, memop, va, &address)))
        {
            return ZYDIS_STATUS_DECODING_ERROR;
        }
        const ZyanU32 base_cell = (ZyanU32)((address - ref->region_base) / 4u);
        if (is_compress)
        {
            const ZyanU8 src = ref_reg_id(ops[2].reg.value);
            ZyanU8 write_pos = 0;
            for (ZyanU8 s = 0; s < n; ++s)
            {
                if ((m >> s) & 1u)
                {
                    ref->mem[base_cell + write_pos] = ref->vec[src][s];
                    ++write_pos;
                }
            }
        }
        else
        {
            const ZyanU8 dst = ref_reg_id(ops[0].reg.value);
            RefTag old_dst[REF_LANES];
            for (ZyanU8 i = 0; i < REF_LANES; ++i) old_dst[i] = ref->vec[dst][i];
            ZyanU8 read_pos = 0;
            for (ZyanU8 d = 0; d < n; ++d)
            {
                if ((m >> d) & 1u)
                {
                    ref->vec[dst][d] = ref->mem[base_cell + read_pos++];
                }
                else if (zeroing)
                {
                    ref->vec[dst][d] = ref_zero();
                }
                else
                {
                    ref->vec[dst][d] = old_dst[d];
                }
            }
            for (ZyanU8 i = n; i < REF_LANES; ++i) ref->vec[dst][i] = ref_zero();
        }
        return ZYAN_STATUS_SUCCESS;
    }

    return ZYDIS_STATUS_SRC_UNSUPPORTED;
}

/* ============================================================================================== */
/* Graph vs reference comparison                                                                  */
/* ============================================================================================== */

static int expect_tag(const RefTag* tag, const ZydisSourceEvalResult* result)
{
    switch (tag->kind)
    {
    case REF_ZERO:
        TASK_CHECK(result->is_zero == ZYAN_TRUE);
        TASK_CHECK(result->is_leaf == ZYAN_FALSE);
        break;
    case REF_VLEAF:
        TASK_CHECK(result->is_zero == ZYAN_FALSE);
        TASK_CHECK(result->is_leaf == ZYAN_TRUE);
        TASK_CHECK(result->leaf_kind == ZYDIS_SRC_NODE_VECTOR_LEAF);
        TASK_CHECK(result->leaf_reg_id == tag->reg);
        TASK_CHECK(result->leaf_lane == tag->lane);
        break;
    case REF_MLEAF:
        TASK_CHECK(result->is_zero == ZYAN_FALSE);
        TASK_CHECK(result->is_leaf == ZYAN_TRUE);
        TASK_CHECK(result->leaf_kind == ZYDIS_SRC_NODE_MEMORY_LEAF);
        TASK_CHECK(result->leaf_cell_id == tag->cell);
        break;
    }
    return 0;
}

/* Replays the contiguous instruction program in the reference simulator. */
static ZyanStatus ref_run_program(RefState* ref, const unsigned char* bytes, ZyanUSize length,
    ZyanU64 base_va)
{
    ZydisDecoder decoder;
    ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    ZyanUSize off = 0;
    while (off < length)
    {
        ZydisDecodedInstruction instr;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&decoder, bytes + off, length - off,
            &instr, ops)))
        {
            return ZYDIS_STATUS_DECODING_ERROR;
        }
        ZyanUSize consumed = 0;
        const ZyanStatus status = ref_step(ref, bytes + off, length - off, base_va + off,
            &consumed);
        if (!ZYAN_SUCCESS(status)) return status;
        if (consumed != instr.length) return ZYAN_STATUS_INVALID_OPERATION;
        off += instr.length;
    }
    return ZYAN_STATUS_SUCCESS;
}

/* Builds the production graph once for a whole program. */
static ZyanStatus graph_run_program(ZydisSourceGraph** graph_out, const unsigned char* bytes,
    ZyanUSize length, ZyanU64 base_va, ZyanU64 region_base, ZyanU32 region_cells)
{
    const ZydisSourceMemoryRegion region = { region_base, (ZyanU64)region_cells * 4u };
    ZYAN_CHECK(ZydisSourceGraphCreate(&region, 1, ZYAN_NULL, graph_out));

    ZyanUSize off = 0;
    while (off < length)
    {
        ZyanUSize consumed = 0;
        const ZyanStatus status = ZydisSourceGraphAppend(*graph_out, bytes + off, length - off,
            base_va + off, &consumed);
        if (!ZYAN_SUCCESS(status)) return status;
        if (consumed == 0) return ZYAN_STATUS_INVALID_OPERATION;
        off += consumed;
    }
    return ZYAN_STATUS_SUCCESS;
}

/* Compares every mask bit, every vector lane and every region cell of the final state. */
static int compare_final_state(ZydisSourceGraph* graph, const RefState* ref,
    ZyanUSize state, const ZyanU16 masks[REF_MASK_REGS], ZyanU32 region_cells)
{
    ZydisSourceEvalResult result;

    for (ZyanU8 k = 0; k < REF_MASK_REGS; ++k)
    {
        for (ZyanU8 bit = 0; bit < 16; ++bit)
        {
            ZyanU32 node;
            TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphGetMaskNode(graph, state, k, bit, &node)));
            ZydisSourceNode info;
            TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphGetNode(graph, node, &info)));
            TASK_CHECK(info.kind != ZYDIS_SRC_NODE_ZERO &&
                info.kind != ZYDIS_SRC_NODE_VECTOR_LEAF &&
                info.kind != ZYDIS_SRC_NODE_MEMORY_LEAF);
            ZyanU8 value = 0;
            TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphEvalMask(graph, node, masks, &value)));
            TASK_CHECK(value == (ZyanU8)((ref->mask[k] >> bit) & 1u));
        }
    }

    for (ZyanU8 reg = 0; reg < REF_VEC_REGS; ++reg)
    {
        for (ZyanU8 lane = 0; lane < REF_LANES; ++lane)
        {
            ZyanU32 node;
            TASK_CHECK(ZYAN_SUCCESS(
                ZydisSourceGraphGetVectorNode(graph, state, reg, lane, &node)));
            TASK_CHECK(ZYAN_SUCCESS(
                ZydisSourceGraphEvalLane(graph, node, masks, &result)));
            TASK_CHECK(expect_tag(&ref->vec[reg][lane], &result) == 0);
        }
    }

    for (ZyanU32 cell = 0; cell < region_cells; ++cell)
    {
        ZyanU32 node;
        TASK_CHECK(ZYAN_SUCCESS(
            ZydisSourceGraphGetMemoryNode(graph, state, cell, &node)));
        TASK_CHECK(ZYAN_SUCCESS(
            ZydisSourceGraphEvalLane(graph, node, masks, &result)));
        TASK_CHECK(expect_tag(&ref->mem[cell], &result) == 0);
    }
    return 0;
}

/* Builds a graph once, then re-evaluates it with every concrete mask assignment. */
static int verify_program(const unsigned char* bytes, ZyanUSize length, ZyanU64 base_va,
    ZyanU64 region_base, ZyanU32 region_cells,
    const ZyanU16 (*mask_sets)[REF_MASK_REGS], ZyanUSize set_count)
{
    ZydisSourceGraph* graph = ZYAN_NULL;
    TASK_CHECK(ZYAN_SUCCESS(graph_run_program(&graph, bytes, length, base_va,
        region_base, region_cells)));

    ZyanUSize states = 0;
    TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphGetStateCount(graph, &states)));
    TASK_CHECK(states >= 2u);
    ZyanUSize nodes = 0;
    TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphGetNodeCount(graph, &nodes)));
    TASK_CHECK(nodes > states);

    for (ZyanUSize m = 0; m < set_count; ++m)
    {
        RefState ref;
        ref_init(&ref, region_base, region_cells, mask_sets[m]);
        TASK_CHECK(ZYAN_SUCCESS(ref_run_program(&ref, bytes, length, base_va)));
        TASK_CHECK(compare_final_state(graph, &ref, states - 1u, mask_sets[m],
            region_cells) == 0);
    }

    ZydisSourceGraphDestroy(graph);
    return 0;
}

/* ============================================================================================== */
/* Concrete mask assignments (enumeration is confined to the test reference)                      */
/* ============================================================================================== */

static const ZyanU16 mask_sets[][REF_MASK_REGS] =
{
    { 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000, 0x0000 },
    { 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF, 0xFFFF },
    { 0xAAAA, 0x5555, 0x0F0F, 0xF0F0, 0x00FF, 0xFF00, 0x3333, 0xCCCC },
    { 0x1234, 0xEDCB, 0x0001, 0x8000, 0x007E, 0x7F80, 0x0101, 0x8080 },
    { 0x0001, 0x0003, 0x0007, 0x000F, 0x001F, 0x003F, 0x007F, 0x00FF },
    { 0x8000, 0xC000, 0xE000, 0xF000, 0xF800, 0xFC00, 0xFE00, 0xFF00 },
    /* k0 varies while the other masks stay fixed; vector use of k0 must ignore it. */
    { 0x0000, 0x96A5, 0x3C3C, 0x0FF0, 0x1111, 0x2222, 0x4444, 0x8888 },
    { 0xFFFF, 0x96A5, 0x3C3C, 0x0FF0, 0x1111, 0x2222, 0x4444, 0x8888 }
};
#define MASK_SET_COUNT (sizeof(mask_sets) / sizeof(mask_sets[0]))

/* Verified instruction bytes. */
static const unsigned char bytes_mov_ymm_unmasked[] =
    { 0x62,0x21,0x7e,0x28,0x6f,0xf9 };                 /* vmovdqu32 ymm31,ymm17       */
static const unsigned char bytes_mov_xmm_zero[] =
    { 0x62,0x21,0x7e,0x89,0x6f,0xf9 };                 /* vmovdqu32 xmm31{k1}{z},xmm17*/
static const unsigned char bytes_compress_zmm_self_merge[] =
    { 0x62,0xf2,0x7d,0x49,0x8b,0xd2 };                 /* vpcompressd zmm2{k1},zmm2   */
static const unsigned char bytes_compress_disp32[] =
    { 0x62,0xf2,0x7d,0x49,0x8b,0x14,0x25,0x00,0x40,0x00,0x00 }; /* [0x4000], zmm2, k1 */
static const unsigned char bytes_compress_rax[] =
    { 0x62,0xf2,0x7d,0x49,0x8b,0x10 };                 /* vpcompressd [rax]{k1},zmm2  */
static const unsigned char bytes_add[] = { 0x01,0xc8 };

/* ============================================================================================== */
/* Group MaskDag                                                                                  */
/* ============================================================================================== */

static int case_mask_logic_chain(void)
{
    static const unsigned char program[] =
        "\xc5\xf8\x90\xca"                 /* kmovw k1,k2        */
        "\xc5\xf4\x41\xda"                 /* kandw k3,k1,k2    */
        "\xc5\xf8\x44\xe3"                 /* knotw k4,k3       */
        "\xc4\xe3\xf9\x32\xec\x03"         /* kshiftlw k5,k4,3  */
        "\xc4\xe3\xf9\x30\xec\x02"         /* kshiftrw k6,k5,2  */
        "\xc5\xf4\x45\xda"                 /* korw k7,k1,k2     */
        "\xc5\xf4\x47\xc0";                /* kxorw k0,k1,k0    */

    return verify_program(program, sizeof(program) - 1u, 0x10000, 0x40000, 16,
        mask_sets, MASK_SET_COUNT);
}

static int case_mask_shift_edges(void)
{
    static const unsigned char program[] =
        "\xc4\xe3\xf9\x32\xec\x10"         /* kshiftlw k5,k4,16 -> 0 */
        "\xc4\xe3\xf9\x30\xed\x10";        /* kshiftrw k5,k5,16 -> 0 */
    return verify_program(program, sizeof(program) - 1u, 0x10000, 0x40000, 16,
        mask_sets, MASK_SET_COUNT);
}

static int case_mask_k0_vector_allones(void)
{
    /* Unmasked EVEX vector move: k0 means "all selected" and must not read k0's symbolic bits.
       The two mask sets differing only in k0 therefore have to produce identical lane leaves. */
    ZydisSourceGraph* graph = ZYAN_NULL;
    const ZydisSourceMemoryRegion region = { 0x40000, 64 };
    TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphCreate(&region, 1, ZYAN_NULL, &graph)));
    ZyanUSize consumed = 0;
    TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphAppend(graph, bytes_mov_ymm_unmasked,
        sizeof(bytes_mov_ymm_unmasked), 0x10000, &consumed)));
    TASK_CHECK(consumed == sizeof(bytes_mov_ymm_unmasked));

    ZydisSourceEvalResult a, b;
    for (ZyanU8 lane = 0; lane < 8; ++lane)
    {
        ZyanU32 node;
        TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphGetVectorNode(graph, 1, 31, lane, &node)));
        TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphEvalLane(graph, node, mask_sets[6], &a)));
        TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphEvalLane(graph, node, mask_sets[7], &b)));
        TASK_CHECK(a.is_leaf && b.is_leaf);
        TASK_CHECK(a.leaf_kind == ZYDIS_SRC_NODE_VECTOR_LEAF);
        TASK_CHECK(a.leaf_reg_id == 17 && a.leaf_lane == lane);
        TASK_CHECK(memcmp(&a, &b, sizeof(a)) == 0);
    }
    /* Upper lanes of the 256-bit write are deterministically zero. */
    ZyanU32 hi;
    TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphGetVectorNode(graph, 1, 31, 8, &hi)));
    ZydisSourceNode info;
    TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphGetNode(graph, hi, &info)));
    TASK_CHECK(info.kind == ZYDIS_SRC_NODE_ZERO);
    ZydisSourceGraphDestroy(graph);
    return 0;
}

/* ============================================================================================== */
/* Group LaneRanks                                                                                */
/* ============================================================================================== */

static int case_ranks_compress_expand_512(void)
{
    static const unsigned char program[12] = {
        0x62,0xf2,0x7d,0x49,0x8b,0xd3,             /* vpcompressd zmm3{k1},zmm2   */
        0x62,0xf2,0x7d,0x4b,0x89,0xeb              /* vpexpandd zmm5{k3},zmm3     */
    };
    return verify_program(program, sizeof(program), 0x10000, 0x40000, 16,
        mask_sets, MASK_SET_COUNT);
}

static int case_ranks_self_zeroing(void)
{
    static const unsigned char program[12] = {
        0x62,0xf2,0x7d,0xc9,0x8b,0xd2,             /* vpcompressd zmm2{k1}{z},zmm2*/
        0x62,0xf2,0x7d,0xcb,0x89,0xdb              /* vpexpandd zmm3{k3}{z},zmm3  */
    };
    return verify_program(program, sizeof(program), 0x10000, 0x40000, 16,
        mask_sets, MASK_SET_COUNT);
}

static int case_ranks_narrow_hi_cleared(void)
{
    static const unsigned char program[18] = {
        0x62,0x21,0x7e,0x89,0x6f,0xf9,             /* vmovdqu32 xmm31{k1}{z},xmm17*/
        0x62,0xf2,0x7d,0x8a,0x8b,0xe4,             /* vpcompressd xmm4{k2}{z},xmm4*/
        0x62,0xf2,0x7d,0x0b,0x89,0xeb              /* vpexpandd xmm5{k3},xmm3     */
    };
    return verify_program(program, sizeof(program), 0x10000, 0x40000, 16,
        mask_sets, MASK_SET_COUNT);
}

static int case_ranks_merge_vs_zero(void)
{
    static const unsigned char program[12] = {
        0x62,0xf2,0x7d,0x49,0x8b,0xd2,             /* vpcompressd zmm2{k1},zmm2 (merge) */
        0x62,0xf2,0x7d,0x4b,0x89,0xdb              /* vpexpandd zmm3{k3},zmm3 (merge)   */
    };
    return verify_program(program, sizeof(program), 0x10000, 0x40000, 16,
        mask_sets, MASK_SET_COUNT);
}

static int case_ranks_all_widths(void)
{
    static const unsigned char program[36] = {
        /* 128-bit */
        0x62,0xf2,0x7d,0x8a,0x8b,0xe4,
        0x62,0xf2,0x7d,0x0b,0x89,0xeb,
        /* 256-bit */
        0x62,0xf2,0x7d,0xaa,0x8b,0xe4,
        0x62,0xf2,0x7d,0x2b,0x89,0xeb,
        /* 512-bit */
        0x62,0xf2,0x7d,0x49,0x8b,0xd3,
        0x62,0xf2,0x7d,0x4b,0x89,0xeb
    };
    return verify_program(program, sizeof(program), 0x10000, 0x40000, 16,
        mask_sets, MASK_SET_COUNT);
}

/* ============================================================================================== */
/* Group MemoryVersions                                                                           */
/* ============================================================================================== */

static int case_memory_partial_keep(void)
{
    static const unsigned char program[22] = {
        /* vpcompressd [0x4000]{k1}, zmm2 */
        0x62,0xf2,0x7d,0x49,0x8b,0x14,0x25,0x00,0x40,0x00,0x00,
        /* vpexpandd zmm6{k2}, [0x4000] */
        0x62,0xf2,0x7d,0x4a,0x89,0x34,0x25,0x00,0x40,0x00,0x00
    };
    return verify_program(program, sizeof(program), 0x10000, 0x4000, 20,
        mask_sets, MASK_SET_COUNT);
}

static int case_memory_overlap_offset(void)
{
    static const unsigned char program[22] = {
        /* vpcompressd [0x4000]{k1}, zmm2 */
        0x62,0xf2,0x7d,0x49,0x8b,0x14,0x25,0x00,0x40,0x00,0x00,
        /* vpexpandd zmm6{k2}, [0x4004] (one dword later, overlapping the compact prefix) */
        0x62,0xf2,0x7d,0x4a,0x89,0x34,0x25,0x04,0x40,0x00,0x00
    };
    return verify_program(program, sizeof(program), 0x10000, 0x4000, 24,
        mask_sets, MASK_SET_COUNT);
}

static int case_memory_two_stores_latest_wins(void)
{
    static const unsigned char program[22] = {
        /* two compresses into the same range with different masks (k1, then k2 via zmm3) */
        0x62,0xf2,0x7d,0x49,0x8b,0x14,0x25,0x00,0x40,0x00,0x00,
        0x62,0xf2,0x7d,0x4a,0x8b,0x1c,0x25,0x00,0x40,0x00,0x00
    };
    return verify_program(program, sizeof(program), 0x10000, 0x4000, 20,
        mask_sets, MASK_SET_COUNT);
}

static int case_memory_unsupported_addressing(void)
{
    const ZydisSourceMemoryRegion region = { 0x40000, 64 };
    ZydisSourceGraph* graph = ZYAN_NULL;
    TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphCreate(&region, 1, ZYAN_NULL, &graph)));

    ZyanUSize consumed = 0;
    const ZyanStatus st = ZydisSourceGraphAppend(graph, bytes_compress_rax,
        sizeof(bytes_compress_rax), 0x10000, &consumed);
    TASK_CHECK(st == ZYDIS_STATUS_SRC_ADDRESSING);
    TASK_CHECK(ZydisSourceGraphGetLastOffset(graph) == 0);

    /* Failed append must not have added a state or changed the graph. */
    ZyanUSize states = 0;
    TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphGetStateCount(graph, &states)));
    TASK_CHECK(states == 1u);

    /* A second, valid append still works, proving no truncated state leaked out. */
    TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphAppend(graph, bytes_mov_xmm_zero,
        sizeof(bytes_mov_xmm_zero), 0x10000, &consumed)));
    TASK_CHECK(consumed == sizeof(bytes_mov_xmm_zero));
    TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphGetStateCount(graph, &states)));
    TASK_CHECK(states == 2u);
    ZydisSourceGraphDestroy(graph);
    return 0;
}

static int case_memory_unsupported_mnemonic(void)
{
    const ZydisSourceMemoryRegion region = { 0x40000, 64 };
    ZydisSourceGraph* graph = ZYAN_NULL;
    TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphCreate(&region, 1, ZYAN_NULL, &graph)));
    ZyanUSize consumed = 0;
    const ZyanStatus st = ZydisSourceGraphAppend(graph, bytes_add, sizeof(bytes_add),
        0x10000, &consumed);
    TASK_CHECK(st == ZYDIS_STATUS_SRC_UNSUPPORTED);
    TASK_CHECK(ZydisSourceGraphGetLastOffset(graph) == 0);
    ZyanUSize states = 0;
    TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphGetStateCount(graph, &states)));
    TASK_CHECK(states == 1u);
    ZydisSourceGraphDestroy(graph);
    return 0;
}

static int case_memory_range_and_alignment(void)
{
    /* Misaligned region base. */
    ZydisSourceMemoryRegion bad = { 0x40001, 64 };
    ZydisSourceGraph* graph = ZYAN_NULL;
    TASK_CHECK(ZydisSourceGraphCreate(&bad, 1, ZYAN_NULL, &graph)
        == ZYDIS_STATUS_SRC_MEMORY_RANGE);

    /* Overlapping regions. */
    ZydisSourceMemoryRegion overlap[2] = { { 0x40000, 64 }, { 0x40010, 64 } };
    TASK_CHECK(ZydisSourceGraphCreate(overlap, 2, ZYAN_NULL, &graph)
        == ZYDIS_STATUS_SRC_MEMORY_RANGE);

    /* Valid region, but the access escapes it. */
    const ZydisSourceMemoryRegion small = { 0x40000, 8 };
    TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphCreate(&small, 1, ZYAN_NULL, &graph)));
    ZyanUSize consumed = 0;
    const ZyanStatus st = ZydisSourceGraphAppend(graph, bytes_compress_disp32,
        sizeof(bytes_compress_disp32), 0x10000, &consumed);
    TASK_CHECK(st == ZYDIS_STATUS_SRC_MEMORY_RANGE);
    ZydisSourceGraphDestroy(graph);
    return 0;
}

/* ============================================================================================== */
/* Group Composition                                                                              */
/* ============================================================================================== */

static int case_composition_full_fixture(void)
{
    /* The ten-instruction fixture from compact-inputs.h, including both RIP-relative memory
       forms. The region covers every address those instructions can reach. */
    return verify_program(compact_bytes, sizeof(compact_bytes), 0x1000, 0x2000, 32,
        mask_sets, MASK_SET_COUNT);
}

static int case_composition_mixed_story(void)
{
    static const unsigned char program[] =
        "\xc5\xf8\x90\xca"                                     /* kmovw k1,k2           */
        "\xc5\xf8\x44\xe3"                                     /* knotw k4,k3           */
        "\x62\x21\x7e\x09\x6f\xf9"                             /* vmovdqu32 xmm31{k1},xmm17 (merge) */
        "\x62\xf2\x7d\x8a\x8b\xe4"                             /* vpcompressd xmm4{k2}{z},xmm4 */
        "\x62\xf2\x7d\x49\x8b\x14\x25\x00\x40\x00\x00"     /* vpcompressd [0x4000]{k1},zmm2 (11) */
        "\x62\xf2\x7d\x4a\x89\x34\x25\x04\x40\x00\x00"     /* vpexpandd zmm6{k2},[0x4004] (11) */
        "\x62\xf2\x7d\x0b\x89\xeb";                            /* vpexpandd xmm5{k3},xmm3 (merge) */
    return verify_program(program, sizeof(program) - 1u, 0x10000, 0x4000, 32,
        mask_sets, MASK_SET_COUNT);
}

static int case_composition_repeated_eval_and_versions(void)
{
    const ZydisSourceMemoryRegion region = { 0x4000, 24 * 4u };
    ZydisSourceGraph* graph = ZYAN_NULL;
    TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphCreate(&region, 1, ZYAN_NULL, &graph)));

    ZyanUSize consumed = 0;
    /* First generation: compress with k1. */
    TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphAppend(graph, bytes_compress_disp32,
        sizeof(bytes_compress_disp32), 0x10000, &consumed)));
    /* Second generation: another compress over the same cells. */
    static const unsigned char second[] =
        { 0x62,0xf2,0x7d,0x4a,0x8b,0x1c,0x25,0x00,0x40,0x00,0x00 };
    TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphAppend(graph, second, sizeof(second),
        0x10100, &consumed)));

    ZyanUSize states = 0;
    TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphGetStateCount(graph, &states)));
    TASK_CHECK(states == 3u);

    /* The entry state (state 0) still resolves every cell to its entry memory leaf. */
    ZydisSourceEvalResult result;
    for (ZyanU32 cell = 0; cell < 24; ++cell)
    {
        TASK_CHECK(ZYAN_SUCCESS(
            ZydisSourceGraphEvalMemory(graph, 0, cell, mask_sets[2], &result)));
        TASK_CHECK(result.is_leaf && result.leaf_kind == ZYDIS_SRC_NODE_MEMORY_LEAF);
        TASK_CHECK(result.leaf_cell_id == cell);
    }

    /* Re-evaluate the final state under several masks on the same immutable graph. */
    for (ZyanUSize m = 0; m < MASK_SET_COUNT; ++m)
    {
        RefState ref;
        ref_init(&ref, 0x4000, 24, mask_sets[m]);
        ZyanUSize off = 0;
        TASK_CHECK(ZYAN_SUCCESS(ref_run_program(&ref, bytes_compress_disp32,
            sizeof(bytes_compress_disp32), 0x10000)));
        off = 0; (void)off;
        TASK_CHECK(ZYAN_SUCCESS(ref_run_program(&ref, second, sizeof(second), 0x10100)));
        for (ZyanU32 cell = 0; cell < 24; ++cell)
        {
            TASK_CHECK(ZYAN_SUCCESS(
                ZydisSourceGraphEvalMemory(graph, states - 1u, cell, mask_sets[m], &result)));
            TASK_CHECK(expect_tag(&ref.mem[cell], &result) == 0);
        }
    }
    ZydisSourceGraphDestroy(graph);
    return 0;
}

static int case_composition_node_limit_fails_clean(void)
{
    /* A tiny node budget must fail creation or the first append, never hand back a truncated
       graph. */
    const ZydisSourceMemoryRegion region = { 0x40000, 64 };
    const ZydisSourceLimits limits = { 32u, 64u, 4u };
    ZydisSourceGraph* graph = ZYAN_NULL;
    ZyanStatus st = ZydisSourceGraphCreate(&region, 1, &limits, &graph);
    if (ZYAN_SUCCESS(st))
    {
        ZyanUSize consumed = 0;
        st = ZydisSourceGraphAppend(graph, bytes_mov_xmm_zero,
            sizeof(bytes_mov_xmm_zero), 0x10000, &consumed);
        TASK_CHECK(st == ZYDIS_STATUS_SRC_LIMIT);
        ZyanUSize states = 0;
        TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphGetStateCount(graph, &states)));
        TASK_CHECK(states == 1u);
        ZydisSourceGraphDestroy(graph);
    }
    else
    {
        TASK_CHECK(st == ZYDIS_STATUS_SRC_LIMIT);
    }
    return 0;
}

static int case_composition_graph_structure(void)
{
    /* The graph must retain the symbolic machinery instead of enumerating masks: inspect node
       kinds directly. */
    const ZydisSourceMemoryRegion region = { 0x40000, 64 };
    ZydisSourceGraph* graph = ZYAN_NULL;
    TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphCreate(&region, 1, ZYAN_NULL, &graph)));
    ZyanUSize consumed = 0;
    TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphAppend(graph, bytes_compress_zmm_self_merge,
        sizeof(bytes_compress_zmm_self_merge), 0x10000, &consumed)));

    ZyanUSize total = 0;
    TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphGetNodeCount(graph, &total)));
    ZyanBool has_rank = ZYAN_FALSE, has_rank_eq = ZYAN_FALSE, has_cond = ZYAN_FALSE;
    for (ZyanUSize i = 0; i < total; ++i)
    {
        ZydisSourceNode node;
        TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphGetNode(graph, (ZyanU32)i, &node)));
        if (node.kind == ZYDIS_SRC_NODE_RANK) has_rank = ZYAN_TRUE;
        if (node.kind == ZYDIS_SRC_NODE_RANK_EQ) has_rank_eq = ZYAN_TRUE;
        if (node.kind == ZYDIS_SRC_NODE_COND) has_cond = ZYAN_TRUE;
    }
    TASK_CHECK(has_rank && has_rank_eq && has_cond);

    /* Entry mask leaves are present and distinct per bit. */
    ZydisSourceNode leaf0, leaf1;
    ZyanU32 bit0, bit1;
    TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphGetMaskNode(graph, 0, 1, 0, &bit0)));
    TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphGetMaskNode(graph, 0, 1, 1, &bit1)));
    TASK_CHECK(bit0 != bit1);
    TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphGetNode(graph, bit0, &leaf0)));
    TASK_CHECK(ZYAN_SUCCESS(ZydisSourceGraphGetNode(graph, bit1, &leaf1)));
    TASK_CHECK(leaf0.kind == ZYDIS_SRC_NODE_MASK_LEAF && leaf0.bit == 0);
    TASK_CHECK(leaf1.kind == ZYDIS_SRC_NODE_MASK_LEAF && leaf1.bit == 1);
    ZydisSourceGraphDestroy(graph);
    return 0;
}

/* ============================================================================================== */
/* Registry                                                                                       */
/* ============================================================================================== */

const struct task_case task_cases[] =
{
    /* MaskDag */
    { "MaskDag", "mask_logic_chain",        case_mask_logic_chain },
    { "MaskDag", "mask_shift_edges",        case_mask_shift_edges },
    { "MaskDag", "mask_k0_allones",         case_mask_k0_vector_allones },
    /* LaneRanks */
    { "LaneRanks", "compress_expand_512",   case_ranks_compress_expand_512 },
    { "LaneRanks", "self_zeroing",          case_ranks_self_zeroing },
    { "LaneRanks", "narrow_hi_cleared",     case_ranks_narrow_hi_cleared },
    { "LaneRanks", "merge_keeps_old",       case_ranks_merge_vs_zero },
    { "LaneRanks", "all_widths",            case_ranks_all_widths },
    /* MemoryVersions */
    { "MemoryVersions", "partial_keep",     case_memory_partial_keep },
    { "MemoryVersions", "overlap_offset",   case_memory_overlap_offset },
    { "MemoryVersions", "two_stores",       case_memory_two_stores_latest_wins },
    { "MemoryVersions", "bad_addressing",   case_memory_unsupported_addressing },
    { "MemoryVersions", "bad_mnemonic",     case_memory_unsupported_mnemonic },
    { "MemoryVersions", "range_alignment",  case_memory_range_and_alignment },
    /* Composition */
    { "Composition", "full_fixture",        case_composition_full_fixture },
    { "Composition", "mixed_story",         case_composition_mixed_story },
    { "Composition", "versions_and_eval",   case_composition_repeated_eval_and_versions },
    { "Composition", "limit_fails_clean",   case_composition_node_limit_fails_clean },
    { "Composition", "graph_structure",     case_composition_graph_structure }
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
