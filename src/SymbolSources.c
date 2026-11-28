/***************************************************************************************************

  Zyan Disassembler Library (Zydis)

  Symbolic provenance ("source lifting") extension for straight-line AVX-512 data
  filtering snippets.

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
 * Implementation of the symbolic source-lifting API declared in Zydis/SymbolSources.h.
 *
 * Mask registers are modeled bit-by-bit: every output bit of every K instruction is its own
 * expression node over the 128 symbolic entry mask-bit variables, so no entry-mask combination is
 * ever enumerated. Vector lanes and memory cells are data expressions built from rank (prefix
 * popcount), rank-equality, select and conditional-source nodes. Region versions are chained
 * snapshot nodes; a write snapshot only records the replaced cells and links the previous
 * version, which keeps the graph compact even for large memory regions.
 */

#include <Zydis/SymbolSources.h>
#include <Zydis/Zydis.h>

#include <Zycore/LibC.h>
#include <Zycore/Vector.h>

#include <stdlib.h>
#include <string.h>

/* ============================================================================================== */
/* Internal constants                                                                             */
/* ============================================================================================== */

#define SRC_VECTOR_REGS         32u
#define SRC_MASK_REGS           8u
#define SRC_WORD_BITS           16u
#define SRC_ENTRY_MARKER        0xFFu
#define SRC_NO_REGION           0xFFu

/* ============================================================================================== */
/* Internal types                                                                                 */
/* ============================================================================================== */

typedef struct SrcRegion_
{
    ZyanU64 base;
    ZyanU64 size;
    ZyanU32 cells;
    ZyanU32 cell_offset;     /* global cell id of the first region cell */
    ZyanU32 entry_snapshot;  /* entry version node */
    ZyanU32 cur_snapshot;    /* latest version node */
} SrcRegion;

typedef struct SrcVecState_
{
    ZyanU32 lane[SRC_VECTOR_REGS][ZYDIS_SRC_MAX_LANES];
} SrcVecState;

typedef struct SrcMaskState_
{
    ZyanU32 word[SRC_MASK_REGS];
} SrcMaskState;

struct ZydisSourceGraph_
{
    ZyanVector nodes;                 /* ZydisSourceNode */
    ZyanVector vec_states;            /* SrcVecState */
    ZyanVector mask_states;           /* SrcMaskState */
    ZyanVector region_states;         /* ZyanU32[region_count] snapshot heads per state */

    SrcRegion* regions;
    ZyanU32* leaf_node;               /* memory-leaf node id per global cell */
    ZyanU32 region_count;
    ZyanU32 total_cells;

    ZydisDecoder decoder;

    /* Well-known node ids. */
    ZyanU32 zero_node;
    ZyanU32 const0_node;
    ZyanU32 const1_node;
    ZyanU32 allones_word;

    ZyanU32 node_limit;
    ZyanU32 state_limit;
    ZyanU32 region_limit;

    ZyanU32 state_count;
    ZyanU64 stream_offset;
    ZyanI64 last_offset;
    ZyanU64 current_runtime;
};

/* ============================================================================================== */
/* Small helpers                                                                                  */
/* ============================================================================================== */

static const ZydisSourceNode* src_node(const ZydisSourceGraph* graph, ZyanU32 index)
{
    return (const ZydisSourceNode*)ZyanVectorGet(&graph->nodes, (ZyanUSize)index);
}

static ZyanStatus src_add_node(ZydisSourceGraph* graph, const ZydisSourceNode* node, ZyanU32* id)
{
    ZyanUSize size;
    ZYAN_CHECK(ZyanVectorGetSize(&graph->nodes, &size));
    if (size >= graph->node_limit)
    {
        return ZYDIS_STATUS_SRC_LIMIT;
    }
    ZYAN_CHECK(ZyanVectorPushBack(&graph->nodes, node));
    *id = (ZyanU32)size;
    return ZYAN_STATUS_SUCCESS;
}

static SrcVecState* src_top_vec(ZydisSourceGraph* graph)
{
    return (SrcVecState*)ZyanVectorGetMutable(&graph->vec_states,
        (ZyanUSize)graph->state_count - 1u);
}

static SrcMaskState* src_top_mask(ZydisSourceGraph* graph)
{
    return (SrcMaskState*)ZyanVectorGetMutable(&graph->mask_states,
        (ZyanUSize)graph->state_count - 1u);
}

static ZyanU8 src_reg_id(ZydisRegister reg)
{
    const ZyanI32 id = ZydisRegisterGetId(reg);
    return id < 0 ? 0 : (ZyanU8)id;
}

static ZyanStatus src_make_mask_word(ZydisSourceGraph* graph, const ZyanU32 bits[SRC_WORD_BITS],
    ZyanU32* word_id)
{
    ZydisSourceNode node;
    ZYAN_MEMSET(&node, 0, sizeof(node));
    node.kind = ZYDIS_SRC_NODE_MASK_WORD;
    node.child_count = SRC_WORD_BITS;
    for (ZyanU8 i = 0; i < SRC_WORD_BITS; ++i)
    {
        node.child[i] = bits[i];
    }
    return src_add_node(graph, &node, word_id);
}

static ZyanStatus src_make_vector(ZydisSourceGraph* graph,
    const ZyanU32 lanes[ZYDIS_SRC_MAX_LANES], ZyanU32* vec_id)
{
    ZydisSourceNode node;
    ZYAN_MEMSET(&node, 0, sizeof(node));
    node.kind = ZYDIS_SRC_NODE_VECTOR;
    node.child_count = ZYDIS_SRC_MAX_LANES;
    for (ZyanU8 i = 0; i < ZYDIS_SRC_MAX_LANES; ++i)
    {
        node.child[i] = lanes[i];
    }
    return src_add_node(graph, &node, vec_id);
}

static ZyanStatus src_cond(ZydisSourceGraph* graph, ZyanU32 mask_bit, ZyanU32 on_one,
    ZyanU32 on_zero, ZyanU32* id)
{
    ZydisSourceNode node;
    ZYAN_MEMSET(&node, 0, sizeof(node));
    node.kind = ZYDIS_SRC_NODE_COND;
    node.child_count = 3;
    node.child[0] = mask_bit;
    node.child[1] = on_one;
    node.child[2] = on_zero;
    return src_add_node(graph, &node, id);
}

static ZyanStatus src_rank(ZydisSourceGraph* graph, ZyanU32 word_id, ZyanU8 prefix, ZyanU32* id)
{
    ZydisSourceNode node;
    ZYAN_MEMSET(&node, 0, sizeof(node));
    node.kind = ZYDIS_SRC_NODE_RANK;
    node.child_count = 1;
    node.child[0] = word_id;
    node.lane = prefix;
    return src_add_node(graph, &node, id);
}

static ZyanStatus src_rank_eq(ZydisSourceGraph* graph, ZyanU32 rank_id, ZyanU8 value,
    ZyanU32* id)
{
    ZydisSourceNode node;
    ZYAN_MEMSET(&node, 0, sizeof(node));
    node.kind = ZYDIS_SRC_NODE_RANK_EQ;
    node.child_count = 1;
    node.child[0] = rank_id;
    node.lane = value;
    return src_add_node(graph, &node, id);
}

static ZyanStatus src_select(ZydisSourceGraph* graph, ZyanU32 array_id, ZyanU32 rank_id,
    ZyanU8 region_id, ZyanU32 base_cell, ZyanU32* id)
{
    ZydisSourceNode node;
    ZYAN_MEMSET(&node, 0, sizeof(node));
    node.kind = ZYDIS_SRC_NODE_SELECT;
    node.child_count = 2;
    node.child[0] = array_id;
    node.child[1] = rank_id;
    node.reg_id = region_id;
    node.cell_id = base_cell;
    return src_add_node(graph, &node, id);
}

/* ============================================================================================== */
/* Snapshot handling                                                                              */
/* ============================================================================================== */

/* Walks a snapshot chain and returns the value node stored in a region-relative cell. */
static ZyanU32 src_snapshot_cell(const ZydisSourceGraph* graph, const SrcRegion* region,
    const ZydisSourceNode* snapshot, ZyanU32 region_cell)
{
    for (;;)
    {
        if (snapshot->reg_id == SRC_ENTRY_MARKER)
        {
            if (region->cells <= ZYDIS_SRC_MAX_LANES)
            {
                return snapshot->child[region_cell];
            }
            return graph->leaf_node[region->cell_offset + region_cell];
        }
        const ZyanU32 base = snapshot->cell_id - region->cell_offset;
        const ZyanU32 written = (ZyanU32)snapshot->child_count;
        if (region_cell >= base && region_cell - base < written)
        {
            return snapshot->child[region_cell - base];
        }
        snapshot = src_node(graph, snapshot->parent);
    }
}

