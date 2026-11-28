/*
 * Copyright (c) 2020 Bitdefender
 * SPDX-License-Identifier: Apache-2.0
 */
//
// Dynamic instruction graph builder.
//
// The emulator calls the hooks declared in include/bdshemu_graph.h. All storage here belongs to the caller-facing
// SHEMU_GRAPH object: growing arrays, per-node copies of the instruction bytes, per-edge counters, and one
// termination record. No input buffer or emulation context is referenced after ShemuEmulateGraph returns.
//

#include "../inc/bdshemu.h"
#include "../bddisasm/include/bddisasm_crt.h"
#include "include/bdshemu_common.h"

#include <stdlib.h>

//
// ShemuGraphBytesEqual - compare two instruction byte sequences.
//
static ND_BOOL
ShemuGraphBytesEqual(
    const ND_UINT8 *Left,
    const ND_UINT8 *Right,
    ND_UINT32 Length
    )
{
    for (ND_UINT32 index = 0; index < Length; index++)
    {
        if (Left[index] != Right[index])
        {
            return ND_FALSE;
        }
    }

    return ND_TRUE;
}

#define SHEMU_GRAPH_MIN_CAPACITY        16

// Sentinel for ShemuGraphFindEdge. Not exported.
#define SHEMU_GRAPH_EDGE_NOT_FOUND      ((ND_UINT64)~(ND_UINT64)0)

//
// Builder state. Mirrors SHEMU_GRAPH exactly, but is private to bdshemu.
//
struct _SHEMU_GRAPH
{
    SHEMU_GRAPH_NODE        *Nodes;
    ND_UINT64               NodeCount;
    ND_UINT64               NodeCapacity;

    SHEMU_GRAPH_EDGE        *Edges;
    ND_UINT64               EdgeCount;
    ND_UINT64               EdgeCapacity;

    SHEMU_GRAPH_TERMINATION Termination;

    // Emulation options in effect for the run (informational; includes the forced direct-mapped self-write
    // bypass). Never used to change behavior.
    ND_UINT64               Options;

    // Index of the last successfully executed node, or -1. When set, the next successful instruction emits an edge
    // from it, using the edge kind supplied by the emulator.
    ND_SINT64               PendingSource;

    // Edge kind to use for the pending edge, recorded together with the source node.
    ND_UINT32               PendingEdgeKind;
};


//
// ShemuGraphGrow - double an array capacity, keeping the existing content.
//
static ND_BOOL
ShemuGraphGrow(
    void **Array,
    ND_UINT64 *Capacity,
    ND_SIZET ElementSize
    )
{
    ND_UINT64 newCapacity = (*Capacity == 0) ? SHEMU_GRAPH_MIN_CAPACITY : (*Capacity) * 2;
    void *newArray;

    // Overflow guards; also make sure the new capacity can be represented as ND_SIZET.
    if (newCapacity < *Capacity || (ND_UINT64)(ND_SIZET)newCapacity != newCapacity ||
        newCapacity > (ND_UINT64)(~(ND_SIZET)0) / ElementSize)
    {
        return ND_FALSE;
    }

    newArray = realloc(*Array, (ND_SIZET)(newCapacity * ElementSize));
    if (ND_NULL == newArray)
    {
        return ND_FALSE;
    }

    *Array = newArray;
    *Capacity = newCapacity;

    return ND_TRUE;
}


//
// ShemuGraphBuilderCreate
//
void *
ShemuGraphBuilderCreate(
    void
    )
{
    PSHEMU_GRAPH graph = (PSHEMU_GRAPH)calloc(1, sizeof(*graph));

    if (ND_NULL == graph)
    {
        return ND_NULL;
    }

    graph->PendingSource = -1;

    return graph;
}


//
// ShemuGraphBuilderFree
//
void
ShemuGraphBuilderFree(
    void *Builder
    )
{
    PSHEMU_GRAPH graph = (PSHEMU_GRAPH)Builder;

    if (ND_NULL == graph)
    {
        return;
    }

    free(graph->Edges);
    free(graph->Nodes);
    free(graph);
}


