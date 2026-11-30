/* SPDX-FileCopyrightText: © 2024 Decompollaborate */
/* SPDX-License-Identifier: MIT */

#include "support/check.h"

#include "rabbitizer.h"

#include <string.h>

#define TEST_NODE_CAP 128
#define TEST_EDGE_CAP 256
#define TEST_DIAG_CAP 64

typedef struct TestGraph {
    RabbitizerFlowGraph graph;
    RabbitizerFlowGraphNode nodes[TEST_NODE_CAP];
    RabbitizerFlowGraphEdge edges[TEST_EDGE_CAP];
    RabbitizerFlowGraphDiagnostic diags[TEST_DIAG_CAP];
} TestGraph;

static void testGraph_init(TestGraph *test) {
    memset(test, 0, sizeof(*test));
    test->graph.nodes = test->nodes;
    test->graph.nodeCapacity = TEST_NODE_CAP;
    test->graph.edges = test->edges;
    test->graph.edgeCapacity = TEST_EDGE_CAP;
    test->graph.diagnostics = test->diags;
    test->graph.diagnosticCapacity = TEST_DIAG_CAP;
}

static const RabbitizerFlowGraphNode *findNode(const TestGraph *test, uint32_t address,
                                                RabbitizerFlowGraphNodeKind kind) {
    size_t i;

    for (i = 0; i < test->graph.nodeCount; i++) {
        const RabbitizerFlowGraphNode *node = &test->graph.nodes[i];

        if (node->address == address && node->kind == kind) {
            return node;
        }
    }
    return NULL;
}

static const RabbitizerFlowGraphNode *findDelayNode(const TestGraph *test, uint32_t branchAddr,
                                                     uint32_t slotAddr) {
    size_t i;

    for (i = 0; i < test->graph.nodeCount; i++) {
        const RabbitizerFlowGraphNode *node = &test->graph.nodes[i];

        if (node->kind == RAB_FG_NODE_KIND_DELAY_SLOT && node->address == slotAddr &&
            node->branchAddr == branchAddr) {
            return node;
        }
    }
    return NULL;
}

static const RabbitizerFlowGraphEdge *findEdgeFrom(const TestGraph *test, size_t srcNode,
                                                    RabbitizerFlowGraphEdgeKind kind) {
    size_t i;

    for (i = 0; i < test->graph.edgeCount; i++) {
        const RabbitizerFlowGraphEdge *edge = &test->graph.edges[i];

        if (edge->srcNode == srcNode && edge->kind == kind) {
            return edge;
        }
    }
    return NULL;
}

static const RabbitizerFlowGraphDiagnostic *findDiag(const TestGraph *test,
                                                      RabbitizerFlowGraphDiagnosticKind kind,
                                                      uint32_t currentAddr, uint32_t branchAddr,
                                                      bool hasBranchAddr) {
    size_t i;

    for (i = 0; i < test->graph.diagnosticCount; i++) {
        const RabbitizerFlowGraphDiagnostic *diag = &test->graph.diagnostics[i];

        if (diag->kind == kind && diag->currentAddr == currentAddr &&
            diag->hasBranchAddr == hasBranchAddr && (!hasBranchAddr || diag->branchAddr == branchAddr)) {
            return diag;
        }
    }
    return NULL;
}

static size_t nodeIndex(const TestGraph *test, const RabbitizerFlowGraphNode *node) {
    return (size_t)(node - test->graph.nodes);
}

static bool samePublicGraph(const TestGraph *a, const TestGraph *b) {
    size_t i;

    if (a->graph.nodeCount != b->graph.nodeCount || a->graph.edgeCount != b->graph.edgeCount ||
        a->graph.diagnosticCount != b->graph.diagnosticCount || a->graph.complete != b->graph.complete) {
        return false;
    }

    for (i = 0; i < a->graph.nodeCount; i++) {
        const RabbitizerFlowGraphNode *x = &a->graph.nodes[i];
        const RabbitizerFlowGraphNode *y = &b->graph.nodes[i];

        if (x->address != y->address || x->word != y->word || x->uniqueId != y->uniqueId ||
            x->kind != y->kind || x->hasBranchAddr != y->hasBranchAddr ||
            x->branchAddr != y->branchAddr || x->hasPendingTaken != y->hasPendingTaken ||
            x->pendingTaken != y->pendingTaken || x->hasPendingNotTaken != y->hasPendingNotTaken ||
            x->pendingNotTaken != y->pendingNotTaken) {
            return false;
        }
    }

    for (i = 0; i < a->graph.edgeCount; i++) {
        const RabbitizerFlowGraphEdge *x = &a->graph.edges[i];
        const RabbitizerFlowGraphEdge *y = &b->graph.edges[i];

        if (x->kind != y->kind || x->srcNode != y->srcNode || x->dstNode != y->dstNode ||
            x->hasDstAddress != y->hasDstAddress || x->dstAddress != y->dstAddress ||
            x->hasTargetReg != y->hasTargetReg || x->targetReg != y->targetReg ||
            x->linkReg != y->linkReg || x->returnSite != y->returnSite) {
            return false;
        }
    }

    for (i = 0; i < a->graph.diagnosticCount; i++) {
        if (memcmp(&a->graph.diagnostics[i], &b->graph.diagnostics[i],
                   sizeof(a->graph.diagnostics[i])) != 0) {
            return false;
        }
    }
    return true;
}

/*
 * BEQL: both outcomes stay distinct. The taken outcome executes the slot,
 * the annulled not-taken outcome bypasses it and reaches PC+8 directly.
 */