static ZyanStatus src_commit_memory_write(ZydisSourceGraph* graph, SrcRegion* region,
    ZyanU32 global_base, ZyanU8 count, const ZyanU32* values)
{
    ZydisSourceNode node;
    ZYAN_MEMSET(&node, 0, sizeof(node));
    node.kind = ZYDIS_SRC_NODE_MEMORY_SNAPSHOT;
    node.child_count = count;
    node.parent = region->cur_snapshot;
    node.reg_id = (ZyanU8)(region - graph->regions);
    node.cell_id = global_base;
    for (ZyanU8 i = 0; i < count; ++i)
    {
        node.child[i] = values[i];
    }
    ZyanU32 id;
    ZYAN_CHECK(src_add_node(graph, &node, &id));
    region->cur_snapshot = id;
    return ZYAN_STATUS_SUCCESS;
}

/* Resolves a constant virtual address and checks that `count` dwords fit inside one region. */
static ZyanStatus src_resolve_region(ZydisSourceGraph* graph,
    const ZydisDecodedInstruction* instr, const ZydisDecodedOperand* memop,
    ZyanU64 runtime_address, ZyanU8 count, SrcRegion** region_out, ZyanU32* global_cell_out)
{
    if (memop->mem.base != ZYDIS_REGISTER_RIP && memop->mem.base != ZYDIS_REGISTER_NONE)
    {
        return ZYDIS_STATUS_SRC_ADDRESSING;
    }
    if (memop->mem.index != ZYDIS_REGISTER_NONE)
    {
        return ZYDIS_STATUS_SRC_ADDRESSING;
    }
    ZyanU64 address;
    ZYAN_CHECK(ZydisCalcAbsoluteAddress(instr, memop, runtime_address, &address));
    if ((address & 3u) != 0)
    {
        return ZYDIS_STATUS_SRC_MEMORY_RANGE;
    }
    for (ZyanU32 r = 0; r < graph->region_count; ++r)
    {
        SrcRegion* region = &graph->regions[r];
        if (address < region->base)
        {
            continue;
        }
        const ZyanU64 offset = address - region->base;
        if (offset >= region->size)
        {
            continue;
        }
        const ZyanU64 region_cell = offset / 4u;
        if (region_cell + (ZyanU64)count > (ZyanU64)region->cells)
        {
            return ZYDIS_STATUS_SRC_MEMORY_RANGE;
        }
        *region_out = region;
        *global_cell_out = region->cell_offset + (ZyanU32)region_cell;
        return ZYAN_STATUS_SUCCESS;
    }
    return ZYDIS_STATUS_SRC_MEMORY_RANGE;
}

/* ============================================================================================== */
/* Construction and destruction                                                                   */
/* ============================================================================================== */