//
// ShemuGraphBuilderFinish - detach the storage from the builder and hand it over to the caller.
//
PSHEMU_GRAPH
ShemuGraphBuilderFinish(
    void *Builder
    )
{
    PSHEMU_GRAPH graph = (PSHEMU_GRAPH)Builder;

    if (ND_NULL == graph)
    {
        return ND_NULL;
    }

    graph->PendingSource = -1;

    return graph;
}


//
// ShemuGraphBuilderSetOptions
//
void
ShemuGraphBuilderSetOptions(
    void *Builder,
    ND_UINT64 Options
    )
{
    PSHEMU_GRAPH graph = (PSHEMU_GRAPH)Builder;

    if (ND_NULL != graph)
    {
        graph->Options = Options;
    }
}


//
// ShemuGraphFindNode - locate an existing node with exactly the same identity.
//
static ND_SINT64
ShemuGraphFindNode(
    const SHEMU_GRAPH *Graph,
    ND_UINT64 Rip,
    ND_UINT32 Length,
    const ND_UINT8 *Bytes
    )
{
    for (ND_UINT64 index = 0; index < Graph->NodeCount; index++)
    {
        const SHEMU_GRAPH_NODE *node = &Graph->Nodes[index];

        if (node->Rip == Rip && node->Length == Length &&
            ShemuGraphBytesEqual(node->InstructionBytes, Bytes, Length))
        {
            return (ND_SINT64)index;
        }
    }

    return -1;
}


//
// ShemuGraphFindEdge - locate an edge between two nodes with the same kind.
//
static ND_UINT64
ShemuGraphFindEdge(
    const SHEMU_GRAPH *Graph,
    ND_UINT64 Source,
    ND_UINT64 Target,
    ND_UINT32 Kind
    )
{
    for (ND_UINT64 index = 0; index < Graph->EdgeCount; index++)
    {
        const SHEMU_GRAPH_EDGE *edge = &Graph->Edges[index];

        if (edge->Source == Source && edge->Target == Target && edge->Kind == Kind)
        {
            return index;
        }
    }

    return SHEMU_GRAPH_EDGE_NOT_FOUND;
}


// Sentinel for ShemuGraphFindEdge. Not exported.
#define SHEMU_GRAPH_EDGE_NOT_FOUND      ((ND_UINT64)~(ND_UINT64)0)


//
// ShemuGraphRecordInstruction
//
ND_BOOL
ShemuGraphRecordInstruction(
    void *Builder,
    ND_UINT64 Rip,
    const INSTRUX *Instrux,
    ND_UINT32 Transfer,
    ND_UINT32 EdgeKind
    )
{
    PSHEMU_GRAPH graph = (PSHEMU_GRAPH)Builder;
    SHEMU_GRAPH_NODE *node;
    ND_SINT64 nodeIndex;
    ND_UINT32 length;

    if (ND_NULL == graph || ND_NULL == Instrux)
    {
        return ND_FALSE;
    }

    length = Instrux->Length;
    if (length == 0 || length > ND_MAX_INSTRUCTION_LENGTH)
    {
        return ND_FALSE;
    }

    nodeIndex = ShemuGraphFindNode(graph, Rip, length, Instrux->InstructionBytes);
    if (nodeIndex < 0)
    {
        if (graph->NodeCount >= graph->NodeCapacity &&
            !ShemuGraphGrow((void **)&graph->Nodes, &graph->NodeCapacity, sizeof(*graph->Nodes)))
        {
            return ND_FALSE;
        }

        node = &graph->Nodes[graph->NodeCount];
        nd_memzero(node, sizeof(*node));
        node->Rip = Rip;
        node->Length = length;
        node->Transfer = Transfer;
        node->ExecutionCount = 1;
        shemu_memcpy(node->InstructionBytes, Instrux->InstructionBytes, length);

        nodeIndex = (ND_SINT64)graph->NodeCount;
        graph->NodeCount++;
    }
    else
    {
        graph->Nodes[nodeIndex].ExecutionCount++;
    }

    // Emit the edge from the previous successfully executed instruction, if any.
    if (graph->PendingSource >= 0)
    {
        ND_UINT64 edgeIndex = ShemuGraphFindEdge(graph, (ND_UINT64)graph->PendingSource,
                                                 (ND_UINT64)nodeIndex, graph->PendingEdgeKind);

        if (edgeIndex == SHEMU_GRAPH_EDGE_NOT_FOUND)
        {
            if (graph->EdgeCount >= graph->EdgeCapacity &&
                !ShemuGraphGrow((void **)&graph->Edges, &graph->EdgeCapacity, sizeof(*graph->Edges)))
            {
                return ND_FALSE;
            }

            edgeIndex = graph->EdgeCount;
            nd_memzero(&graph->Edges[edgeIndex], sizeof(graph->Edges[edgeIndex]));
            graph->Edges[edgeIndex].Source = (ND_UINT64)graph->PendingSource;
            graph->Edges[edgeIndex].Target = (ND_UINT64)nodeIndex;
            graph->Edges[edgeIndex].Kind = graph->PendingEdgeKind;
            graph->Edges[edgeIndex].Count = 1;
            graph->EdgeCount++;
        }
        else
        {
            graph->Edges[edgeIndex].Count++;
        }
    }

    graph->PendingSource = nodeIndex;
    graph->PendingEdgeKind = EdgeKind;

    return ND_TRUE;
}


