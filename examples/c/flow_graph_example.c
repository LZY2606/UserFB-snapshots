/* SPDX-FileCopyrightText: © 2024 Decompollaborate */
/* SPDX-License-Identifier: MIT */

/*
 * Minimal RabbitizerFlowGraph example.
 *
 * Every buffer the graph needs is allocated by the caller (here as plain
 * static arrays): the library itself performs no heap allocation. Build with
 * the same C sources as the rest of the library, for example:
 *
 *     cc -std=c11 -I. -Iinclude -Itables \
 *         $(find src -name '*.c') examples/c/flow_graph_example.c -o example
 */

#include <stdio.h>

#include "rabbitizer.h"

#define NODE_CAP 32
#define EDGE_CAP 64
#define DIAG_CAP 16

static const char *edgeKindName(RabbitizerFlowGraphEdgeKind kind) {
    switch (kind) {
        case RAB_FG_EDGE_KIND_FALLTHROUGH:
            return "fallthrough";
        case RAB_FG_EDGE_KIND_DELAY_ENTRY:
            return "delay-entry";
        case RAB_FG_EDGE_KIND_BRANCH_TAKEN:
            return "branch-taken";
        case RAB_FG_EDGE_KIND_BRANCH_NOT_TAKEN:
            return "branch-not-taken";
        case RAB_FG_EDGE_KIND_JUMP:
            return "jump";
        case RAB_FG_EDGE_KIND_CALL:
            return "call";
        case RAB_FG_EDGE_KIND_INDIRECT:
            return "indirect";
        case RAB_FG_EDGE_KIND_RETURN:
            return "return";
    }
    return "unknown";
}

static const char *diagKindName(RabbitizerFlowGraphDiagnosticKind kind) {
    switch (kind) {
        case RAB_FG_DIAG_MISSING_DELAY_SLOT:
            return "missing-delay-slot";
        case RAB_FG_DIAG_INVALID_INSTRUCTION:
            return "invalid-instruction";
        case RAB_FG_DIAG_CONTROL_IN_DELAY_SLOT:
            return "control-in-delay-slot";
        case RAB_FG_DIAG_TARGET_MISALIGNED:
            return "target-misaligned";
        case RAB_FG_DIAG_TARGET_OUT_OF_REGION:
            return "target-out-of-region";
        case RAB_FG_DIAG_UNSUPPORTED_CONTROL:
            return "unsupported-control";
        case RAB_FG_DIAG_RESTRICTED_JALR:
            return "restricted-jalr";
        case RAB_FG_DIAG_CAPACITY:
            return "capacity";
    }
    return "unknown";
}

int main(void) {
    /*
     * 0x1000: beql $t0, $t1, 0x1010
     * 0x1004: addiu $t0, $t0, 1   (delay slot)
     * 0x1008: nop                 (annul not-taken path)
     * 0x100C: nop
     * 0x1010: jr $ra              (taken target)
     * 0x1014: nop                 (delay slot)
     */
    static const uint32_t words[] = {
        0x51090003,
        0x25080001,
        0x00000000,
        0x00000000,
        0x03e00008,
        0x00000000,
    };
    static const uint32_t entries[] = { 0x1000 };
    static const uint32_t startAddress = 0x1000;

    static RabbitizerFlowGraphNode nodes[NODE_CAP];
    static RabbitizerFlowGraphEdge edges[EDGE_CAP];
    static RabbitizerFlowGraphDiagnostic diagnostics[DIAG_CAP];

    RabbitizerFlowGraph graph = {
        .nodes = nodes,
        .nodeCapacity = NODE_CAP,
        .edges = edges,
        .edgeCapacity = EDGE_CAP,
        .diagnostics = diagnostics,
        .diagnosticCapacity = DIAG_CAP,
    };

    RabbitizerFlowGraphStatus status =
        RabbitizerFlowGraph_build(&graph, words, sizeof(words) / sizeof(words[0]), startAddress, entries,
                                  sizeof(entries) / sizeof(entries[0]));

    if (status == RAB_FG_STATUS_INVALID_ARG) {
        fprintf(stderr, "invalid arguments passed to RabbitizerFlowGraph_build\n");
        return 1;
    }
    if (status == RAB_FG_STATUS_CAPACITY) {
        /* The arrays were too small: enlarge them and rebuild. Never treat
         * graph.complete == false output as a finished graph. */
        fprintf(stderr, "buffer capacity exhausted; provide larger arrays\n");
        return 1;
    }
    if (!graph.complete) {
        fprintf(stderr, "graph build did not complete\n");
        return 1;
    }

    printf("nodes: %zu\n", graph.nodeCount);
    for (size_t i = 0; i < graph.nodeCount; i++) {
        const RabbitizerFlowGraphNode *node = &graph.nodes[i];

        if (node->kind == RAB_FG_NODE_KIND_DELAY_SLOT) {
            printf("  [%2zu] %08X delay-slot of %08X (word %08X)\n", i, node->address, node->branchAddr,
                   node->word);
        } else {
            printf("  [%2zu] %08X normal     (word %08X)\n", i, node->address, node->word);
        }
    }

    printf("edges: %zu\n", graph.edgeCount);
    for (size_t i = 0; i < graph.edgeCount; i++) {
        const RabbitizerFlowGraphEdge *edge = &graph.edges[i];

        if (edge->hasDstAddress) {
            printf("  edge[%2zu] src=[%2zu] dst=[%2zu] %-18s to %08X", i, edge->srcNode, edge->dstNode,
                   edgeKindName(edge->kind), edge->dstAddress);
        } else {
            printf("  edge[%2zu] src=[%2zu] dst=[ ?? ] %-18s (no static address)", i, edge->srcNode,
                   edgeKindName(edge->kind));
        }
        if (edge->hasTargetReg) {
            printf(" targetReg=$%u", (unsigned)edge->targetReg);
        }
        if (edge->linkReg >= 0) {
            printf(" linkReg=$%u returnSite=%08X", (unsigned)edge->linkReg, edge->returnSite);
        }
        printf("\n");
    }

    printf("diagnostics: %zu\n", graph.diagnosticCount);
    for (size_t i = 0; i < graph.diagnosticCount; i++) {
        const RabbitizerFlowGraphDiagnostic *diag = &graph.diagnostics[i];

        printf("  %s at %08X", diagKindName(diag->kind), diag->currentAddr);
        if (diag->hasBranchAddr) {
            printf(" (branch %08X)", diag->branchAddr);
        }
        printf("\n");
    }

    return 0;
}