ZyanStatus ZydisSourceGraphCreate(const ZydisSourceMemoryRegion* regions, ZyanUSize region_count,
    const ZydisSourceLimits* limits, ZydisSourceGraph** graph_out)
{
    if (graph_out == ZYAN_NULL || (region_count > 0 && regions == ZYAN_NULL))
    {
        return ZYAN_STATUS_INVALID_ARGUMENT;
    }

    ZyanU32 node_limit = ZYDIS_SRC_DEFAULT_NODE_LIMIT;
    ZyanU32 state_limit = ZYDIS_SRC_DEFAULT_STATE_LIMIT;
    ZyanU32 region_limit = ZYDIS_SRC_DEFAULT_REGION_LIMIT;
    if (limits != ZYAN_NULL)
    {
        if (limits->max_nodes != 0) node_limit = limits->max_nodes;
        if (limits->max_states != 0) state_limit = limits->max_states;
        if (limits->max_regions != 0) region_limit = limits->max_regions;
    }
    if (region_count > region_limit)
    {
        return ZYDIS_STATUS_SRC_LIMIT;
    }

    ZydisSourceGraph* graph = (ZydisSourceGraph*)ZYAN_CALLOC(1u, sizeof(*graph));
    if (graph == ZYAN_NULL)
    {
        return ZYAN_STATUS_NOT_ENOUGH_MEMORY;
    }
    graph->node_limit = node_limit;
    graph->state_limit = state_limit;
    graph->region_limit = region_limit;
    graph->last_offset = -1;

    ZyanStatus status = ZyanVectorInit(&graph->nodes, sizeof(ZydisSourceNode), 256, ZYAN_NULL);
    if (!ZYAN_SUCCESS(status)) goto fail_graph;
    status = ZyanVectorInit(&graph->vec_states, sizeof(SrcVecState), 16, ZYAN_NULL);
    if (!ZYAN_SUCCESS(status)) goto fail_nodes;
    status = ZyanVectorInit(&graph->mask_states, sizeof(SrcMaskState), 16, ZYAN_NULL);
    if (!ZYAN_SUCCESS(status)) goto fail_vec;
    status = ZyanVectorInit(&graph->region_states,
        sizeof(ZyanU32) * (size_t)(region_count > 0 ? region_count : 1u), 16, ZYAN_NULL);
    if (!ZYAN_SUCCESS(status)) goto fail_mask;

    graph->regions = (SrcRegion*)ZYAN_CALLOC((size_t)region_count, sizeof(SrcRegion));
    graph->leaf_node = ZYAN_NULL;
    if (graph->regions == ZYAN_NULL && region_count > 0)
    {
        status = ZYAN_STATUS_NOT_ENOUGH_MEMORY;
        goto fail_rstates;
    }
    graph->region_count = (ZyanU32)region_count;

    /* Validate and index regions. */
    ZyanU32 total_cells = 0;
    for (ZyanU32 i = 0; i < graph->region_count; ++i)
    {
        const ZydisSourceMemoryRegion* in = &regions[i];
        if (in->size == 0 || (in->size % 4u) != 0 || (in->base % 4u) != 0 ||
            in->base + in->size < in->base || in->size / 4u > 0xFFFFFFFFu)
        {
            status = ZYDIS_STATUS_SRC_MEMORY_RANGE;
            goto fail_regions;
        }
        for (ZyanU32 j = 0; j < i; ++j)
        {
            const ZydisSourceMemoryRegion* other = &regions[j];
            if (in->base < other->base + other->size &&
                other->base < in->base + in->size)
            {
                status = ZYDIS_STATUS_SRC_MEMORY_RANGE;
                goto fail_regions;
            }
        }
        graph->regions[i].base = in->base;
        graph->regions[i].size = in->size;
        graph->regions[i].cells = (ZyanU32)(in->size / 4u);
        graph->regions[i].cell_offset = total_cells;
        total_cells += graph->regions[i].cells;
    }
    graph->total_cells = total_cells;
    if (total_cells > 0)
    {
        graph->leaf_node = (ZyanU32*)ZYAN_CALLOC(total_cells, sizeof(ZyanU32));
        if (graph->leaf_node == ZYAN_NULL)
        {
            status = ZYAN_STATUS_NOT_ENOUGH_MEMORY;
            goto fail_regions;
        }
    }

    /* Fixed node budget: invalid + data zero + 2 const bits + vector leaves (32*16) +
       mask leaves (8*16) + 8 entry mask words + all-ones word + memory leaves +
       one entry snapshot per region. */
    const ZyanU32 fixed_nodes = 4u +
        (SRC_VECTOR_REGS * ZYDIS_SRC_MAX_LANES) +
        (SRC_MASK_REGS * SRC_WORD_BITS) + SRC_MASK_REGS + 1u +
        total_cells + graph->region_count;
    if (fixed_nodes > node_limit)
    {
        status = ZYDIS_STATUS_SRC_LIMIT;
        goto fail_regions;
    }

    /* Node 0 is the invalid node. */
    {
        ZydisSourceNode node;
        ZYAN_MEMSET(&node, 0, sizeof(node));
        ZyanU32 dummy;
        status = src_add_node(graph, &node, &dummy);
        if (!ZYAN_SUCCESS(status)) goto fail_regions;
    }

    /* Deterministic data zero. */
    {
        ZydisSourceNode node;
        ZYAN_MEMSET(&node, 0, sizeof(node));
        node.kind = ZYDIS_SRC_NODE_ZERO;
        status = src_add_node(graph, &node, &graph->zero_node);
        if (!ZYAN_SUCCESS(status)) goto fail_regions;
    }
    /* Constant mask bits. */
    for (ZyanU8 c = 0; c < 2u; ++c)
    {
        ZydisSourceNode node;
        ZYAN_MEMSET(&node, 0, sizeof(node));
        node.kind = ZYDIS_SRC_NODE_MASK_CONST;
        node.flags = c;
        status = src_add_node(graph, &node, c ? &graph->const1_node : &graph->const0_node);
        if (!ZYAN_SUCCESS(status)) goto fail_regions;
    }

    /* Entry vector lane leaves. */
    SrcVecState entry_vec;
    for (ZyanU8 reg = 0; reg < SRC_VECTOR_REGS; ++reg)
    {
        for (ZyanU8 lane = 0; lane < ZYDIS_SRC_MAX_LANES; ++lane)
        {
            ZydisSourceNode node;
            ZYAN_MEMSET(&node, 0, sizeof(node));
            node.kind = ZYDIS_SRC_NODE_VECTOR_LEAF;
            node.reg_id = reg;
            node.lane = lane;
            status = src_add_node(graph, &node, &entry_vec.lane[reg][lane]);
            if (!ZYAN_SUCCESS(status)) goto fail_regions;
        }
    }

    /* Entry mask-bit leaves and entry mask words. */
    SrcMaskState entry_mask;
    for (ZyanU8 reg = 0; reg < SRC_MASK_REGS; ++reg)
    {
        ZyanU32 bits[SRC_WORD_BITS];
        for (ZyanU8 bit = 0; bit < SRC_WORD_BITS; ++bit)
        {
            ZydisSourceNode node;
            ZYAN_MEMSET(&node, 0, sizeof(node));
            node.kind = ZYDIS_SRC_NODE_MASK_LEAF;
            node.reg_id = reg;
            node.bit = bit;
            status = src_add_node(graph, &node, &bits[bit]);
            if (!ZYAN_SUCCESS(status)) goto fail_regions;
        }
        status = src_make_mask_word(graph, bits, &entry_mask.word[reg]);
        if (!ZYAN_SUCCESS(status)) goto fail_regions;
    }

    /* All-ones word: vector masking with K0 selects every lane without reading K0's bits. */
    {
        ZyanU32 ones[SRC_WORD_BITS];
        for (ZyanU8 i = 0; i < SRC_WORD_BITS; ++i) ones[i] = graph->const1_node;
        status = src_make_mask_word(graph, ones, &graph->allones_word);
        if (!ZYAN_SUCCESS(status)) goto fail_regions;
    }

    /* Memory leaves and entry snapshots. */
    ZyanU32* entry_heads = (ZyanU32*)ZYAN_CALLOC((size_t)region_count, sizeof(ZyanU32));
    if (entry_heads == ZYAN_NULL && region_count > 0)
    {
        status = ZYAN_STATUS_NOT_ENOUGH_MEMORY;
        goto fail_regions;
    }
    for (ZyanU32 r = 0; r < graph->region_count; ++r)
    {
        SrcRegion* region = &graph->regions[r];

        for (ZyanU32 cell = 0; cell < region->cells; ++cell)
        {
            ZydisSourceNode leaf;
            ZYAN_MEMSET(&leaf, 0, sizeof(leaf));
            leaf.kind = ZYDIS_SRC_NODE_MEMORY_LEAF;
            leaf.cell_id = region->cell_offset + cell;
            ZyanU32 leaf_id;
            status = src_add_node(graph, &leaf, &leaf_id);
            if (!ZYAN_SUCCESS(status))
            {
                ZYAN_FREE(entry_heads);
                goto fail_regions;
            }
            graph->leaf_node[region->cell_offset + cell] = leaf_id;
        }

        ZydisSourceNode snapshot;
        ZYAN_MEMSET(&snapshot, 0, sizeof(snapshot));
        snapshot.kind = ZYDIS_SRC_NODE_MEMORY_SNAPSHOT;
        snapshot.reg_id = SRC_ENTRY_MARKER;
        snapshot.child_count = region->cells <= ZYDIS_SRC_MAX_LANES
            ? (ZyanU8)region->cells : 0u;
        if (region->cells <= ZYDIS_SRC_MAX_LANES)
        {
            for (ZyanU32 cell = 0; cell < region->cells; ++cell)
            {
                snapshot.child[cell] = graph->leaf_node[region->cell_offset + cell];
            }
        }
        ZyanU32 snapshot_id;
        status = src_add_node(graph, &snapshot, &snapshot_id);
        if (!ZYAN_SUCCESS(status))
        {
            ZYAN_FREE(entry_heads);
            goto fail_regions;
        }
        region->entry_snapshot = snapshot_id;
        region->cur_snapshot = snapshot_id;
        entry_heads[r] = snapshot_id;
    }

    status = ZyanVectorPushBack(&graph->vec_states, &entry_vec);
    if (!ZYAN_SUCCESS(status)) { ZYAN_FREE(entry_heads); goto fail_regions; }
    status = ZyanVectorPushBack(&graph->mask_states, &entry_mask);
    if (!ZYAN_SUCCESS(status)) { ZYAN_FREE(entry_heads); goto fail_regions; }
    if (region_count > 0)
    {
        status = ZyanVectorPushBack(&graph->region_states, entry_heads);
    }
    ZYAN_FREE(entry_heads);
    if (!ZYAN_SUCCESS(status)) goto fail_regions;
    graph->state_count = 1u;

    status = ZydisDecoderInit(&graph->decoder, ZYDIS_MACHINE_MODE_LONG_64,
        ZYDIS_STACK_WIDTH_64);
    if (!ZYAN_SUCCESS(status)) goto fail_regions;

    *graph_out = graph;
    return ZYAN_STATUS_SUCCESS;

fail_regions:
    ZYAN_FREE(graph->leaf_node);
    ZYAN_FREE(graph->regions);
fail_rstates:
    ZyanVectorDestroy(&graph->region_states);
fail_mask:
    ZyanVectorDestroy(&graph->mask_states);
fail_vec:
    ZyanVectorDestroy(&graph->vec_states);
fail_nodes:
    ZyanVectorDestroy(&graph->nodes);
fail_graph:
    ZYAN_FREE(graph);
    return status;
}

void ZydisSourceGraphDestroy(ZydisSourceGraph* graph)
{
    if (graph == ZYAN_NULL)
    {
        return;
    }
    ZYAN_FREE(graph->leaf_node);
    ZYAN_FREE(graph->regions);
    ZyanVectorDestroy(&graph->region_states);
    ZyanVectorDestroy(&graph->mask_states);
    ZyanVectorDestroy(&graph->vec_states);
    ZyanVectorDestroy(&graph->nodes);
    ZYAN_FREE(graph);
}

/* ============================================================================================== */
/* Mask instruction handlers                                                                      */
/* ============================================================================================== */

static ZyanStatus src_effective_word(ZydisSourceGraph* graph, ZydisRegister mask_reg,
    ZydisMaskMode mode, ZyanU32* word_id)
{
    if (mode == ZYDIS_MASK_MODE_DISABLED || mask_reg == ZYDIS_REGISTER_K0 ||
        mask_reg == ZYDIS_REGISTER_NONE)
    {
        *word_id = graph->allones_word;
        return ZYAN_STATUS_SUCCESS;
    }
    *word_id = src_top_mask(graph)->word[src_reg_id(mask_reg)];
    return ZYAN_STATUS_SUCCESS;
}

static ZyanStatus src_handle_kmovw(ZydisSourceGraph* graph, const ZydisDecodedInstruction* instr,
    const ZydisDecodedOperand* ops)
{
    if (instr->operand_count != 2 ||
        ops[0].type != ZYDIS_OPERAND_TYPE_REGISTER ||
        ops[1].type != ZYDIS_OPERAND_TYPE_REGISTER)
    {
        return ZYDIS_STATUS_SRC_UNSUPPORTED;
    }
    const ZyanU8 dst = src_reg_id(ops[0].reg.value);
    const ZyanU8 src = src_reg_id(ops[1].reg.value);
    /* A register copy shares the whole source word node; no mask enumeration needed. */
    src_top_mask(graph)->word[dst] = src_top_mask(graph)->word[src];
    return ZYAN_STATUS_SUCCESS;
}

