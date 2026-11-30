/* SPDX-FileCopyrightText: © 2024 Decompollaborate */
/* SPDX-License-Identifier: MIT */

#ifndef RABBITIZER_FLOW_GRAPH_H
#define RABBITIZER_FLOW_GRAPH_H
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "common/Utils.h"
#include "instructions/RabbitizerInstrId.h"
#include "instructions/RabbitizerInstruction.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Control flow graph with explicit delay-slot contexts.
 *
 * Every node represents one instruction dispatch position. The same raw
 * instruction word can be represented by several nodes:
 *
 * - a normal dispatch (an entry, a fallthrough, or a target reached after a
 *   delay slot completed), which continues sequentially on its own.
 * - a delay-slot dispatch belonging to a specific branch, which carries the
 *   successor(s) that branch had already committed to. Delay-slot nodes never
 *   inherit or create sequential flow of their own.
 *
 * Only plain CPU instructions are considered. RSP, Allegrex, R5900 extensions
 * and code execution are not used.
 *
 * The library keeps its no-heap-allocation policy: all node, edge and
 * diagnostic storage is provided by the caller.
 */

#define RAB_FG_INDEX_NONE ((size_t)-1)

typedef enum RabbitizerFlowGraphStatus {
    RAB_FG_STATUS_OK = 0,
    /* A required argument was NULL, zero or otherwise malformed. */
    RAB_FG_STATUS_INVALID_ARG,
    /* At least one of the caller-provided arrays was too small. */
    RAB_FG_STATUS_CAPACITY,
} RabbitizerFlowGraphStatus;

typedef enum RabbitizerFlowGraphNodeKind {
    RAB_FG_NODE_KIND_NORMAL = 0,
    RAB_FG_NODE_KIND_DELAY_SLOT,
} RabbitizerFlowGraphNodeKind;

typedef enum RabbitizerFlowGraphEdgeKind {
    /* Normal instruction dispatching the next word in sequence. */
    RAB_FG_EDGE_KIND_FALLTHROUGH = 0,
    /* Branch dispatching its delay slot. */
    RAB_FG_EDGE_KIND_DELAY_ENTRY,
    /* Delay slot completed on the taken outcome of a conditional branch. */
    RAB_FG_EDGE_KIND_BRANCH_TAKEN,
    /*
     * Not-taken outcome of a conditional branch. For regular branches this
     * leaves the delay slot towards PC+8; for branch-likely instructions it
     * leaves the branch directly, because the annulled path never executes
     * the delay slot.
     */
    RAB_FG_EDGE_KIND_BRANCH_NOT_TAKEN,
    /* Delay slot completed, unconditional direct J target. */
    RAB_FG_EDGE_KIND_JUMP,
    /* Delay slot completed, JAL/JALR call target. Carries the link info. */
    RAB_FG_EDGE_KIND_CALL,
    /* Delay slot completed, indirect target that could not be resolved. */
    RAB_FG_EDGE_KIND_INDIRECT,
    /* Delay slot completed, `jr $ra` style return. */
    RAB_FG_EDGE_KIND_RETURN,
} RabbitizerFlowGraphEdgeKind;

typedef enum RabbitizerFlowGraphDiagnosticKind {
    /* A reachable delay slot address is not part of the supplied region. */
    RAB_FG_DIAG_MISSING_DELAY_SLOT = 0,
    /* A reachable word does not decode to a valid CPU instruction. */
    RAB_FG_DIAG_INVALID_INSTRUCTION,
    /* A reachable delay slot word is itself a control transfer. */
    RAB_FG_DIAG_CONTROL_IN_DELAY_SLOT,
    /* A computed branch or jump target is not word aligned. */
    RAB_FG_DIAG_TARGET_MISALIGNED,
    /* A computed branch or jump target lies outside the supplied region. */
    RAB_FG_DIAG_TARGET_OUT_OF_REGION,
    /*
     * A control transfer this graph does not model was reached: conditional
     * REGIMM with link (BLTZAL/BGEZAL and likely forms), ERET and any other
     * branch or jump outside the supported set.
     */
    RAB_FG_DIAG_UNSUPPORTED_CONTROL,
    /* JALR with rs == rd, whose behaviour is architecturally restricted. */
    RAB_FG_DIAG_RESTRICTED_JALR,
    /* An output array ran out of space; the reported graph is incomplete. */
    RAB_FG_DIAG_CAPACITY,
} RabbitizerFlowGraphDiagnosticKind;