static void case_likely_two_paths(void) {
    static const uint32_t words[] = {
        0x51090003, /* 0x1000: beql $t0, $t1, +3 (taken -> 0x1010) */
        0x25080001, /* 0x1004: addiu $t0, $t0, 1 (delay slot) */
        0x00000000, /* 0x1008: nop (PC+8, annul target) */
        0x00000000, /* 0x100C: nop */
        0x00000000, /* 0x1010: nop (taken target) */
        0x00000000, /* 0x1014 */
        0x00000000, /* 0x1018 */
        0x00000000, /* 0x101C */
    };
    static const uint32_t entries[] = { 0x1000 };
    TestGraph test;
    const RabbitizerFlowGraphNode *branch;
    const RabbitizerFlowGraphNode *slot;
    const RabbitizerFlowGraphNode *annul;
    const RabbitizerFlowGraphNode *taken;
    const RabbitizerFlowGraphEdge *edge;

    testGraph_init(&test);
    TASK_CHECK(RabbitizerFlowGraph_build(&test.graph, words, 8, 0x1000, entries, 1) == RAB_FG_STATUS_OK);
    TASK_CHECK(test.graph.complete);
    TASK_CHECK(test.graph.nodeCount == 8);
    TASK_CHECK(test.graph.diagnosticCount == 0);

    branch = findNode(&test, 0x1000, RAB_FG_NODE_KIND_NORMAL);
    slot = findDelayNode(&test, 0x1000, 0x1004);
    annul = findNode(&test, 0x1008, RAB_FG_NODE_KIND_NORMAL);
    taken = findNode(&test, 0x1010, RAB_FG_NODE_KIND_NORMAL);
    TASK_CHECK(branch != NULL && slot != NULL && annul != NULL && taken != NULL);
    TASK_CHECK(branch->uniqueId == RABBITIZER_INSTR_ID_cpu_beql);
    TASK_CHECK(slot->word == 0x25080001);
    TASK_CHECK(slot->hasPendingTaken && slot->pendingTaken == 0x1010);
    TASK_CHECK(!slot->hasPendingNotTaken);

    edge = findEdgeFrom(&test, nodeIndex(&test, branch), RAB_FG_EDGE_KIND_DELAY_ENTRY);
    TASK_CHECK(edge != NULL && edge->dstNode == nodeIndex(&test, slot));

    edge = findEdgeFrom(&test, nodeIndex(&test, branch), RAB_FG_EDGE_KIND_BRANCH_NOT_TAKEN);
    TASK_CHECK(edge != NULL && edge->dstNode == nodeIndex(&test, annul) && edge->dstAddress == 0x1008);

    edge = findEdgeFrom(&test, nodeIndex(&test, slot), RAB_FG_EDGE_KIND_BRANCH_TAKEN);
    TASK_CHECK(edge != NULL && edge->dstNode == nodeIndex(&test, taken) && edge->dstAddress == 0x1010);

    TASK_CHECK(findEdgeFrom(&test, nodeIndex(&test, slot), RAB_FG_EDGE_KIND_BRANCH_NOT_TAKEN) == NULL);
}

/*
 * A regular BEQ where the slot address is also a direct entry: normal and
 * delay-slot dispatches of the same word must not be merged, and the normal
 * dispatch keeps sequential flow without inheriting any pending jump.
 * Entry order and duplicates must not change the canonical graph.
 */
static void case_slot_also_normal_entry(void) {
    static const uint32_t words[] = {
        0x11090003, /* 0x2000: beq $t0, $t1, +3 (taken -> 0x2010) */
        0x25080001, /* 0x2004: addiu (delay slot, also entry) */
        0x00000000, /* 0x2008: nop (not taken) */
        0x00000000, /* 0x200C */
        0x00000000, /* 0x2010: taken target */
        0x00000000, /* 0x2014 */
    };
    static const uint32_t entriesA[] = { 0x2000, 0x2004 };
    static const uint32_t entriesB[] = { 0x2004, 0x2000, 0x2000, 0x2004 };
    TestGraph a;
    TestGraph b;
    const RabbitizerFlowGraphNode *slot;
    const RabbitizerFlowGraphNode *normal;
    const RabbitizerFlowGraphNode *notTaken;
    const RabbitizerFlowGraphEdge *edge;

    testGraph_init(&a);
    testGraph_init(&b);
    TASK_CHECK(RabbitizerFlowGraph_build(&a.graph, words, 6, 0x2000, entriesA, 2) == RAB_FG_STATUS_OK);
    TASK_CHECK(RabbitizerFlowGraph_build(&b.graph, words, 6, 0x2000, entriesB, 4) == RAB_FG_STATUS_OK);
    TASK_CHECK(samePublicGraph(&a, &b));

    slot = findDelayNode(&a, 0x2000, 0x2004);
    normal = findNode(&a, 0x2004, RAB_FG_NODE_KIND_NORMAL);
    notTaken = findNode(&a, 0x2008, RAB_FG_NODE_KIND_NORMAL);
    TASK_CHECK(slot != NULL && normal != NULL && notTaken != NULL);
    TASK_CHECK(slot->hasPendingTaken && slot->pendingTaken == 0x2010);
    TASK_CHECK(slot->hasPendingNotTaken && slot->pendingNotTaken == 0x2008);
    TASK_CHECK(!normal->hasPendingTaken && !normal->hasPendingNotTaken && !normal->hasBranchAddr);

    edge = findEdgeFrom(&a, nodeIndex(&a, slot), RAB_FG_EDGE_KIND_BRANCH_TAKEN);
    TASK_CHECK(edge != NULL && edge->dstAddress == 0x2010);
    edge = findEdgeFrom(&a, nodeIndex(&a, slot), RAB_FG_EDGE_KIND_BRANCH_NOT_TAKEN);
    TASK_CHECK(edge != NULL && edge->dstNode == nodeIndex(&a, notTaken));

    edge = findEdgeFrom(&a, nodeIndex(&a, normal), RAB_FG_EDGE_KIND_FALLTHROUGH);
    TASK_CHECK(edge != NULL && edge->dstNode == nodeIndex(&a, notTaken));
    TASK_CHECK(a.graph.diagnosticCount == 0);
}