static ZyanStatus src_handle_k_logic(ZydisSourceGraph* graph,
    const ZydisDecodedInstruction* instr, const ZydisDecodedOperand* ops)
{
    if (instr->operand_count < 3 ||
        ops[0].type != ZYDIS_OPERAND_TYPE_REGISTER ||
        ops[1].type != ZYDIS_OPERAND_TYPE_REGISTER ||
        ops[2].type != ZYDIS_OPERAND_TYPE_REGISTER)
    {
        return ZYDIS_STATUS_SRC_UNSUPPORTED;
    }
    const ZyanU8 dst = src_reg_id(ops[0].reg.value);
    const ZyanU32 left = src_top_mask(graph)->word[src_reg_id(ops[1].reg.value)];
    const ZyanU32 right = src_top_mask(graph)->word[src_reg_id(ops[2].reg.value)];

    ZydisSourceNodeKind kind;
    switch (instr->mnemonic)
    {
    case ZYDIS_MNEMONIC_KANDW: kind = ZYDIS_SRC_NODE_MASK_AND; break;
    case ZYDIS_MNEMONIC_KORW:  kind = ZYDIS_SRC_NODE_MASK_OR;  break;
    case ZYDIS_MNEMONIC_KXORW: kind = ZYDIS_SRC_NODE_MASK_XOR; break;
    default: return ZYDIS_STATUS_SRC_UNSUPPORTED;
    }

    ZyanU32 bits[SRC_WORD_BITS];
    for (ZyanU8 i = 0; i < SRC_WORD_BITS; ++i)
    {
        ZydisSourceNode node;
        ZYAN_MEMSET(&node, 0, sizeof(node));
        node.kind = kind;
        node.child_count = 2;
        node.child[0] = src_node(graph, left)->child[i];
        node.child[1] = src_node(graph, right)->child[i];
        ZYAN_CHECK(src_add_node(graph, &node, &bits[i]));
    }
    ZyanU32 word_id;
    ZYAN_CHECK(src_make_mask_word(graph, bits, &word_id));
    src_top_mask(graph)->word[dst] = word_id;
    return ZYAN_STATUS_SUCCESS;
}

static ZyanStatus src_handle_knotw(ZydisSourceGraph* graph, const ZydisDecodedInstruction* instr,
    const ZydisDecodedOperand* ops)
{
    if (instr->operand_count != 2 ||
        ops[0].type != ZYDIS_OPERAND_TYPE_REGISTER ||
        ops[1].type != ZYDIS_OPERAND_TYPE_REGISTER)
    {
        return ZYDIS_STATUS_SRC_UNSUPPORTED;
    }
    const ZyanU8 dst = src_reg_id(ops[0].reg.value);
    const ZyanU32 src_word = src_top_mask(graph)->word[src_reg_id(ops[1].reg.value)];

    ZyanU32 bits[SRC_WORD_BITS];
    for (ZyanU8 i = 0; i < SRC_WORD_BITS; ++i)
    {
        ZydisSourceNode node;
        ZYAN_MEMSET(&node, 0, sizeof(node));
        node.kind = ZYDIS_SRC_NODE_MASK_NOT;
        node.child_count = 1;
        node.child[0] = src_node(graph, src_word)->child[i];
        ZYAN_CHECK(src_add_node(graph, &node, &bits[i]));
    }
    ZyanU32 word_id;
    ZYAN_CHECK(src_make_mask_word(graph, bits, &word_id));
    src_top_mask(graph)->word[dst] = word_id;
    return ZYAN_STATUS_SUCCESS;
}

static ZyanStatus src_handle_kshift(ZydisSourceGraph* graph,
    const ZydisDecodedInstruction* instr, const ZydisDecodedOperand* ops)
{
    if (instr->operand_count != 3 ||
        ops[0].type != ZYDIS_OPERAND_TYPE_REGISTER ||
        ops[1].type != ZYDIS_OPERAND_TYPE_REGISTER ||
        ops[2].type != ZYDIS_OPERAND_TYPE_IMMEDIATE)
    {
        return ZYDIS_STATUS_SRC_UNSUPPORTED;
    }
    const ZyanU8 dst = src_reg_id(ops[0].reg.value);
    const ZyanU32 src_word = src_top_mask(graph)->word[src_reg_id(ops[1].reg.value)];
    const ZyanU8 count = (ZyanU8)(ops[2].imm.value.u & 0xFFu);
    const ZyanBool right = (instr->mnemonic == ZYDIS_MNEMONIC_KSHIFTRW);

    ZyanU32 bits[SRC_WORD_BITS];
    for (ZyanU8 i = 0; i < SRC_WORD_BITS; ++i)
    {
        const ZyanI32 source_index = right ? (ZyanI32)i + (ZyanI32)count
                                          : (ZyanI32)i - (ZyanI32)count;
        if (source_index < 0 || source_index >= (ZyanI32)SRC_WORD_BITS)
        {
            /* Shifted-in positions are constant zero and define the result edges. */
            bits[i] = graph->const0_node;
            continue;
        }
        ZydisSourceNode node;
        ZYAN_MEMSET(&node, 0, sizeof(node));
        node.kind = ZYDIS_SRC_NODE_MASK_SHIFT;
        node.child_count = 1;
        node.child[0] = src_node(graph, src_word)->child[source_index];
        node.shift = count;
        node.flags = right ? 1u : 0u;
        ZYAN_CHECK(src_add_node(graph, &node, &bits[i]));
    }
    ZyanU32 word_id;
    ZYAN_CHECK(src_make_mask_word(graph, bits, &word_id));
    src_top_mask(graph)->word[dst] = word_id;
    return ZYAN_STATUS_SUCCESS;
}

/* ============================================================================================== */
/* Vector instruction handlers                                                                    */
/* ============================================================================================== */

static ZyanStatus src_handle_movdqu32(ZydisSourceGraph* graph,
    const ZydisDecodedInstruction* instr, const ZydisDecodedOperand* ops)
{
    if (instr->operand_count != 3 ||
        ops[0].type != ZYDIS_OPERAND_TYPE_REGISTER ||
        ops[2].type != ZYDIS_OPERAND_TYPE_REGISTER)
    {
        return ZYDIS_STATUS_SRC_UNSUPPORTED;
    }
    const ZyanU8 dst = src_reg_id(ops[0].reg.value);
    const ZyanU8 src = src_reg_id(ops[2].reg.value);
    const ZyanU8 n = (ZyanU8)(instr->avx.vector_length / 32u);
    const ZyanBool zeroing = (instr->avx.mask.mode == ZYDIS_MASK_MODE_ZEROING);
    const ZyanBool unmasked = (instr->avx.mask.mode == ZYDIS_MASK_MODE_DISABLED);

    ZyanU32 word_id;
    ZYAN_CHECK(src_effective_word(graph, instr->avx.mask.reg, instr->avx.mask.mode, &word_id));

    SrcVecState* top = src_top_vec(graph);
    ZyanU32 lanes[ZYDIS_SRC_MAX_LANES];
    for (ZyanU8 i = 0; i < ZYDIS_SRC_MAX_LANES; ++i)
    {
        if (i >= n)
        {
            /* Narrow writes clear the upper lanes of the enclosing ZMM. */
            lanes[i] = graph->zero_node;
            continue;
        }
        const ZyanU32 source = top->lane[src][i];
        if (unmasked)
        {
            lanes[i] = source;
        }
        else
        {
            const ZyanU32 mask_bit = src_node(graph, word_id)->child[i];
            if (zeroing)
            {
                ZYAN_CHECK(src_cond(graph, mask_bit, source, graph->zero_node, &lanes[i]));
            }
            else
            {
                /* Merging reads the old destination version even when dst == src. */
                ZYAN_CHECK(src_cond(graph, mask_bit, source, top->lane[dst][i], &lanes[i]));
            }
        }
    }
    for (ZyanU8 i = 0; i < ZYDIS_SRC_MAX_LANES; ++i)
    {
        top->lane[dst][i] = lanes[i];
    }
    return ZYAN_STATUS_SUCCESS;
}