typedef struct RabbitizerFlowGraphNode {
    uint32_t address;
    /* Raw instruction word, copied from the caller-supplied array. */
    uint32_t word;
    /* Decoded identity, independent of pseudo-instruction configuration. */
    RabbitizerInstrId uniqueId;

    RabbitizerFlowGraphNodeKind kind;

    /* Valid only for RAB_FG_NODE_KIND_DELAY_SLOT. */
    bool hasBranchAddr;
    uint32_t branchAddr;

    /*
     * Successors the owning branch already selected before dispatching this
     * delay slot. A regular conditional branch keeps both outcomes distinct,
     * even though both execute the same slot word; an unconditional transfer
     * only populates the taken side.
     */
    bool hasPendingTaken;
    uint32_t pendingTaken;
    bool hasPendingNotTaken;
    uint32_t pendingNotTaken;

    /* Internal bookkeeping, do not rely on these fields. */
    int _takenEdgeKind;
    int _notTakenEdgeKind;
    bool _hasTakenAddress;
    bool _hasNotTakenAddress;
    bool _hasTargetReg;
    uint8_t _targetReg;
    int _linkReg;
    uint32_t _returnSite;
} RabbitizerFlowGraphNode;

typedef struct RabbitizerFlowGraphEdge {
    RabbitizerFlowGraphEdgeKind kind;

    size_t srcNode;
    /* RAB_FG_INDEX_NONE when the destination is outside the region or an
     * unresolved indirect transfer. */
    size_t dstNode;
    bool hasDstAddress;
    uint32_t dstAddress;

    /*
     * For JR/JALR: the GPR the branch reads for its target, captured at the
     * branch itself. A write to that register inside the delay slot does not
     * change this value.
     */
    bool hasTargetReg;
    uint8_t targetReg;

    /*
     * For JAL/JALR call edges: the GPR receiving the link value (-1 when the
     * call does not link, e.g. JALR with rd=0) and the recorded return site,
     * which is always PC+8 of the calling branch.
     */
    int linkReg;
    uint32_t returnSite;

    /* Internal bookkeeping, do not rely on these fields. */
    uint32_t _srcAddress;
    bool _srcIsDelaySlot;
    uint32_t _srcBranchAddr;
} RabbitizerFlowGraphEdge;

typedef struct RabbitizerFlowGraphDiagnostic {
    RabbitizerFlowGraphDiagnosticKind kind;
    uint32_t currentAddr;
    bool hasBranchAddr;
    /* The branch whose path produced this diagnostic, when applicable. */
    uint32_t branchAddr;
} RabbitizerFlowGraphDiagnostic;

typedef struct RabbitizerFlowGraph {
    RabbitizerFlowGraphNode *nodes;
    size_t nodeCapacity;
    size_t nodeCount;

    RabbitizerFlowGraphEdge *edges;
    size_t edgeCapacity;
    size_t edgeCount;

    RabbitizerFlowGraphDiagnostic *diagnostics;
    size_t diagnosticCapacity;
    size_t diagnosticCount;

    /*
     * false when the build failed (currently only on capacity exhaustion);
     * the arrays then hold a partial, still stably sorted report and must not
     * be treated as a complete graph.
     */
    bool complete;
} RabbitizerFlowGraph;

/*
 * Build a delay-slot aware control flow graph.
 *
 * - `words` holds `wordCount` instruction words, one per word, covering the
 *   contiguous, non-wrapping 32-bit region starting at `startAddress`.
 * - `entryAddresses` holds `entryCount` dispatch addresses inside that
 *   region. Duplicates and ordering do not affect the resulting graph.
 * - Address zero is a valid image address and gets no special treatment.
 * - The caller owns every buffer; no heap allocation is performed.
 *
 * Returns RAB_FG_STATUS_OK when the whole reachable graph was built and
 * RAB_FG_STATUS_CAPACITY when one of the arrays was exhausted. Per-path
 * problems (invalid words, missing slots, unsupported transfers, ...) are
 * reported as diagnostics without failing the whole build.
 */
NODISCARD
RabbitizerFlowGraphStatus RabbitizerFlowGraph_build(RabbitizerFlowGraph *self,
                                                    const uint32_t *words, size_t wordCount,
                                                    uint32_t startAddress,
                                                    const uint32_t *entryAddresses,
                                                    size_t entryCount);


#ifdef __cplusplus
}
#endif

#endif