/* JR whose target register is overwritten inside the delay slot. */
static void case_slot_overwrites_jump_register(void) {
    static const uint32_t words[] = {
        0x01000008, /* 0x3000: jr $t0 */
        0x25080001, /* 0x3004: addiu $t0, $t0, 1 (overwrites the target reg) */
        0x00000000, /* 0x3008 */
    };
    static const uint32_t entries[] = { 0x3000 };
    TestGraph test;
    const RabbitizerFlowGraphNode *jr;
    const RabbitizerFlowGraphNode *slot;
    const RabbitizerFlowGraphEdge *edge;

    testGraph_init(&test);
    TASK_CHECK(RabbitizerFlowGraph_build(&test.graph, words, 3, 0x3000, entries, 1) == RAB_FG_STATUS_OK);

    jr = findNode(&test, 0x3000, RAB_FG_NODE_KIND_NORMAL);
    slot = findDelayNode(&test, 0x3000, 0x3004);
    TASK_CHECK(jr != NULL && slot != NULL);
    TASK_CHECK(findNode(&test, 0x3008, RAB_FG_NODE_KIND_NORMAL) == NULL);

    edge = findEdgeFrom(&test, nodeIndex(&test, jr), RAB_FG_EDGE_KIND_DELAY_ENTRY);
    TASK_CHECK(edge != NULL && edge->dstNode == nodeIndex(&test, slot));

    edge = findEdgeFrom(&test, nodeIndex(&test, slot), RAB_FG_EDGE_KIND_INDIRECT);
    TASK_CHECK(edge != NULL);
    TASK_CHECK(edge->hasTargetReg && edge->targetReg == RABBITIZER_REG_GPR_O32_t0);
    TASK_CHECK(!edge->hasDstAddress && edge->dstNode == RAB_FG_INDEX_NONE);
}

/* JR $ra is classified as a return, still carrying the source register. */
static void case_jr_ra_return(void) {
    static const uint32_t words[] = {
        0x03e00008, /* 0x3100: jr $ra */
        0x00000000, /* 0x3104: nop */
    };
    static const uint32_t entries[] = { 0x3100 };
    TestGraph test;
    const RabbitizerFlowGraphNode *slot;
    const RabbitizerFlowGraphEdge *edge;

    testGraph_init(&test);
    TASK_CHECK(RabbitizerFlowGraph_build(&test.graph, words, 2, 0x3100, entries, 1) == RAB_FG_STATUS_OK);

    slot = findDelayNode(&test, 0x3100, 0x3104);
    TASK_CHECK(slot != NULL);
    edge = findEdgeFrom(&test, nodeIndex(&test, slot), RAB_FG_EDGE_KIND_RETURN);
    TASK_CHECK(edge != NULL);
    TASK_CHECK(edge->hasTargetReg && edge->targetReg == RABBITIZER_REG_GPR_O32_ra);
    TASK_CHECK(!edge->hasDstAddress);
}

/*
 * BEQL as the last word of the region: the slot is unreachable, but the
 * annulled not-taken path to PC+8 must still be reported.
 */
static void case_missing_slot_annul_retained(void) {
    static const uint32_t words[] = {
        0x51090001, /* 0x4000: beql +1 (taken -> 0x4008), slot 0x4004 missing */
    };
    static const uint32_t entries[] = { 0x4000 };
    TestGraph test;
    const RabbitizerFlowGraphNode *branch;
    const RabbitizerFlowGraphEdge *edge;

    testGraph_init(&test);
    TASK_CHECK(RabbitizerFlowGraph_build(&test.graph, words, 1, 0x4000, entries, 1) == RAB_FG_STATUS_OK);
    TASK_CHECK(test.graph.complete);

    branch = findNode(&test, 0x4000, RAB_FG_NODE_KIND_NORMAL);
    TASK_CHECK(branch != NULL);
    TASK_CHECK(findDelayNode(&test, 0x4000, 0x4004) == NULL);
    TASK_CHECK(findDiag(&test, RAB_FG_DIAG_MISSING_DELAY_SLOT, 0x4004, 0x4000, true) != NULL);
    TASK_CHECK(findDiag(&test, RAB_FG_DIAG_TARGET_OUT_OF_REGION, 0x4000, 0x4000, true) != NULL);

    edge = findEdgeFrom(&test, nodeIndex(&test, branch), RAB_FG_EDGE_KIND_BRANCH_NOT_TAKEN);
    TASK_CHECK(edge != NULL && edge->hasDstAddress && edge->dstAddress == 0x4008);
    TASK_CHECK(findEdgeFrom(&test, nodeIndex(&test, branch), RAB_FG_EDGE_KIND_DELAY_ENTRY) == NULL);
}