static ZyanStatus src_handle_compress_reg(ZydisSourceGraph* graph,
    const ZydisDecodedInstruction* instr, const ZydisDecodedOperand* ops)
{
    if (ops[0].type != ZYDIS_OPERAND_TYPE_REGISTER ||
        ops[2].type != ZYDIS_OPERAND_TYPE_REGISTER)
    {
        return ZYDIS_STATUS_SRC_UNSUPPORTED;
    }
    const ZyanU8 dst = src_reg_id(ops[0].reg.value);
    const ZyanU8 src = src_reg_id(ops[2].reg.value);
    const ZyanU8 n = (ZyanU8)(instr->avx.vector_length / 32u);
    const ZyanBool zeroing = (instr->avx.mask.mode == ZYDIS_MASK_MODE_ZEROING);

    ZyanU32 word_id;
    ZYAN_CHECK(src_effective_word(graph, instr->avx.mask.reg, instr->avx.mask.mode, &word_id));

    SrcVecState* top = src_top_vec(graph);

    /* Read full source and old-destination versions before overwriting anything (dst may
       equal src). */
    ZyanU32 src_lanes[ZYDIS_SRC_MAX_LANES];
    ZyanU32 old_dst[ZYDIS_SRC_MAX_LANES];
    for (ZyanU8 i = 0; i < ZYDIS_SRC_MAX_LANES; ++i)
    {
        src_lanes[i] = top->lane[src][i];
        old_dst[i] = top->lane[dst][i];
    }

    ZyanU32 ranks[ZYDIS_SRC_MAX_LANES];
    for (ZyanU8 s = 0; s < n; ++s)
    {
        ZYAN_CHECK(src_rank(graph, word_id, s, &ranks[s]));
    }

    ZyanU32 out[ZYDIS_SRC_MAX_LANES];
    for (ZyanU8 d = 0; d < n; ++d)
    {
        /* Default when no source lane ranks into position d: merge keeps old dst, zero clears. */
        ZyanU32 value = zeroing ? graph->zero_node : old_dst[d];
        for (ZyanI32 s = n - 1; s >= 0; --s)
        {
            ZyanU32 eq;
            ZYAN_CHECK(src_rank_eq(graph, ranks[s], d, &eq));
            /* An inactive lane never occupies a position: require its mask bit as well. */
            ZydisSourceNode route;
            ZYAN_MEMSET(&route, 0, sizeof(route));
            route.kind = ZYDIS_SRC_NODE_MASK_AND;
            route.child_count = 2;
            route.child[0] = src_node(graph, word_id)->child[s];
            route.child[1] = eq;
            ZyanU32 route_id;
            ZYAN_CHECK(src_add_node(graph, &route, &route_id));
            ZYAN_CHECK(src_cond(graph, route_id, src_lanes[s], value, &value));
        }
        out[d] = value;
    }
    for (ZyanU8 i = n; i < ZYDIS_SRC_MAX_LANES; ++i)
    {
        out[i] = graph->zero_node;
    }
    for (ZyanU8 i = 0; i < ZYDIS_SRC_MAX_LANES; ++i)
    {
        top->lane[dst][i] = out[i];
    }
    return ZYAN_STATUS_SUCCESS;
}

static ZyanStatus src_handle_expand_reg(ZydisSourceGraph* graph,
    const ZydisDecodedInstruction* instr, const ZydisDecodedOperand* ops)
{
    if (ops[0].type != ZYDIS_OPERAND_TYPE_REGISTER ||
        ops[2].type != ZYDIS_OPERAND_TYPE_REGISTER)
    {
        return ZYDIS_STATUS_SRC_UNSUPPORTED;
    }
    const ZyanU8 dst = src_reg_id(ops[0].reg.value);
    const ZyanU8 src = src_reg_id(ops[2].reg.value);
    const ZyanU8 n = (ZyanU8)(instr->avx.vector_length / 32u);
    const ZyanBool zeroing = (instr->avx.mask.mode == ZYDIS_MASK_MODE_ZEROING);

    ZyanU32 word_id;
    ZYAN_CHECK(src_effective_word(graph, instr->avx.mask.reg, instr->avx.mask.mode, &word_id));

    SrcVecState* top = src_top_vec(graph);
    ZyanU32 src_lanes[ZYDIS_SRC_MAX_LANES];
    ZyanU32 old_dst[ZYDIS_SRC_MAX_LANES];
    for (ZyanU8 i = 0; i < ZYDIS_SRC_MAX_LANES; ++i)
    {
        src_lanes[i] = top->lane[src][i];
        old_dst[i] = top->lane[dst][i];
    }
    ZyanU32 src_vec;
    ZYAN_CHECK(src_make_vector(graph, src_lanes, &src_vec));

    ZyanU32 out[ZYDIS_SRC_MAX_LANES];
    for (ZyanU8 d = 0; d < n; ++d)
    {
        ZyanU32 rank_id;
        ZYAN_CHECK(src_rank(graph, word_id, d, &rank_id));
        ZyanU32 sel;
        ZYAN_CHECK(src_select(graph, src_vec, rank_id, SRC_NO_REGION, 0, &sel));
        const ZyanU32 mask_bit = src_node(graph, word_id)->child[d];
        if (zeroing)
        {
            ZYAN_CHECK(src_cond(graph, mask_bit, sel, graph->zero_node, &out[d]));
        }
        else
        {
            ZYAN_CHECK(src_cond(graph, mask_bit, sel, old_dst[d], &out[d]));
        }
    }
    for (ZyanU8 i = n; i < ZYDIS_SRC_MAX_LANES; ++i)
    {
        out[i] = graph->zero_node;
    }
    for (ZyanU8 i = 0; i < ZYDIS_SRC_MAX_LANES; ++i)
    {
        top->lane[dst][i] = out[i];
    }
    return ZYAN_STATUS_SUCCESS;
}

/* ============================================================================================== */
/* Memory-form handlers                                                                           */
/* ============================================================================================== */

static ZyanStatus src_handle_compress_mem(ZydisSourceGraph* graph,
    const ZydisDecodedInstruction* instr, const ZydisDecodedOperand* ops)
{
    if (ops[0].type != ZYDIS_OPERAND_TYPE_MEMORY ||
        ops[2].type != ZYDIS_OPERAND_TYPE_REGISTER)
    {
        return ZYDIS_STATUS_SRC_UNSUPPORTED;
    }
    const ZyanU8 src = src_reg_id(ops[2].reg.value);
    const ZyanU8 n = (ZyanU8)(instr->avx.vector_length / 32u);

    SrcRegion* region;
    ZyanU32 global_base;
    ZYAN_CHECK(src_resolve_region(graph, instr, &ops[0], graph->current_runtime, n,
        &region, &global_base));

    ZyanU32 word_id;
    ZYAN_CHECK(src_effective_word(graph, instr->avx.mask.reg, instr->avx.mask.mode, &word_id));

    SrcVecState* top = src_top_vec(graph);
    ZyanU32 src_lanes[ZYDIS_SRC_MAX_LANES];
    for (ZyanU8 i = 0; i < ZYDIS_SRC_MAX_LANES; ++i)
    {
        src_lanes[i] = top->lane[src][i];
    }

    /* Only the compact prefix of popcount(mask) cells is semantically overwritten; cells beyond
       the prefix keep their previous value, which the chained snapshot preserves automatically.
       Destination cell t receives source lane s exactly when rank(s) == t. */
    ZyanU32 ranks[ZYDIS_SRC_MAX_LANES];
    for (ZyanU8 s = 0; s < n; ++s)
    {
        ZYAN_CHECK(src_rank(graph, word_id, s, &ranks[s]));
    }

    ZyanU32 values[ZYDIS_SRC_MAX_LANES];
    for (ZyanU8 t = 0; t < n; ++t)
    {
        /* Cells past the symbolic popcount are never overwritten at runtime, so their default
           expression is the value currently held in that cell, forwarded from the old version. */
        const ZyanU32 region_cell = global_base - region->cell_offset + t;
        ZyanU32 value = src_snapshot_cell(graph, region,
            src_node(graph, region->cur_snapshot), region_cell);
        for (ZyanI32 s = n - 1; s >= 0; --s)
        {
            ZyanU32 eq;
            ZYAN_CHECK(src_rank_eq(graph, ranks[s], t, &eq));
            /* Only a selected lane can land in the compact prefix. */
            ZydisSourceNode route;
            ZYAN_MEMSET(&route, 0, sizeof(route));
            route.kind = ZYDIS_SRC_NODE_MASK_AND;
            route.child_count = 2;
            route.child[0] = src_node(graph, word_id)->child[s];
            route.child[1] = eq;
            ZyanU32 route_id;
            ZYAN_CHECK(src_add_node(graph, &route, &route_id));
            ZYAN_CHECK(src_cond(graph, route_id, src_lanes[s], value, &value));
        }
        values[t] = value;
    }
    return src_commit_memory_write(graph, region, global_base, n, values);
}