//
// ShemuGraphRecordTermination
//
void
ShemuGraphRecordTermination(
    void *Builder,
    ND_UINT64 AttemptedRip,
    SHEMU_STATUS Status,
    ND_UINT32 Reason,
    ND_UINT64 LastSuccessNextRip
    )
{
    PSHEMU_GRAPH graph = (PSHEMU_GRAPH)Builder;

    if (ND_NULL == graph)
    {
        return;
    }

    // Keep the first termination only. A subsequent instruction-limit record would otherwise overwrite the real
    // reason with a less informative one.
    if (graph->Termination.Present)
    {
        return;
    }

    graph->Termination.Present = ND_TRUE;
    graph->Termination.AttemptedRip = AttemptedRip;
    graph->Termination.Status = Status;
    graph->Termination.Reason = Reason;
    graph->Termination.LastSuccessNextRip = LastSuccessNextRip;

    // No edge may point out of a node which did not complete.
    graph->PendingSource = -1;
}


//
// ShemuGraphHasTermination
//
ND_BOOL
ShemuGraphHasTermination(
    void *Builder
    )
{
    PSHEMU_GRAPH graph = (PSHEMU_GRAPH)Builder;

    return (ND_NULL != graph) && graph->Termination.Present;
}


//
// Public query helpers.
//
ND_UINT64
ShemuGraphNodeCount(
    const SHEMU_GRAPH *Graph
    )
{
    return (ND_NULL == Graph) ? 0 : Graph->NodeCount;
}


ND_UINT64
ShemuGraphEdgeCount(
    const SHEMU_GRAPH *Graph
    )
{
    return (ND_NULL == Graph) ? 0 : Graph->EdgeCount;
}


const SHEMU_GRAPH_NODE *
ShemuGraphGetNode(
    const SHEMU_GRAPH *Graph,
    ND_UINT64 Index
    )
{
    if (ND_NULL == Graph || Index >= Graph->NodeCount)
    {
        return ND_NULL;
    }

    return &Graph->Nodes[Index];
}


const SHEMU_GRAPH_EDGE *
ShemuGraphGetEdge(
    const SHEMU_GRAPH *Graph,
    ND_UINT64 Index
    )
{
    if (ND_NULL == Graph || Index >= Graph->EdgeCount)
    {
        return ND_NULL;
    }

    return &Graph->Edges[Index];
}


const SHEMU_GRAPH_TERMINATION *
ShemuGraphGetTermination(
    const SHEMU_GRAPH *Graph
    )
{
    if (ND_NULL == Graph)
    {
        return ND_NULL;
    }

    return &Graph->Termination;
}


ND_UINT64
ShemuGraphGetOptions(
    const SHEMU_GRAPH *Graph
    )
{
    return (ND_NULL == Graph) ? 0 : Graph->Options;
}