/* An invalid slot word stops the slot path but not the likely annul path. */
static void case_invalid_slot_annul_survives(void) {
    static const uint32_t likelyWords[] = {
        0x51090002, /* 0x4100: beql +2 (taken -> 0x410C, outside) */
        0x7c000000, /* 0x4104: invalid word in the delay slot */
        0x00000000, /* 0x4108: nop, annul target */
    };
    static const uint32_t plainWords[] = {
        0x11090002, /* 0x4200: beq +2 (taken -> 0x420C, outside) */
        0x7c000000, /* 0x4204: invalid word in the delay slot */
        0x00000000, /* 0x4208: nop, unreachable without the slot */
    };
    static const uint32_t entryLikely[] = { 0x4100 };
    static const uint32_t entryPlain[] = { 0x4200 };
    TestGraph likely;
    TestGraph plain;
    const RabbitizerFlowGraphNode *likelyBranch;
    const RabbitizerFlowGraphNode *annul;
    const RabbitizerFlowGraphNode *plainBranch;
    const RabbitizerFlowGraphEdge *edge;

    testGraph_init(&likely);
    testGraph_init(&plain);
    TASK_CHECK(RabbitizerFlowGraph_build(&likely.graph, likelyWords, 3, 0x4100, entryLikely, 1) ==
               RAB_FG_STATUS_OK);
    TASK_CHECK(RabbitizerFlowGraph_build(&plain.graph, plainWords, 3, 0x4200, entryPlain, 1) ==
               RAB_FG_STATUS_OK);

    TASK_CHECK(findDelayNode(&likely, 0x4100, 0x4104) != NULL);
    TASK_CHECK(findDiag(&likely, RAB_FG_DIAG_INVALID_INSTRUCTION, 0x4104, 0x4100, true) != NULL);
    likelyBranch = findNode(&likely, 0x4100, RAB_FG_NODE_KIND_NORMAL);
    annul = findNode(&likely, 0x4108, RAB_FG_NODE_KIND_NORMAL);
    TASK_CHECK(likelyBranch != NULL && annul != NULL);
    edge = findEdgeFrom(&likely, nodeIndex(&likely, likelyBranch), RAB_FG_EDGE_KIND_BRANCH_NOT_TAKEN);
    TASK_CHECK(edge != NULL && edge->dstNode == nodeIndex(&likely, annul));

    TASK_CHECK(findDelayNode(&plain, 0x4200, 0x4204) != NULL);
    TASK_CHECK(findDiag(&plain, RAB_FG_DIAG_INVALID_INSTRUCTION, 0x4204, 0x4200, true) != NULL);
    plainBranch = findNode(&plain, 0x4200, RAB_FG_NODE_KIND_NORMAL);
    TASK_CHECK(plainBranch != NULL);
    TASK_CHECK(findNode(&plain, 0x4208, RAB_FG_NODE_KIND_NORMAL) == NULL);
    TASK_CHECK(findEdgeFrom(&plain, nodeIndex(&plain, plainBranch),
                            RAB_FG_EDGE_KIND_BRANCH_NOT_TAKEN) == NULL);
}

/* Back edge: the loop head is reached again but never duplicated. */
static void case_back_edge(void) {
    static const uint32_t words[] = {
        0x00000000, /* 0x5000: nop (loop head) */
        0x00000000, /* 0x5004: nop */
        0x1109fffd, /* 0x5008: beq -2 (taken -> 0x5000) */
        0x25080001, /* 0x500C: addiu (delay slot) */
    };
    static const uint32_t entries[] = { 0x5000 };
    TestGraph test;
    const RabbitizerFlowGraphNode *head;
    const RabbitizerFlowGraphNode *slot;
    const RabbitizerFlowGraphEdge *taken;
    const RabbitizerFlowGraphEdge *notTaken;

    testGraph_init(&test);
    TASK_CHECK(RabbitizerFlowGraph_build(&test.graph, words, 4, 0x5000, entries, 1) == RAB_FG_STATUS_OK);
    TASK_CHECK(test.graph.nodeCount == 4);
    TASK_CHECK(test.graph.diagnosticCount == 0);

    head = findNode(&test, 0x5000, RAB_FG_NODE_KIND_NORMAL);
    slot = findDelayNode(&test, 0x5008, 0x500C);
    TASK_CHECK(head != NULL && slot != NULL);

    taken = findEdgeFrom(&test, nodeIndex(&test, slot), RAB_FG_EDGE_KIND_BRANCH_TAKEN);
    TASK_CHECK(taken != NULL && taken->dstNode == nodeIndex(&test, head) && taken->dstAddress == 0x5000);

    notTaken = findEdgeFrom(&test, nodeIndex(&test, slot), RAB_FG_EDGE_KIND_BRANCH_NOT_TAKEN);
    TASK_CHECK(notTaken != NULL && notTaken->hasDstAddress && notTaken->dstAddress == 0x5010);
    TASK_CHECK(notTaken->dstNode == RAB_FG_INDEX_NONE);
}

/* Direct J whose target leaves the supplied region, using real 32-bit PCs. */
static void case_j_across_region_boundary(void) {
    static const uint32_t words[] = {
        0x08000001, /* 0x0FFFFFFC: j 0x10000004 (top nibble taken from PC+4) */
        0x00000000, /* 0x10000000: nop (delay slot) */
    };
    static const uint32_t entries[] = { 0x0FFFFFFC };
    TestGraph test;
    const RabbitizerFlowGraphNode *jump;
    const RabbitizerFlowGraphNode *slot;
    const RabbitizerFlowGraphEdge *edge;

    testGraph_init(&test);
    TASK_CHECK(RabbitizerFlowGraph_build(&test.graph, words, 2, 0x0FFFFFFC, entries, 1) == RAB_FG_STATUS_OK);

    jump = findNode(&test, 0x0FFFFFFC, RAB_FG_NODE_KIND_NORMAL);
    slot = findDelayNode(&test, 0x0FFFFFFC, 0x10000000);
    TASK_CHECK(jump != NULL && slot != NULL);
    TASK_CHECK(test.graph.nodeCount == 2);

    edge = findEdgeFrom(&test, nodeIndex(&test, slot), RAB_FG_EDGE_KIND_JUMP);
    TASK_CHECK(edge != NULL && edge->hasDstAddress && edge->dstAddress == 0x10000004);
    TASK_CHECK(edge->dstNode == RAB_FG_INDEX_NONE);
    TASK_CHECK(findDiag(&test, RAB_FG_DIAG_TARGET_OUT_OF_REGION, 0x0FFFFFFC, 0x0FFFFFFC, true) != NULL);
}