static ZyanStatus src_handle_expand_mem(ZydisSourceGraph* graph,
    const ZydisDecodedInstruction* instr, const ZydisDecodedOperand* ops)
{
    if (ops[0].type != ZYDIS_OPERAND_TYPE_REGISTER ||
        ops[2].type != ZYDIS_OPERAND_TYPE_MEMORY)
    {
        return ZYDIS_STATUS_SRC_UNSUPPORTED;
    }
    const ZyanU8 dst = src_reg_id(ops[0].reg.value);
    const ZyanU8 n = (ZyanU8)(instr->avx.vector_length / 32u);
    const ZyanBool zeroing = (instr->avx.mask.mode == ZYDIS_MASK_MODE_ZEROING);

    SrcRegion* region;
    ZyanU32 global_base;
    ZYAN_CHECK(src_resolve_region(graph, instr, &ops[2], graph->current_runtime, n,
        &region, &global_base));

    ZyanU32 word_id;
    ZYAN_CHECK(src_effective_word(graph, instr->avx.mask.reg, instr->avx.mask.mode, &word_id));

    /* Capture the snapshot version current at this instruction: later stores must never leak
       into this load, and overlapping offset loads forward from the latest version. */
    const ZyanU32 snapshot_id = region->cur_snapshot;
    const ZydisSourceNode* snapshot = src_node(graph, snapshot_id);
    if (snapshot->kind != ZYDIS_SRC_NODE_MEMORY_SNAPSHOT)
    {
        return ZYAN_STATUS_INVALID_OPERATION;
    }

    SrcVecState* top = src_top_vec(graph);
    ZyanU32 old_dst[ZYDIS_SRC_MAX_LANES];
    for (ZyanU8 i = 0; i < ZYDIS_SRC_MAX_LANES; ++i)
    {
        old_dst[i] = top->lane[dst][i];
    }

    ZyanU32 out[ZYDIS_SRC_MAX_LANES];
    for (ZyanU8 d = 0; d < n; ++d)
    {
        ZyanU32 rank_id;
        ZYAN_CHECK(src_rank(graph, word_id, d, &rank_id));
        ZyanU32 sel;
        ZYAN_CHECK(src_select(graph, snapshot_id, rank_id,
            (ZyanU8)(region - graph->regions), global_base, &sel));
        const ZyanU32 mask_bit = src_node(graph, word_id)->child[d];
        if (zeroing)
        {
            ZYAN_CHECK(src_cond(graph, mask_bit, sel, graph->zero_node, &out[d]));
        }
        else
        {
            ZYAN_CHECK(src_cond(graph, mask_bit, sel, old_dst[d], &out[d]));
        }
    }
    for (ZyanU8 i = n; i < ZYDIS_SRC_MAX_LANES; ++i)
    {
        out[i] = graph->zero_node;
    }
    for (ZyanU8 i = 0; i < ZYDIS_SRC_MAX_LANES; ++i)
    {
        top->lane[dst][i] = out[i];
    }
    return ZYAN_STATUS_SUCCESS;
}

/* ============================================================================================== */
/* Append entry point                                                                             */
/* ============================================================================================== */

static ZyanBool src_is_supported(ZydisMnemonic mnemonic)
{
    switch (mnemonic)
    {
    case ZYDIS_MNEMONIC_KMOVW:
    case ZYDIS_MNEMONIC_KANDW:
    case ZYDIS_MNEMONIC_KORW:
    case ZYDIS_MNEMONIC_KXORW:
    case ZYDIS_MNEMONIC_KNOTW:
    case ZYDIS_MNEMONIC_KSHIFTLW:
    case ZYDIS_MNEMONIC_KSHIFTRW:
    case ZYDIS_MNEMONIC_VMOVDQU32:
    case ZYDIS_MNEMONIC_VPCOMPRESSD:
    case ZYDIS_MNEMONIC_VPEXPANDD:
        return ZYAN_TRUE;
    default:
        return ZYAN_FALSE;
    }
}

ZyanStatus ZydisSourceGraphAppend(ZydisSourceGraph* graph, const void* buffer, ZyanUSize length,
    ZyanU64 runtime_address, ZyanUSize* consumed)
{
    if (graph == ZYAN_NULL || buffer == ZYAN_NULL || length == 0)
    {
        return ZYAN_STATUS_INVALID_ARGUMENT;
    }

    ZydisDecodedInstruction instr;
    ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
    ZYAN_MEMSET(&instr, 0, sizeof(instr));
    ZYAN_MEMSET(ops, 0, sizeof(ops));

    if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&graph->decoder, buffer, length, &instr, ops)))
    {
        graph->last_offset = (ZyanI64)graph->stream_offset;
        return ZYDIS_STATUS_SRC_UNSUPPORTED;
    }

    if (!src_is_supported(instr.mnemonic))
    {
        graph->last_offset = (ZyanI64)graph->stream_offset;
        return ZYDIS_STATUS_SRC_UNSUPPORTED;
    }

    if (graph->state_count >= graph->state_limit)
    {
        graph->last_offset = (ZyanI64)graph->stream_offset;
        return ZYDIS_STATUS_SRC_LIMIT;
    }

    /* Snapshot everything a failed handler must restore. */
    ZyanUSize nodes_before;
    ZyanVectorGetSize(&graph->nodes, &nodes_before);
    ZyanU32* saved_heads = ZYAN_NULL;
    if (graph->region_count > 0)
    {
        saved_heads = (ZyanU32*)ZYAN_MALLOC(sizeof(ZyanU32) * graph->region_count);
        if (saved_heads == ZYAN_NULL)
        {
            graph->last_offset = (ZyanI64)graph->stream_offset;
            return ZYAN_STATUS_NOT_ENOUGH_MEMORY;
        }
        for (ZyanU32 r = 0; r < graph->region_count; ++r)
        {
            saved_heads[r] = graph->regions[r].cur_snapshot;
        }
    }

    const SrcVecState* prev_vec = (const SrcVecState*)ZyanVectorGet(&graph->vec_states,
        (ZyanUSize)graph->state_count - 1u);
    const SrcMaskState* prev_mask = (const SrcMaskState*)ZyanVectorGet(&graph->mask_states,
        (ZyanUSize)graph->state_count - 1u);
    ZyanStatus status = ZyanVectorPushBack(&graph->vec_states, prev_vec);
    if (ZYAN_SUCCESS(status))
    {
        status = ZyanVectorPushBack(&graph->mask_states, prev_mask);
    }
    if (ZYAN_SUCCESS(status) && graph->region_count > 0)
    {
        status = ZyanVectorPushBack(&graph->region_states, saved_heads);
    }
    if (!ZYAN_SUCCESS(status))
    {
        ZYAN_FREE(saved_heads);
        ZyanVectorResize(&graph->vec_states, (ZyanUSize)graph->state_count);
        ZyanVectorResize(&graph->mask_states, (ZyanUSize)graph->state_count);
        ZyanVectorResize(&graph->nodes, nodes_before);
        graph->last_offset = (ZyanI64)graph->stream_offset;
        return status;
    }
    ++graph->state_count;
    graph->current_runtime = runtime_address;

    switch (instr.mnemonic)
    {
    case ZYDIS_MNEMONIC_KMOVW:
        status = src_handle_kmovw(graph, &instr, ops);
        break;
    case ZYDIS_MNEMONIC_KANDW:
    case ZYDIS_MNEMONIC_KORW:
    case ZYDIS_MNEMONIC_KXORW:
        status = src_handle_k_logic(graph, &instr, ops);
        break;
    case ZYDIS_MNEMONIC_KNOTW:
        status = src_handle_knotw(graph, &instr, ops);
        break;
    case ZYDIS_MNEMONIC_KSHIFTLW:
    case ZYDIS_MNEMONIC_KSHIFTRW:
        status = src_handle_kshift(graph, &instr, ops);
        break;
    case ZYDIS_MNEMONIC_VMOVDQU32:
        status = src_handle_movdqu32(graph, &instr, ops);
        break;
    case ZYDIS_MNEMONIC_VPCOMPRESSD:
        status = (ops[0].type == ZYDIS_OPERAND_TYPE_MEMORY)
            ? src_handle_compress_mem(graph, &instr, ops)
            : src_handle_compress_reg(graph, &instr, ops);
        break;
    case ZYDIS_MNEMONIC_VPEXPANDD:
        status = (ops[2].type == ZYDIS_OPERAND_TYPE_MEMORY)
            ? src_handle_expand_mem(graph, &instr, ops)
            : src_handle_expand_reg(graph, &instr, ops);
        break;
    default:
        status = ZYDIS_STATUS_SRC_UNSUPPORTED;
        break;
    }

    if (!ZYAN_SUCCESS(status))
    {
        /* Full rollback: drop the provisional state, its nodes and any snapshot advances. */
        for (ZyanU32 r = 0; r < graph->region_count; ++r)
        {
            graph->regions[r].cur_snapshot = saved_heads[r];
        }
        ZYAN_FREE(saved_heads);
        --graph->state_count;
        ZyanVectorResize(&graph->region_states, (ZyanUSize)graph->state_count);
        ZyanVectorResize(&graph->vec_states, (ZyanUSize)graph->state_count);
        ZyanVectorResize(&graph->mask_states, (ZyanUSize)graph->state_count);
        ZyanVectorResize(&graph->nodes, nodes_before);
        graph->last_offset = (ZyanI64)graph->stream_offset;
        return status;
    }

    /* Publish the new region snapshot heads in the state just pushed. */
    if (graph->region_count > 0)
    {
        ZyanU32* heads = (ZyanU32*)ZyanVectorGetMutable(&graph->region_states,
            (ZyanUSize)graph->state_count - 1u);
        for (ZyanU32 r = 0; r < graph->region_count; ++r)
        {
            heads[r] = graph->regions[r].cur_snapshot;
        }
    }
    ZYAN_FREE(saved_heads);

    graph->stream_offset += instr.length;
    graph->last_offset = -1;
    if (consumed != ZYAN_NULL)
    {
        *consumed = instr.length;
    }
    return ZYAN_STATUS_SUCCESS;
}

