/***************************************************************************************************

  Zyan Disassembler Library (Zydis)

  Example for the symbolic source-lifting API (Zydis/SymbolSources.h).

  Builds one provenance graph for a short straight-line AVX-512 compaction snippet and then
  re-evaluates the same immutable graph with two different entry-mask assignments, printing
  where every lane of the final vector register comes from. No machine code is executed and no
  host memory is dereferenced.

***************************************************************************************************/

#include <Zydis/SymbolSources.h>

#include <stdio.h>

/* kmovw k1,k2 ; vpcompressd zmm3{k1},zmm2 ; vpexpandd zmm5{k3}{z},zmm3 */
static const unsigned char program[] =
{
    0xc5, 0xf8, 0x90, 0xca,                         /* kmovw k1,k2              */
    0x62, 0xf2, 0x7d, 0x49, 0x8b, 0xd3,             /* vpcompressd zmm3{k1},zmm2*/
    0x62, 0xf2, 0x7d, 0xcb, 0x89, 0xeb              /* vpexpandd zmm5{k3}{z},zmm3*/
};

static void print_origin(unsigned lane, const ZydisSourceEvalResult* result)
{
    printf("  zmm5 lane %2u: ", lane);
    if (result->is_zero)
    {
        printf("deterministic zero\n");
    }
    else if (result->is_leaf &&
             result->leaf_kind == ZYDIS_SRC_NODE_VECTOR_LEAF)
    {
        printf("entry zmm%u lane %u\n", result->leaf_reg_id, result->leaf_lane);
    }
    else if (result->is_leaf &&
             result->leaf_kind == ZYDIS_SRC_NODE_MEMORY_LEAF)
    {
        printf("entry memory cell %u\n", result->leaf_cell_id);
    }
    else
    {
        printf("compound expression (not a single leaf and not zero)\n");
    }
}

int main(void)
{
    ZydisSourceGraph* graph = ZYAN_NULL;

    /* Register-only snippet: no memory regions are required. */
    ZyanStatus status = ZydisSourceGraphCreate(ZYAN_NULL, 0, ZYAN_NULL, &graph);
    if (!ZYAN_SUCCESS(status))
    {
        fprintf(stderr, "ZydisSourceGraphCreate failed: 0x%08x\n", (unsigned)status);
        return 1;
    }

    ZyanUSize offset = 0;
    while (offset < sizeof(program))
    {
        ZyanUSize consumed = 0;
        status = ZydisSourceGraphAppend(graph, program + offset, sizeof(program) - offset,
            0x10000u + offset, &consumed);
        if (!ZYAN_SUCCESS(status))
        {
            fprintf(stderr, "ZydisSourceGraphAppend failed: 0x%08x at byte offset %lld\n",
                (unsigned)status, (long long)ZydisSourceGraphGetLastOffset(graph));
            ZydisSourceGraphDestroy(graph);
            return 1;
        }
        offset += consumed;
    }

    ZyanUSize states = 0;
    ZydisSourceGraphGetStateCount(graph, &states);
    const ZyanUSize final_state = states - 1u;

    /* The same graph is evaluated repeatedly; masks stay symbolic until this point. */
    const ZyanU16 assignments[][ZYDIS_SRC_MASK_REGISTERS] =
    {
        { 0x0000, 0x0000, 0x0000, 0x0000, 0, 0, 0, 0 },   /* k1.. = 0            */
        { 0x0000, 0x96A5, 0x0000, 0x00FF, 0, 0, 0, 0 }    /* k1=k2=0x96A5, k3=0xFF*/
    };

    for (ZyanUSize a = 0; a < sizeof(assignments) / sizeof(assignments[0]); ++a)
    {
        printf("assignment %zu: k1=0x%04x k3=0x%04x\n", a,
            assignments[a][1], assignments[a][3]);
        for (unsigned lane = 0; lane < 8u; ++lane)
        {
            ZyanU32 node = 0;
            if (!ZYAN_SUCCESS(ZydisSourceGraphGetVectorNode(graph, final_state,
                /*reg*/ 5, (ZyanU8)lane, &node)))
            {
                break;
            }
            ZydisSourceEvalResult result;
            if (!ZYAN_SUCCESS(ZydisSourceGraphEvalLane(graph, node, assignments[a], &result)))
            {
                fprintf(stderr, "evaluation failed\n");
                ZydisSourceGraphDestroy(graph);
                return 1;
            }
            print_origin(lane, &result);
        }
    }

    ZydisSourceGraphDestroy(graph);
    return 0;
}