/* In-range J target keeps the upper PC bits and resolves to a node. */
static void case_j_in_range(void) {
    static const uint32_t words[] = {
        0x08002002, /* 0x8000: j 0x8008 */
        0x00000000, /* 0x8004: nop (delay slot) */
        0x00000000, /* 0x8008: nop (target) */
        0x00000000, /* 0x800C */
    };
    static const uint32_t entries[] = { 0x8000 };
    TestGraph test;
    const RabbitizerFlowGraphNode *slot;
    const RabbitizerFlowGraphNode *target;
    const RabbitizerFlowGraphEdge *edge;

    testGraph_init(&test);
    TASK_CHECK(RabbitizerFlowGraph_build(&test.graph, words, 4, 0x8000, entries, 1) == RAB_FG_STATUS_OK);

    slot = findDelayNode(&test, 0x8000, 0x8004);
    target = findNode(&test, 0x8008, RAB_FG_NODE_KIND_NORMAL);
    TASK_CHECK(slot != NULL && target != NULL);
    edge = findEdgeFrom(&test, nodeIndex(&test, slot), RAB_FG_EDGE_KIND_JUMP);
    TASK_CHECK(edge != NULL && edge->dstNode == nodeIndex(&test, target) && edge->dstAddress == 0x8008);
}

/* JALR records link register, return site and the register-read target. */
static void case_jalr_link_info(void) {
    static const uint32_t words[] = {
        0x0120f809, /* 0x6000: jalr $ra, $t1 */
        0x25290001, /* 0x6004: addiu $t1, $t1, 1 (slot rewrites target reg) */
        0x00000000, /* 0x6008 */
    };
    static const uint32_t entries[] = { 0x6000 };
    TestGraph test;
    const RabbitizerFlowGraphNode *slot;
    const RabbitizerFlowGraphEdge *call;

    testGraph_init(&test);
    TASK_CHECK(RabbitizerFlowGraph_build(&test.graph, words, 3, 0x6000, entries, 1) == RAB_FG_STATUS_OK);

    slot = findDelayNode(&test, 0x6000, 0x6004);
    TASK_CHECK(slot != NULL);
    call = findEdgeFrom(&test, nodeIndex(&test, slot), RAB_FG_EDGE_KIND_CALL);
    TASK_CHECK(call != NULL);
    TASK_CHECK(call->linkReg == RABBITIZER_REG_GPR_O32_ra);
    TASK_CHECK(call->returnSite == 0x6008);
    TASK_CHECK(call->hasTargetReg && call->targetReg == RABBITIZER_REG_GPR_O32_t1);
    TASK_CHECK(!call->hasDstAddress);
    /* The callee is never followed. */
    TASK_CHECK(test.graph.nodeCount == 2);
}

/* JALR rd=0 carries no link; rs == rd is a diagnosed restricted form. */
static void case_jalr_rd_zero_and_restricted(void) {
    static const uint32_t words[] = {
        0x03200009, /* 0x6100: jalr $zero, $t0 (rd=0, no link) */
        0x00000000, /* 0x6104: nop */
        0x01004009, /* 0x6108: jalr $t0, $t0 (rs == rd) */
        0x00000000, /* 0x610C */
    };
    static const uint32_t entries[] = { 0x6100, 0x6108 };
    TestGraph test;
    const RabbitizerFlowGraphNode *slot;
    const RabbitizerFlowGraphNode *restricted;
    const RabbitizerFlowGraphEdge *call;

    testGraph_init(&test);
    TASK_CHECK(RabbitizerFlowGraph_build(&test.graph, words, 4, 0x6100, entries, 2) == RAB_FG_STATUS_OK);

    slot = findDelayNode(&test, 0x6100, 0x6104);
    TASK_CHECK(slot != NULL);
    call = findEdgeFrom(&test, nodeIndex(&test, slot), RAB_FG_EDGE_KIND_CALL);
    TASK_CHECK(call != NULL && call->linkReg == -1 && call->returnSite == 0x6108);

    restricted = findNode(&test, 0x6108, RAB_FG_NODE_KIND_NORMAL);
    TASK_CHECK(restricted != NULL);
    TASK_CHECK(findDiag(&test, RAB_FG_DIAG_RESTRICTED_JALR, 0x6108, 0, false) != NULL);
    TASK_CHECK(findDelayNode(&test, 0x6108, 0x610C) == NULL);
}

/*
 * Address zero is a plain image address: a J/JAL target there keeps the real
 * PC top bits (zero) instead of the addressless-disassembly 0x80000000
 * default.
 */
static void case_jal_at_address_zero(void) {
    static const uint32_t words[] = {
        0x0c3fffff, /* 0x0000: jal 0x00FFFFFC */
        0x00000000, /* 0x0004: nop (delay slot) */
    };
    static const uint32_t entries[] = { 0x0000 };
    TestGraph test;
    const RabbitizerFlowGraphNode *slot;
    const RabbitizerFlowGraphEdge *call;

    testGraph_init(&test);
    TASK_CHECK(RabbitizerFlowGraph_build(&test.graph, words, 2, 0x0000, entries, 1) == RAB_FG_STATUS_OK);

    slot = findDelayNode(&test, 0x0000, 0x0004);
    TASK_CHECK(slot != NULL);
    call = findEdgeFrom(&test, nodeIndex(&test, slot), RAB_FG_EDGE_KIND_CALL);
    TASK_CHECK(call != NULL && call->dstAddress == 0x00FFFFFC && call->linkReg == 31);
    TASK_CHECK(call->returnSite == 0x0008);
    TASK_CHECK(findDiag(&test, RAB_FG_DIAG_TARGET_OUT_OF_REGION, 0x0000, 0x0000, true) != NULL);
}