/* ============================================================================================== */
/* Introspection                                                                                  */
/* ============================================================================================== */

ZyanI64 ZydisSourceGraphGetLastOffset(const ZydisSourceGraph* graph)
{
    return graph->last_offset;
}

ZyanStatus ZydisSourceGraphGetNodeCount(const ZydisSourceGraph* graph, ZyanUSize* count)
{
    if (graph == ZYAN_NULL || count == ZYAN_NULL) return ZYAN_STATUS_INVALID_ARGUMENT;
    return ZyanVectorGetSize(&graph->nodes, count);
}

ZyanStatus ZydisSourceGraphGetStateCount(const ZydisSourceGraph* graph, ZyanUSize* count)
{
    if (graph == ZYAN_NULL || count == ZYAN_NULL) return ZYAN_STATUS_INVALID_ARGUMENT;
    *count = graph->state_count;
    return ZYAN_STATUS_SUCCESS;
}

ZyanStatus ZydisSourceGraphGetNode(const ZydisSourceGraph* graph, ZyanU32 index,
    ZydisSourceNode* node_out)
{
    if (graph == ZYAN_NULL || node_out == ZYAN_NULL) return ZYAN_STATUS_INVALID_ARGUMENT;
    ZyanUSize size;
    ZYAN_CHECK(ZyanVectorGetSize(&graph->nodes, &size));
    if (index >= size) return ZYAN_STATUS_OUT_OF_RANGE;
    *node_out = *src_node(graph, index);
    return ZYAN_STATUS_SUCCESS;
}

ZyanStatus ZydisSourceGraphGetMaskNode(const ZydisSourceGraph* graph, ZyanUSize state,
    ZyanU8 reg_id, ZyanU8 bit, ZyanU32* node_index)
{
    if (graph == ZYAN_NULL || node_index == ZYAN_NULL) return ZYAN_STATUS_INVALID_ARGUMENT;
    if (state >= graph->state_count || reg_id >= SRC_MASK_REGS || bit >= SRC_WORD_BITS)
    {
        return ZYAN_STATUS_OUT_OF_RANGE;
    }
    const SrcMaskState* ms = (const SrcMaskState*)ZyanVectorGet(&graph->mask_states, state);
    const ZydisSourceNode* word = src_node(graph, ms->word[reg_id]);
    *node_index = word->child[bit];
    return ZYAN_STATUS_SUCCESS;
}

ZyanStatus ZydisSourceGraphGetVectorNode(const ZydisSourceGraph* graph, ZyanUSize state,
    ZyanU8 reg_id, ZyanU8 lane, ZyanU32* node_index)
{
    if (graph == ZYAN_NULL || node_index == ZYAN_NULL) return ZYAN_STATUS_INVALID_ARGUMENT;
    if (state >= graph->state_count || reg_id >= SRC_VECTOR_REGS ||
        lane >= ZYDIS_SRC_MAX_LANES)
    {
        return ZYAN_STATUS_OUT_OF_RANGE;
    }
    const SrcVecState* vs = (const SrcVecState*)ZyanVectorGet(&graph->vec_states, state);
    *node_index = vs->lane[reg_id][lane];
    return ZYAN_STATUS_SUCCESS;
}

ZyanStatus ZydisSourceGraphMemoryCell(const ZydisSourceGraph* graph, ZyanU64 address,
    ZyanU32* cell_id)
{
    if (graph == ZYAN_NULL || cell_id == ZYAN_NULL) return ZYAN_STATUS_INVALID_ARGUMENT;
    if ((address & 3u) != 0) return ZYDIS_STATUS_SRC_MEMORY_RANGE;
    for (ZyanU32 r = 0; r < graph->region_count; ++r)
    {
        const SrcRegion* region = &graph->regions[r];
        if (address >= region->base && address - region->base < region->size)
        {
            *cell_id = region->cell_offset + (ZyanU32)((address - region->base) / 4u);
            return ZYAN_STATUS_SUCCESS;
        }
    }
    return ZYDIS_STATUS_SRC_MEMORY_RANGE;
}

ZyanStatus ZydisSourceGraphGetMemoryNode(const ZydisSourceGraph* graph, ZyanUSize state,
    ZyanU32 cell_id, ZyanU32* node_index)
{
    if (graph == ZYAN_NULL || node_index == ZYAN_NULL) return ZYAN_STATUS_INVALID_ARGUMENT;
    if (state >= graph->state_count || cell_id >= graph->total_cells)
    {
        return ZYAN_STATUS_OUT_OF_RANGE;
    }
    const SrcRegion* region = ZYAN_NULL;
    ZyanU32 region_cell = 0;
    for (ZyanU32 r = 0; r < graph->region_count; ++r)
    {
        const SrcRegion* cur = &graph->regions[r];
        if (cell_id >= cur->cell_offset && cell_id - cur->cell_offset < cur->cells)
        {
            region = cur;
            region_cell = cell_id - cur->cell_offset;
            break;
        }
    }
    if (region == ZYAN_NULL) return ZYAN_STATUS_OUT_OF_RANGE;

    const ZyanU32* heads = (const ZyanU32*)ZyanVectorGet(&graph->region_states, state);
    const ZydisSourceNode* snapshot =
        src_node(graph, heads[(ZyanUSize)(region - graph->regions)]);
    *node_index = src_snapshot_cell(graph, region, snapshot, region_cell);
    return ZYAN_STATUS_SUCCESS;
}

/* ============================================================================================== */
/* Evaluation                                                                                     */
/* ============================================================================================== */

typedef struct SrcEval_
{
    const ZydisSourceGraph* graph;
    const ZyanU16* masks;
    ZyanU8* bit_memo;       /* 0xFF = uncomputed */
} SrcEval;

static ZyanStatus src_eval_bit(SrcEval* eval, ZyanU32 id, ZyanU8* out);

static ZyanStatus src_eval_rank(SrcEval* eval, const ZydisSourceNode* rank_node, ZyanU8* out)
{
    const ZydisSourceNode* word = src_node(eval->graph, rank_node->child[0]);
    ZyanU8 count = 0;
    for (ZyanU8 i = 0; i < rank_node->lane; ++i)
    {
        ZyanU8 bit;
        ZYAN_CHECK(src_eval_bit(eval, word->child[i], &bit));
        count += bit;
    }
    *out = count;
    return ZYAN_STATUS_SUCCESS;
}