/* BLTZAL and ERET are reported as unsupported control transfers. */
static void case_unsupported_control(void) {
    static const uint32_t words[] = {
        0x07f00000, /* 0x7000: bltzal $ra, 0x7004 */
        0x42000018, /* 0x7004: eret */
    };
    static const uint32_t entries[] = { 0x7000, 0x7004 };
    TestGraph test;

    testGraph_init(&test);
    TASK_CHECK(RabbitizerFlowGraph_build(&test.graph, words, 2, 0x7000, entries, 2) == RAB_FG_STATUS_OK);

    TASK_CHECK(findNode(&test, 0x7000, RAB_FG_NODE_KIND_NORMAL) != NULL);
    TASK_CHECK(findNode(&test, 0x7004, RAB_FG_NODE_KIND_NORMAL) != NULL);
    TASK_CHECK(findDiag(&test, RAB_FG_DIAG_UNSUPPORTED_CONTROL, 0x7000, 0, false) != NULL);
    TASK_CHECK(findDiag(&test, RAB_FG_DIAG_UNSUPPORTED_CONTROL, 0x7004, 0, false) != NULL);
    TASK_CHECK(test.graph.edgeCount == 0);
}

/* A control transfer inside a delay slot kills that path with a diagnostic. */
static void case_control_in_delay_slot(void) {
    static const uint32_t words[] = {
        0x08002004, /* 0x8000: j 0x8010 */
        0x01000008, /* 0x8004: jr $t0 inside the delay slot */
        0x00000000, /* 0x8008 */
        0x00000000, /* 0x800C */
        0x00000000, /* 0x8010: would-be jump target */
    };
    static const uint32_t entries[] = { 0x8000 };
    TestGraph test;
    const RabbitizerFlowGraphNode *jump;
    const RabbitizerFlowGraphNode *slot;
    const RabbitizerFlowGraphEdge *edge;

    testGraph_init(&test);
    TASK_CHECK(RabbitizerFlowGraph_build(&test.graph, words, 5, 0x8000, entries, 1) == RAB_FG_STATUS_OK);

    jump = findNode(&test, 0x8000, RAB_FG_NODE_KIND_NORMAL);
    slot = findDelayNode(&test, 0x8000, 0x8004);
    TASK_CHECK(jump != NULL && slot != NULL);
    TASK_CHECK(findDiag(&test, RAB_FG_DIAG_CONTROL_IN_DELAY_SLOT, 0x8004, 0x8000, true) != NULL);

    edge = findEdgeFrom(&test, nodeIndex(&test, jump), RAB_FG_EDGE_KIND_DELAY_ENTRY);
    TASK_CHECK(edge != NULL && edge->dstNode == nodeIndex(&test, slot));
    TASK_CHECK(findEdgeFrom(&test, nodeIndex(&test, slot), RAB_FG_EDGE_KIND_JUMP) == NULL);
    TASK_CHECK(findNode(&test, 0x8010, RAB_FG_NODE_KIND_NORMAL) == NULL);
}

/* Pseudo-instruction configuration must not change decoded identities. */
static void case_independent_of_pseudos(void) {
    static const uint32_t words[] = {
        0x10000001, /* 0x9000: beq $zero, $zero, +1 (would become `b`) */
        0x00000000, /* 0x9004: nop */
        0x00000000, /* 0x9008 */
    };
    static const uint32_t entries[] = { 0x9000 };
    TestGraph test;
    const RabbitizerFlowGraphNode *branch;

    TASK_CHECK(RabbitizerConfig_Cfg.pseudos.enablePseudos);
    testGraph_init(&test);
    TASK_CHECK(RabbitizerFlowGraph_build(&test.graph, words, 3, 0x9000, entries, 1) == RAB_FG_STATUS_OK);
    TASK_CHECK(RabbitizerConfig_Cfg.pseudos.enablePseudos);

    branch = findNode(&test, 0x9000, RAB_FG_NODE_KIND_NORMAL);
    TASK_CHECK(branch != NULL && branch->uniqueId == RABBITIZER_INSTR_ID_cpu_beq);
}

/* Exhausted caller buffers fail explicitly and never claim completeness. */
static void case_capacity_failure(void) {
    static const uint32_t words[] = {
        0x11090001, /* 0xA000: beq +1 */
        0x00000000, /* 0xA004: nop */
        0x00000000, /* 0xA008 */
    };
    static const uint32_t entries[] = { 0xA000 };
    RabbitizerFlowGraph graph;
    RabbitizerFlowGraphNode nodes[1];
    RabbitizerFlowGraphEdge edges[1];
    RabbitizerFlowGraphDiagnostic diags[8];

    memset(&graph, 0, sizeof(graph));
    graph.nodes = nodes;
    graph.nodeCapacity = 1;
    graph.edges = edges;
    graph.edgeCapacity = 1;
    graph.diagnostics = diags;
    graph.diagnosticCapacity = 8;

    TASK_CHECK(RabbitizerFlowGraph_build(&graph, words, 3, 0xA000, entries, 1) == RAB_FG_STATUS_CAPACITY);
    TASK_CHECK(!graph.complete);
}