static ZyanStatus src_eval_bit(SrcEval* eval, ZyanU32 id, ZyanU8* out)
{
    if (eval->bit_memo[id] != 0xFFu)
    {
        *out = eval->bit_memo[id];
        return ZYAN_STATUS_SUCCESS;
    }
    const ZydisSourceNode* node = src_node(eval->graph, id);
    ZyanU8 value = 0;
    switch (node->kind)
    {
    case ZYDIS_SRC_NODE_MASK_LEAF:
        value = (ZyanU8)((eval->masks[node->reg_id] >> node->bit) & 1u);
        break;
    case ZYDIS_SRC_NODE_MASK_CONST:
        value = node->flags;
        break;
    case ZYDIS_SRC_NODE_MASK_AND:
    case ZYDIS_SRC_NODE_MASK_OR:
    case ZYDIS_SRC_NODE_MASK_XOR:
    {
        ZyanU8 a, b;
        ZYAN_CHECK(src_eval_bit(eval, node->child[0], &a));
        ZYAN_CHECK(src_eval_bit(eval, node->child[1], &b));
        value = (node->kind == ZYDIS_SRC_NODE_MASK_AND) ? (ZyanU8)(a & b)
              : (node->kind == ZYDIS_SRC_NODE_MASK_OR)  ? (ZyanU8)(a | b)
              : (ZyanU8)(a ^ b);
        break;
    }
    case ZYDIS_SRC_NODE_MASK_NOT:
        ZYAN_CHECK(src_eval_bit(eval, node->child[0], &value));
        value = (ZyanU8)(value ^ 1u);
        break;
    case ZYDIS_SRC_NODE_MASK_SHIFT:
        /* The shift routing is baked into the per-output node and its source child. */
        ZYAN_CHECK(src_eval_bit(eval, node->child[0], &value));
        break;
    case ZYDIS_SRC_NODE_RANK_EQ:
    {
        ZyanU8 rank;
        ZYAN_CHECK(src_eval_rank(eval, src_node(eval->graph, node->child[0]), &rank));
        value = (rank == node->lane) ? 1u : 0u;
        break;
    }
    default:
        return ZYAN_STATUS_INVALID_OPERATION;
    }
    eval->bit_memo[id] = value;
    *out = value;
    return ZYAN_STATUS_SUCCESS;
}

static ZyanStatus src_eval_data(SrcEval* eval, ZyanU32 id, ZydisSourceEvalResult* out);

static ZyanStatus src_eval_select(SrcEval* eval, const ZydisSourceNode* select,
    ZydisSourceEvalResult* out)
{
    ZyanU8 rank;
    const ZydisSourceNode* rank_node = src_node(eval->graph, select->child[1]);
    ZYAN_CHECK(src_eval_rank(eval, rank_node, &rank));

    const ZydisSourceNode* array = src_node(eval->graph, select->child[0]);
    ZyanU32 value_id;
    if (array->kind == ZYDIS_SRC_NODE_MEMORY_SNAPSHOT)
    {
        const ZydisSourceGraph* graph = eval->graph;
        const ZyanU8 region_id = select->reg_id;
        if (region_id >= graph->region_count)
        {
            return ZYAN_STATUS_INVALID_OPERATION;
        }
        const SrcRegion* region = &graph->regions[region_id];
        const ZyanU32 region_cell = select->cell_id - region->cell_offset + rank;
        if (region_cell >= region->cells)
        {
            return ZYAN_STATUS_OUT_OF_RANGE;
        }
        /* Walk the snapshot captured when the select node was built, never a later head. */
        value_id = src_snapshot_cell(graph, region, array, region_cell);
    }
    else
    {
        if (rank >= array->child_count)
        {
            return ZYAN_STATUS_OUT_OF_RANGE;
        }
        value_id = array->child[rank];
    }
    return src_eval_data(eval, value_id, out);
}

static ZyanStatus src_eval_data(SrcEval* eval, ZyanU32 id, ZydisSourceEvalResult* out)
{
    const ZydisSourceNode* node = src_node(eval->graph, id);
    switch (node->kind)
    {
    case ZYDIS_SRC_NODE_ZERO:
        ZYAN_MEMSET(out, 0, sizeof(*out));
        out->is_zero = ZYAN_TRUE;
        return ZYAN_STATUS_SUCCESS;
    case ZYDIS_SRC_NODE_VECTOR_LEAF:
        ZYAN_MEMSET(out, 0, sizeof(*out));
        out->is_leaf = ZYAN_TRUE;
        out->leaf_kind = ZYDIS_SRC_NODE_VECTOR_LEAF;
        out->leaf_reg_id = node->reg_id;
        out->leaf_lane = node->lane;
        return ZYAN_STATUS_SUCCESS;
    case ZYDIS_SRC_NODE_MEMORY_LEAF:
        ZYAN_MEMSET(out, 0, sizeof(*out));
        out->is_leaf = ZYAN_TRUE;
        out->leaf_kind = ZYDIS_SRC_NODE_MEMORY_LEAF;
        out->leaf_cell_id = node->cell_id;
        return ZYAN_STATUS_SUCCESS;
    case ZYDIS_SRC_NODE_COND:
    {
        ZyanU8 bit;
        ZYAN_CHECK(src_eval_bit(eval, node->child[0], &bit));
        return src_eval_data(eval, node->child[bit ? 1 : 2], out);
    }
    case ZYDIS_SRC_NODE_SELECT:
        return src_eval_select(eval, node, out);
    default:
        return ZYAN_STATUS_INVALID_OPERATION;
    }
}

static ZyanStatus src_prepare_eval(const ZydisSourceGraph* graph,
    const ZyanU16 entry_masks[ZYDIS_SRC_MASK_REGISTERS], SrcEval* eval, ZyanU8** storage)
{
    if (graph == ZYAN_NULL || entry_masks == ZYAN_NULL) return ZYAN_STATUS_INVALID_ARGUMENT;
    ZyanUSize count;
    ZYAN_CHECK(ZyanVectorGetSize(&graph->nodes, &count));
    *storage = (ZyanU8*)malloc((size_t)count);
    if (*storage == ZYAN_NULL) return ZYAN_STATUS_NOT_ENOUGH_MEMORY;
    memset(*storage, 0xFF, (size_t)count);
    eval->graph = graph;
    eval->masks = entry_masks;
    eval->bit_memo = *storage;
    return ZYAN_STATUS_SUCCESS;
}

ZyanStatus ZydisSourceGraphEvalMask(const ZydisSourceGraph* graph, ZyanU32 node_index,
    const ZyanU16 entry_masks[ZYDIS_SRC_MASK_REGISTERS], ZyanU8* value)
{
    if (value == ZYAN_NULL) return ZYAN_STATUS_INVALID_ARGUMENT;
    ZyanU8* storage;
    SrcEval eval;
    ZYAN_CHECK(src_prepare_eval(graph, entry_masks, &eval, &storage));
    const ZyanStatus status = src_eval_bit(&eval, node_index, value);
    free(storage);
    return status;
}

ZyanStatus ZydisSourceGraphEvalLane(const ZydisSourceGraph* graph, ZyanU32 node_index,
    const ZyanU16 entry_masks[ZYDIS_SRC_MASK_REGISTERS], ZydisSourceEvalResult* result)
{
    if (result == ZYAN_NULL) return ZYAN_STATUS_INVALID_ARGUMENT;
    ZyanU8* storage;
    SrcEval eval;
    ZYAN_CHECK(src_prepare_eval(graph, entry_masks, &eval, &storage));
    const ZyanStatus status = src_eval_data(&eval, node_index, result);
    free(storage);
    return status;
}

ZyanStatus ZydisSourceGraphEvalMemory(const ZydisSourceGraph* graph, ZyanUSize state,
    ZyanU32 cell_id, const ZyanU16 entry_masks[ZYDIS_SRC_MASK_REGISTERS],
    ZydisSourceEvalResult* result)
{
    ZyanU32 node;
    ZYAN_CHECK(ZydisSourceGraphGetMemoryNode(graph, state, cell_id, &node));
    return ZydisSourceGraphEvalLane(graph, node, entry_masks, result);
}