static void case_invalid_arguments(void) {
    static const uint32_t words[] = { 0x00000000 };
    static const uint32_t entries[] = { 0x1000 };
    static const uint32_t badEntries[] = { 0x1002 };
    TestGraph test;

    testGraph_init(&test);
    TASK_CHECK(RabbitizerFlowGraph_build(&test.graph, words, 1, 0x1000, NULL, 0) == RAB_FG_STATUS_OK);
    TASK_CHECK(RabbitizerFlowGraph_build(&test.graph, words, 1, 0x1000, badEntries, 1) ==
               RAB_FG_STATUS_INVALID_ARG);
    TASK_CHECK(RabbitizerFlowGraph_build(&test.graph, words, 1, 0x1001, entries, 1) ==
               RAB_FG_STATUS_INVALID_ARG);
}

/* REGIMM conditional family: BLTZ/BGEZ keep both outcomes, BGTZL annuls. */
static void case_regimm_branches(void) {
    static const uint32_t words[] = {
        0x05000002, /* 0xB000: bltz $t0, 0xB00C */
        0x00000000, /* 0xB004: nop (slot) */
        0x05010002, /* 0xB008: bgez $t0, 0xB014 */
        0x00000000, /* 0xB00C: nop (bltz target) */
        0x5d000000, /* 0xB010: bgtzl $t0, 0xB014 (likely) */
        0x00000000, /* 0xB014: nop (slot of bgtzl and bgez target) */
        0x00000000, /* 0xB018: annul target of bgtzl */
        0x00000000, /* 0xB01C */
    };
    static const uint32_t entries[] = { 0xB000 };
    TestGraph test;
    const RabbitizerFlowGraphNode *bltz;
    const RabbitizerFlowGraphNode *bgtzl;
    const RabbitizerFlowGraphNode *bltzSlot;
    const RabbitizerFlowGraphNode *bgtzlSlot;
    const RabbitizerFlowGraphEdge *edge;

    testGraph_init(&test);
    TASK_CHECK(RabbitizerFlowGraph_build(&test.graph, words, 8, 0xB000, entries, 1) == RAB_FG_STATUS_OK);
    TASK_CHECK(test.graph.diagnosticCount == 0);

    bltz = findNode(&test, 0xB000, RAB_FG_NODE_KIND_NORMAL);
    bgtzl = findNode(&test, 0xB010, RAB_FG_NODE_KIND_NORMAL);
    bltzSlot = findDelayNode(&test, 0xB000, 0xB004);
    bgtzlSlot = findDelayNode(&test, 0xB010, 0xB014);
    TASK_CHECK(bltz != NULL && bgtzl != NULL && bltzSlot != NULL && bgtzlSlot != NULL);
    TASK_CHECK(bltz->uniqueId == RABBITIZER_INSTR_ID_cpu_bltz);
    TASK_CHECK(bgtzl->uniqueId == RABBITIZER_INSTR_ID_cpu_bgtzl);

    /* Regular REGIMM branch: both outcomes run through the one slot. */
    TASK_CHECK(bltzSlot->hasPendingTaken && bltzSlot->pendingTaken == 0xB00C);
    TASK_CHECK(bltzSlot->hasPendingNotTaken && bltzSlot->pendingNotTaken == 0xB008);

    /* Likely REGIMM branch: the slot only carries the taken outcome. */
    TASK_CHECK(bgtzlSlot->hasPendingTaken && bgtzlSlot->pendingTaken == 0xB014);
    TASK_CHECK(!bgtzlSlot->hasPendingNotTaken);
    edge = findEdgeFrom(&test, nodeIndex(&test, bgtzl), RAB_FG_EDGE_KIND_BRANCH_NOT_TAKEN);
    TASK_CHECK(edge != NULL && edge->dstAddress == 0xB018);
    edge = findEdgeFrom(&test, nodeIndex(&test, bgtzlSlot), RAB_FG_EDGE_KIND_BRANCH_TAKEN);
    TASK_CHECK(edge != NULL && edge->dstAddress == 0xB014);
}

/* Nodes, edges and diagnostics come back in a stable canonical order. */
static void case_stable_sorting(void) {
    static const uint32_t words[] = {
        0x51090003, /* 0x1000: beql -> 0x1010 */
        0x25080001, /* 0x1004: addiu (slot) */
        0x00000000, /* 0x1008: nop (annul) */
        0x00000000, /* 0x100C */
        0x00000000, /* 0x1010 */
    };
    static const uint32_t entries[] = { 0x1000 };
    TestGraph test;
    size_t i;

    testGraph_init(&test);
    TASK_CHECK(RabbitizerFlowGraph_build(&test.graph, words, 5, 0x1000, entries, 1) == RAB_FG_STATUS_OK);

    for (i = 1; i < test.graph.nodeCount; i++) {
        const RabbitizerFlowGraphNode *prev = &test.graph.nodes[i - 1];
        const RabbitizerFlowGraphNode *node = &test.graph.nodes[i];

        TASK_CHECK(prev->address < node->address ||
                   (prev->address == node->address && prev->kind <= node->kind));
    }
    for (i = 1; i < test.graph.edgeCount; i++) {
        TASK_CHECK(test.graph.edges[i - 1].srcNode <= test.graph.edges[i].srcNode);
    }

    /* Rebuilding yields byte-identical node, edge and diagnostic contents. */
    {
        TestGraph again;
        RabbitizerFlowGraphNode savedNodes[TEST_NODE_CAP];
        RabbitizerFlowGraphEdge savedEdges[TEST_EDGE_CAP];
        RabbitizerFlowGraphDiagnostic savedDiags[TEST_DIAG_CAP];

        memcpy(savedNodes, test.graph.nodes, sizeof(RabbitizerFlowGraphNode) * test.graph.nodeCount);
        memcpy(savedEdges, test.graph.edges, sizeof(RabbitizerFlowGraphEdge) * test.graph.edgeCount);
        memcpy(savedDiags, test.graph.diagnostics,
               sizeof(RabbitizerFlowGraphDiagnostic) * test.graph.diagnosticCount);

        testGraph_init(&again);
        TASK_CHECK(RabbitizerFlowGraph_build(&again.graph, words, 5, 0x1000, entries, 1) ==
                   RAB_FG_STATUS_OK);
        TASK_CHECK(again.graph.nodeCount == test.graph.nodeCount);
        TASK_CHECK(memcmp(savedNodes, again.graph.nodes,
                          sizeof(RabbitizerFlowGraphNode) * test.graph.nodeCount) == 0);
        TASK_CHECK(memcmp(savedEdges, again.graph.edges,
                          sizeof(RabbitizerFlowGraphEdge) * test.graph.edgeCount) == 0);
        TASK_CHECK(memcmp(savedDiags, again.graph.diagnostics,
                          sizeof(RabbitizerFlowGraphDiagnostic) * test.graph.diagnosticCount) == 0);
    }
}

/* A regular branch as the final word has no slot and no outgoing edges. */
static void case_plain_branch_missing_slot(void) {
    static const uint32_t words[] = {
        0x00000000, /* 0xC000: nop, separate healthy path */
        0x11090001, /* 0xC004: beq +1, slot 0xC008 missing */
    };
    static const uint32_t entries[] = { 0xC000, 0xC004 };
    TestGraph test;
    const RabbitizerFlowGraphNode *healthy;
    const RabbitizerFlowGraphNode *branch;
    const RabbitizerFlowGraphEdge *edge;

    testGraph_init(&test);
    TASK_CHECK(RabbitizerFlowGraph_build(&test.graph, words, 2, 0xC000, entries, 2) == RAB_FG_STATUS_OK);

    healthy = findNode(&test, 0xC000, RAB_FG_NODE_KIND_NORMAL);
    branch = findNode(&test, 0xC004, RAB_FG_NODE_KIND_NORMAL);
    TASK_CHECK(healthy != NULL && branch != NULL);

    /* The broken branch path stops completely. */
    TASK_CHECK(findDiag(&test, RAB_FG_DIAG_MISSING_DELAY_SLOT, 0xC008, 0xC004, true) != NULL);
    TASK_CHECK(findEdgeFrom(&test, nodeIndex(&test, branch), RAB_FG_EDGE_KIND_DELAY_ENTRY) == NULL);
    TASK_CHECK(findEdgeFrom(&test, nodeIndex(&test, branch), RAB_FG_EDGE_KIND_BRANCH_TAKEN) == NULL);

    /* The unrelated healthy path keeps its sequential flow. */
    edge = findEdgeFrom(&test, nodeIndex(&test, healthy), RAB_FG_EDGE_KIND_FALLTHROUGH);
    TASK_CHECK(edge != NULL && edge->dstNode == nodeIndex(&test, branch));
}

/* An invalid normal dispatch kills only its own path. */
static void case_invalid_normal_path_isolated(void) {
    static const uint32_t words[] = {
        0x7c000000, /* 0xD000: invalid word */
        0x00000000, /* 0xD004: nop, reached from its own entry */
    };
    static const uint32_t entries[] = { 0xD000, 0xD004 };
    TestGraph test;
    const RabbitizerFlowGraphNode *invalid;
    const RabbitizerFlowGraphNode *healthy;

    testGraph_init(&test);
    TASK_CHECK(RabbitizerFlowGraph_build(&test.graph, words, 2, 0xD000, entries, 2) == RAB_FG_STATUS_OK);
    TASK_CHECK(test.graph.complete);

    invalid = findNode(&test, 0xD000, RAB_FG_NODE_KIND_NORMAL);
    healthy = findNode(&test, 0xD004, RAB_FG_NODE_KIND_NORMAL);
    TASK_CHECK(invalid != NULL && healthy != NULL);
    TASK_CHECK(findDiag(&test, RAB_FG_DIAG_INVALID_INSTRUCTION, 0xD000, 0, false) != NULL);
    TASK_CHECK(findEdgeFrom(&test, nodeIndex(&test, invalid), RAB_FG_EDGE_KIND_FALLTHROUGH) == NULL);
    TASK_CHECK(findEdgeFrom(&test, nodeIndex(&test, healthy), RAB_FG_EDGE_KIND_FALLTHROUGH) != NULL);
}

const TaskCase task_cases[] = {
    { "likely_two_paths", case_likely_two_paths },
    { "slot_also_normal_entry", case_slot_also_normal_entry },
    { "slot_overwrites_jump_register", case_slot_overwrites_jump_register },
    { "jr_ra_return", case_jr_ra_return },
    { "missing_slot_annul_retained", case_missing_slot_annul_retained },
    { "invalid_slot_annul_survives", case_invalid_slot_annul_survives },
    { "back_edge", case_back_edge },
    { "j_across_region_boundary", case_j_across_region_boundary },
    { "j_in_range", case_j_in_range },
    { "jalr_link_info", case_jalr_link_info },
    { "jalr_rd_zero_and_restricted", case_jalr_rd_zero_and_restricted },
    { "jal_at_address_zero", case_jal_at_address_zero },
    { "unsupported_control", case_unsupported_control },
    { "control_in_delay_slot", case_control_in_delay_slot },
    { "independent_of_pseudos", case_independent_of_pseudos },
    { "regimm_branches", case_regimm_branches },
    { "stable_sorting", case_stable_sorting },
    { "plain_branch_missing_slot", case_plain_branch_missing_slot },
    { "invalid_normal_path_isolated", case_invalid_normal_path_isolated },
    { "capacity_failure", case_capacity_failure },
    { "invalid_arguments", case_invalid_arguments },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
