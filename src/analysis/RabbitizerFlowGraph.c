/* SPDX-FileCopyrightText: © 2024 Decompollaborate */
/* SPDX-License-Identifier: MIT */

#include "analysis/RabbitizerFlowGraph.h"

#include <stdlib.h>
#include <string.h>

#include "common/RabbitizerConfig.h"
#include "instructions/RabbitizerRegister.h"

/*
 * The builder never allocates heap memory. The caller-provided node array
 * doubles as the dispatch worklist: finalized nodes live at
 * [0, nodeCount), pending dispatch positions grow upwards from nodeCount.
 * The caller-provided edge array accumulates edge records, which are resolved
 * in place once every node is known.
 */

typedef struct RabbitizerFlowBuilder {
    RabbitizerFlowGraph *graph;

    const uint32_t *words;
    size_t wordCount;
    uint32_t startAddress;
    uint64_t endAddress;

    size_t stackCount;

    bool failedCapacity;
} RabbitizerFlowBuilder;

static bool rabFg_inRange(const RabbitizerFlowBuilder *builder, uint32_t address) {
    return (uint64_t)address >= builder->startAddress && (uint64_t)address < builder->endAddress;
}

static bool rabFg_isSupportedConditional(RabbitizerInstrId uniqueId) {
    switch (uniqueId) {
        case RABBITIZER_INSTR_ID_cpu_beq:
        case RABBITIZER_INSTR_ID_cpu_bne:
        case RABBITIZER_INSTR_ID_cpu_beql:
        case RABBITIZER_INSTR_ID_cpu_bnel:
        case RABBITIZER_INSTR_ID_cpu_blez:
        case RABBITIZER_INSTR_ID_cpu_blezl:
        case RABBITIZER_INSTR_ID_cpu_bgtz:
        case RABBITIZER_INSTR_ID_cpu_bgtzl:
        case RABBITIZER_INSTR_ID_cpu_bltz:
        case RABBITIZER_INSTR_ID_cpu_bgez:
        case RABBITIZER_INSTR_ID_cpu_bltzl:
        case RABBITIZER_INSTR_ID_cpu_bgezl:
            return true;

        default:
            return false;
    }
}

static bool rabFg_sameNode(const RabbitizerFlowGraphNode *node, const RabbitizerFlowGraphNode *other) {
    if (node->address != other->address || node->kind != other->kind) {
        return false;
    }
    if (node->kind == RAB_FG_NODE_KIND_DELAY_SLOT && node->branchAddr != other->branchAddr) {
        return false;
    }
    if (node->hasPendingTaken != other->hasPendingTaken ||
        (other->hasPendingTaken && node->pendingTaken != other->pendingTaken) ||
        node->hasPendingNotTaken != other->hasPendingNotTaken ||
        (other->hasPendingNotTaken && node->pendingNotTaken != other->pendingNotTaken)) {
        return false;
    }
    return true;
}

static bool rabFg_findNode(const RabbitizerFlowBuilder *builder, const RabbitizerFlowGraphNode *item) {
    const RabbitizerFlowGraph *graph = builder->graph;
    size_t i;

    /* Finalized nodes. */
    for (i = 0; i < graph->nodeCount; i++) {
        if (rabFg_sameNode(&graph->nodes[i], item)) {
            return true;
        }
    }
    /* Pending dispatch positions. */
    for (i = 0; i < builder->stackCount; i++) {
        if (rabFg_sameNode(&graph->nodes[graph->nodeCount + i], item)) {
            return true;
        }
    }
    return false;
}

static void rabFg_emitDiagnostic(RabbitizerFlowBuilder *builder, RabbitizerFlowGraphDiagnosticKind kind,
                                 uint32_t currentAddr, bool hasBranchAddr, uint32_t branchAddr) {
    RabbitizerFlowGraph *graph = builder->graph;
    size_t i;

    for (i = 0; i < graph->diagnosticCount; i++) {
        const RabbitizerFlowGraphDiagnostic *diag = &graph->diagnostics[i];

        if (diag->kind == kind && diag->currentAddr == currentAddr &&
            diag->hasBranchAddr == hasBranchAddr && (!hasBranchAddr || diag->branchAddr == branchAddr)) {
            return;
        }
    }

    if (graph->diagnosticCount >= graph->diagnosticCapacity) {
        builder->failedCapacity = true;
        return;
    }

    graph->diagnostics[graph->diagnosticCount++] = (RabbitizerFlowGraphDiagnostic){
        .kind = kind,
        .currentAddr = currentAddr,
        .hasBranchAddr = hasBranchAddr,
        .branchAddr = branchAddr,
    };
}

static void rabFg_emitEdge(RabbitizerFlowBuilder *builder, const RabbitizerFlowGraphNode *src,
                           RabbitizerFlowGraphEdgeKind kind, bool hasDstAddress, uint32_t dstAddress,
                           bool hasTargetReg, uint8_t targetReg, int linkReg, uint32_t returnSite) {
    RabbitizerFlowGraph *graph = builder->graph;
    RabbitizerFlowGraphEdge temp;
    size_t i;

    for (i = 0; i < graph->edgeCount; i++) {
        const RabbitizerFlowGraphEdge *other = &graph->edges[i];

        if (other->kind == kind && other->_srcAddress == src->address &&
            other->_srcIsDelaySlot == (src->kind == RAB_FG_NODE_KIND_DELAY_SLOT) &&
            other->_srcBranchAddr == src->branchAddr && other->hasDstAddress == hasDstAddress &&
            (!hasDstAddress || other->dstAddress == dstAddress) &&
            other->hasTargetReg == hasTargetReg && (!hasTargetReg || other->targetReg == targetReg) &&
            other->linkReg == linkReg && other->returnSite == returnSite) {
            return;
        }
    }

    if (graph->edgeCount >= graph->edgeCapacity) {
        builder->failedCapacity = true;
        rabFg_emitDiagnostic(builder, RAB_FG_DIAG_CAPACITY, src->address,
                             src->kind == RAB_FG_NODE_KIND_DELAY_SLOT, src->branchAddr);
        return;
    }

    temp = (RabbitizerFlowGraphEdge){
        .kind = kind,
        .srcNode = RAB_FG_INDEX_NONE,
        .dstNode = RAB_FG_INDEX_NONE,
        .hasDstAddress = hasDstAddress,
        .dstAddress = dstAddress,
        .hasTargetReg = hasTargetReg,
        .targetReg = targetReg,
        .linkReg = linkReg,
        .returnSite = returnSite,
        ._srcAddress = src->address,
        ._srcIsDelaySlot = src->kind == RAB_FG_NODE_KIND_DELAY_SLOT,
        ._srcBranchAddr = src->branchAddr,
    };
    graph->edges[graph->edgeCount++] = temp;
}

static bool rabFg_pushItem(RabbitizerFlowBuilder *builder, const RabbitizerFlowGraphNode *item) {
    RabbitizerFlowGraph *graph = builder->graph;

    if (rabFg_findNode(builder, item)) {
        return true;
    }

    if (graph->nodeCount + builder->stackCount >= graph->nodeCapacity) {
        builder->failedCapacity = true;
        rabFg_emitDiagnostic(builder, RAB_FG_DIAG_CAPACITY, item->address,
                             item->kind == RAB_FG_NODE_KIND_DELAY_SLOT, item->branchAddr);
        return false;
    }

    graph->nodes[graph->nodeCount + builder->stackCount] = *item;
    builder->stackCount++;
    return true;
}

static void rabFg_pushNormal(RabbitizerFlowBuilder *builder, uint32_t address) {
    RabbitizerFlowGraphNode item = {
        .address = address,
        .kind = RAB_FG_NODE_KIND_NORMAL,
        ._takenEdgeKind = RAB_FG_EDGE_KIND_FALLTHROUGH,
        ._notTakenEdgeKind = -1,
        ._hasTakenAddress = true,
        ._linkReg = -1,
    };

    rabFg_pushItem(builder, &item);
}

static void rabFg_checkTarget(RabbitizerFlowBuilder *builder, uint32_t branchAddr, uint32_t target) {
    if ((target & 0x3U) != 0) {
        rabFg_emitDiagnostic(builder, RAB_FG_DIAG_TARGET_MISALIGNED, branchAddr, true, branchAddr);
    } else if (!rabFg_inRange(builder, target)) {
        rabFg_emitDiagnostic(builder, RAB_FG_DIAG_TARGET_OUT_OF_REGION, branchAddr, true, branchAddr);
    }
}

/* J/JAL target computed against the real 32-bit PC, including address zero. */
static uint32_t rabFg_directJumpTarget(const RabbitizerInstruction *instr) {
    return (RAB_INSTR_GET_instr_index(instr) << 2) | ((instr->vram + 4U) & 0xF0000000U);
}

static void rabFg_enqueueTarget(RabbitizerFlowBuilder *builder, uint32_t target) {
    if ((target & 0x3U) == 0 && rabFg_inRange(builder, target)) {
        rabFg_pushNormal(builder, target);
    }
}

static void rabFg_processBranch(RabbitizerFlowBuilder *builder, const RabbitizerFlowGraphNode *context,
                                const RabbitizerInstruction *instr) {
    uint32_t branchAddr = context->address;
    uint32_t slotAddr = branchAddr + 4U;
    uint32_t pc8 = branchAddr + 8U;
    bool likely = RabbitizerInstrDescriptor_isBranchLikely(instr->descriptor);
    uint32_t takenTarget = RabbitizerInstruction_getBranchVramGeneric(instr);
    RabbitizerFlowGraphNode slot;

    rabFg_checkTarget(builder, branchAddr, takenTarget);

    if (!rabFg_inRange(builder, slotAddr)) {
        rabFg_emitDiagnostic(builder, RAB_FG_DIAG_MISSING_DELAY_SLOT, slotAddr, true, branchAddr);
        /* The annulled path of a branch-likely still reaches PC+8. */
        if (likely) {
            rabFg_emitEdge(builder, context, RAB_FG_EDGE_KIND_BRANCH_NOT_TAKEN, true, pc8, false, 0, -1, 0);
            rabFg_enqueueTarget(builder, pc8);
        }
        return;
    }

    slot = (RabbitizerFlowGraphNode){
        .address = slotAddr,
        .kind = RAB_FG_NODE_KIND_DELAY_SLOT,
        .hasBranchAddr = true,
        .branchAddr = branchAddr,
        .hasPendingTaken = true,
        .pendingTaken = takenTarget,
        .hasPendingNotTaken = !likely,
        .pendingNotTaken = pc8,
        ._takenEdgeKind = RAB_FG_EDGE_KIND_BRANCH_TAKEN,
        ._notTakenEdgeKind = likely ? -1 : RAB_FG_EDGE_KIND_BRANCH_NOT_TAKEN,
        ._hasTakenAddress = true,
        ._hasNotTakenAddress = !likely,
        ._linkReg = -1,
    };

    if (!rabFg_pushItem(builder, &slot)) {
        return;
    }
    rabFg_emitEdge(builder, context, RAB_FG_EDGE_KIND_DELAY_ENTRY, true, slotAddr, false, 0, -1, 0);

    if (likely) {
        /* Not-taken annuls the slot and goes straight to PC+8. The taken
         * outcome only becomes reachable if the slot dispatches. */
        rabFg_emitEdge(builder, context, RAB_FG_EDGE_KIND_BRANCH_NOT_TAKEN, true, pc8, false, 0, -1, 0);
        rabFg_enqueueTarget(builder, pc8);
    }
}

static void rabFg_processDirectJump(RabbitizerFlowBuilder *builder, const RabbitizerFlowGraphNode *context,
                                    const RabbitizerInstruction *instr, bool isCall) {
    uint32_t branchAddr = context->address;
    uint32_t slotAddr = branchAddr + 4U;
    uint32_t target = rabFg_directJumpTarget(instr);
    RabbitizerFlowGraphNode slot;

    rabFg_checkTarget(builder, branchAddr, target);

    if (!rabFg_inRange(builder, slotAddr)) {
        rabFg_emitDiagnostic(builder, RAB_FG_DIAG_MISSING_DELAY_SLOT, slotAddr, true, branchAddr);
        return;
    }

    slot = (RabbitizerFlowGraphNode){
        .address = slotAddr,
        .kind = RAB_FG_NODE_KIND_DELAY_SLOT,
        .hasBranchAddr = true,
        .branchAddr = branchAddr,
        .hasPendingTaken = true,
        .pendingTaken = target,
        ._takenEdgeKind = isCall ? RAB_FG_EDGE_KIND_CALL : RAB_FG_EDGE_KIND_JUMP,
        ._notTakenEdgeKind = -1,
        ._hasTakenAddress = true,
        ._linkReg = isCall ? (int)RABBITIZER_REG_GPR_O32_ra : -1,
        ._returnSite = branchAddr + 8U,
    };

    if (!rabFg_pushItem(builder, &slot)) {
        return;
    }
    rabFg_emitEdge(builder, context, RAB_FG_EDGE_KIND_DELAY_ENTRY, true, slotAddr, false, 0, -1, 0);
    /* The jump target is only reachable once the slot dispatches, and calls
     * are never followed into their callee. */
}

static void rabFg_processIndirectJump(RabbitizerFlowBuilder *builder, const RabbitizerFlowGraphNode *context,
                                      const RabbitizerInstruction *instr) {
    uint32_t branchAddr = context->address;
    uint32_t slotAddr = branchAddr + 4U;
    uint8_t rs = (uint8_t)RAB_INSTR_GET_rs(instr);
    bool isJalr = instr->uniqueId == RABBITIZER_INSTR_ID_cpu_jalr;
    bool isReturn;
    uint8_t rd = 0;
    int linkReg = -1;
    RabbitizerFlowGraphNode slot;

    if (isJalr) {
        rd = (uint8_t)RAB_INSTR_GET_rd(instr);
        if (rs == rd) {
            /* Restricted form: the link write and the target read collide. */
            rabFg_emitDiagnostic(builder, RAB_FG_DIAG_RESTRICTED_JALR, branchAddr, false, 0);
            return;
        }
        if (rd != 0) {
            linkReg = (int)rd;
        }
    }

    isReturn = !isJalr && rs == RABBITIZER_REG_GPR_O32_ra;

    if (!rabFg_inRange(builder, slotAddr)) {
        rabFg_emitDiagnostic(builder, RAB_FG_DIAG_MISSING_DELAY_SLOT, slotAddr, true, branchAddr);
        return;
    }

    slot = (RabbitizerFlowGraphNode){
        .address = slotAddr,
        .kind = RAB_FG_NODE_KIND_DELAY_SLOT,
        .hasBranchAddr = true,
        .branchAddr = branchAddr,
        .hasPendingTaken = true,
        ._takenEdgeKind = isJalr ? RAB_FG_EDGE_KIND_CALL
                                 : (isReturn ? RAB_FG_EDGE_KIND_RETURN : RAB_FG_EDGE_KIND_INDIRECT),
        ._notTakenEdgeKind = -1,
        /* The target is the register read at the branch; its runtime value is
         * unknown, so the outgoing edge carries no destination address. */
        ._hasTakenAddress = false,
        ._hasTargetReg = true,
        ._targetReg = rs,
        ._linkReg = linkReg,
        ._returnSite = branchAddr + 8U,
    };

    if (!rabFg_pushItem(builder, &slot)) {
        return;
    }
    rabFg_emitEdge(builder, context, RAB_FG_EDGE_KIND_DELAY_ENTRY, true, slotAddr, false, 0, -1, 0);
}

static void rabFg_processNormal(RabbitizerFlowBuilder *builder, const RabbitizerFlowGraphNode *context,
                                const RabbitizerInstruction *instr) {
    RabbitizerInstrId uniqueId = instr->uniqueId;

    if (rabFg_isSupportedConditional(uniqueId)) {
        rabFg_processBranch(builder, context, instr);
        return;
    }

    switch (uniqueId) {
        case RABBITIZER_INSTR_ID_cpu_j:
            rabFg_processDirectJump(builder, context, instr, false);
            return;

        case RABBITIZER_INSTR_ID_cpu_jal:
            rabFg_processDirectJump(builder, context, instr, true);
            return;

        case RABBITIZER_INSTR_ID_cpu_jr:
        case RABBITIZER_INSTR_ID_cpu_jalr:
            rabFg_processIndirectJump(builder, context, instr);
            return;

        default:
            break;
    }

    if (uniqueId == RABBITIZER_INSTR_ID_cpu_eret ||
        RabbitizerInstrDescriptor_isBranch(instr->descriptor) ||
        RabbitizerInstrDescriptor_isJump(instr->descriptor)) {
        /* Conditional REGIMM with link, coprocessor branches and friends. */
        rabFg_emitDiagnostic(builder, RAB_FG_DIAG_UNSUPPORTED_CONTROL, context->address, false, 0);
        return;
    }

    /* Plain instruction: sequential dispatch. */
    rabFg_emitEdge(builder, context, RAB_FG_EDGE_KIND_FALLTHROUGH, true, context->address + 4U, false, 0, -1, 0);
    rabFg_enqueueTarget(builder, context->address + 4U);
}

static void rabFg_processDelaySlot(RabbitizerFlowBuilder *builder, const RabbitizerFlowGraphNode *context,
                                   const RabbitizerInstruction *instr) {
    if (RabbitizerInstrDescriptor_isBranch(instr->descriptor) ||
        RabbitizerInstrDescriptor_isJump(instr->descriptor) ||
        instr->uniqueId == RABBITIZER_INSTR_ID_cpu_eret) {
        rabFg_emitDiagnostic(builder, RAB_FG_DIAG_CONTROL_IN_DELAY_SLOT, context->address, true,
                             context->branchAddr);
        return;
    }

    /* The branch decision was made before this instruction ran; writes to the
     * condition registers here cannot re-decide anything. */
    if (context->hasPendingTaken) {
        bool inRange = context->_hasTakenAddress && rabFg_inRange(builder, context->pendingTaken);

        rabFg_emitEdge(builder, context, (RabbitizerFlowGraphEdgeKind)context->_takenEdgeKind,
                       context->_hasTakenAddress, context->pendingTaken, context->_hasTargetReg,
                       context->_targetReg, context->_linkReg, context->_returnSite);
        /* Calls are recorded but never followed. */
        if (inRange && context->_takenEdgeKind != RAB_FG_EDGE_KIND_CALL) {
            rabFg_enqueueTarget(builder, context->pendingTaken);
        }
    }

    if (context->hasPendingNotTaken) {
        bool inRange = rabFg_inRange(builder, context->pendingNotTaken);

        rabFg_emitEdge(builder, context, (RabbitizerFlowGraphEdgeKind)context->_notTakenEdgeKind,
                       context->_hasNotTakenAddress, context->pendingNotTaken, false, 0, -1, 0);
        if (inRange) {
            rabFg_enqueueTarget(builder, context->pendingNotTaken);
        }
    }
}

static int rabFg_compareNodes(const void *a, const void *b) {
    const RabbitizerFlowGraphNode *na = a;
    const RabbitizerFlowGraphNode *nb = b;

    if (na->address != nb->address) {
        return na->address < nb->address ? -1 : 1;
    }
    if (na->kind != nb->kind) {
        return (int)na->kind - (int)nb->kind;
    }
    if (na->hasBranchAddr && na->branchAddr != nb->branchAddr) {
        return na->branchAddr < nb->branchAddr ? -1 : 1;
    }
    if (na->hasPendingTaken != nb->hasPendingTaken) {
        return (int)na->hasPendingTaken - (int)nb->hasPendingTaken;
    }
    if (na->hasPendingTaken && na->pendingTaken != nb->pendingTaken) {
        return na->pendingTaken < nb->pendingTaken ? -1 : 1;
    }
    if (na->hasPendingNotTaken != nb->hasPendingNotTaken) {
        return (int)na->hasPendingNotTaken - (int)nb->hasPendingNotTaken;
    }
    if (na->hasPendingNotTaken && na->pendingNotTaken != nb->pendingNotTaken) {
        return na->pendingNotTaken < nb->pendingNotTaken ? -1 : 1;
    }
    if (na->word != nb->word) {
        return na->word < nb->word ? -1 : 1;
    }
    if (na->uniqueId != nb->uniqueId) {
        return (int)na->uniqueId - (int)nb->uniqueId;
    }
    return 0;
}

static int rabFg_compareDiagnostics(const void *a, const void *b) {
    const RabbitizerFlowGraphDiagnostic *da = a;
    const RabbitizerFlowGraphDiagnostic *db = b;

    if (da->kind != db->kind) {
        return (int)da->kind - (int)db->kind;
    }
    if (da->hasBranchAddr != db->hasBranchAddr) {
        return (int)da->hasBranchAddr - (int)db->hasBranchAddr;
    }
    if (da->hasBranchAddr && da->branchAddr != db->branchAddr) {
        return da->branchAddr < db->branchAddr ? -1 : 1;
    }
    if (da->currentAddr != db->currentAddr) {
        return da->currentAddr < db->currentAddr ? -1 : 1;
    }
    return 0;
}

static size_t rabFg_lookupNode(const RabbitizerFlowGraph *graph, uint32_t address, bool isDelaySlot,
                               uint32_t branchAddr) {
    size_t lo = 0;
    size_t hi = graph->nodeCount;

    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        const RabbitizerFlowGraphNode *node = &graph->nodes[mid];
        int cmp;

        if (node->address != address) {
            cmp = node->address < address ? -1 : 1;
        } else if ((node->kind == RAB_FG_NODE_KIND_DELAY_SLOT) != isDelaySlot) {
            cmp = (int)(node->kind == RAB_FG_NODE_KIND_DELAY_SLOT) - (int)isDelaySlot;
        } else if (isDelaySlot && node->branchAddr != branchAddr) {
            cmp = node->branchAddr < branchAddr ? -1 : 1;
        } else {
            cmp = 0;
        }

        if (cmp < 0) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }

    if (lo < graph->nodeCount) {
        const RabbitizerFlowGraphNode *node = &graph->nodes[lo];

        if (node->address == address && (node->kind == RAB_FG_NODE_KIND_DELAY_SLOT) == isDelaySlot &&
            (!isDelaySlot || node->branchAddr == branchAddr)) {
            return lo;
        }
    }
    return RAB_FG_INDEX_NONE;
}

static int rabFg_compareEdges(const void *a, const void *b) {
    const RabbitizerFlowGraphEdge *ea = a;
    const RabbitizerFlowGraphEdge *eb = b;

    if (ea->srcNode != eb->srcNode) {
        return ea->srcNode < eb->srcNode ? -1 : 1;
    }
    if (ea->kind != eb->kind) {
        return (int)ea->kind - (int)eb->kind;
    }
    if (ea->dstNode != eb->dstNode) {
        return ea->dstNode < eb->dstNode ? -1 : 1;
    }
    if (ea->hasDstAddress != eb->hasDstAddress) {
        return (int)ea->hasDstAddress - (int)eb->hasDstAddress;
    }
    if (ea->hasDstAddress && ea->dstAddress != eb->dstAddress) {
        return ea->dstAddress < eb->dstAddress ? -1 : 1;
    }
    if (ea->hasTargetReg != eb->hasTargetReg) {
        return (int)ea->hasTargetReg - (int)eb->hasTargetReg;
    }
    if (ea->hasTargetReg && ea->targetReg != eb->targetReg) {
        return (int)ea->targetReg - (int)eb->targetReg;
    }
    if (ea->linkReg != eb->linkReg) {
        return ea->linkReg < eb->linkReg ? -1 : 1;
    }
    if (ea->returnSite != eb->returnSite) {
        return ea->returnSite < eb->returnSite ? -1 : 1;
    }
    return 0;
}

RabbitizerFlowGraphStatus RabbitizerFlowGraph_build(RabbitizerFlowGraph *self,
                                                    const uint32_t *words, size_t wordCount,
                                                    uint32_t startAddress,
                                                    const uint32_t *entryAddresses,
                                                    size_t entryCount) {
    RabbitizerFlowBuilder builder;
    RabbitizerInstruction instr;
    bool savedPseudos;
    RabbitizerFlowGraphStatus returnStatus = RAB_FG_STATUS_OK;
    size_t i;

    if (self == NULL || words == NULL || wordCount == 0 ||
        self->nodes == NULL || self->edges == NULL || self->diagnostics == NULL ||
        self->nodeCapacity == 0 || self->edgeCapacity == 0 || self->diagnosticCapacity == 0 ||
        (entryCount > 0 && entryAddresses == NULL)) {
        return RAB_FG_STATUS_INVALID_ARG;
    }

    if ((startAddress & 0x3U) != 0) {
        return RAB_FG_STATUS_INVALID_ARG;
    }

    /* A non-wrapping region cannot span past the 32-bit address space. */
    if ((uint64_t)startAddress + (uint64_t)wordCount * 4U > 0x100000000ULL) {
        return RAB_FG_STATUS_INVALID_ARG;
    }

    for (i = 0; i < entryCount; i++) {
        uint32_t entry = entryAddresses[i];

        if ((entry & 0x3U) != 0 || entry < startAddress ||
            (uint64_t)entry - startAddress >= (uint64_t)wordCount * 4U) {
            return RAB_FG_STATUS_INVALID_ARG;
        }
    }

    self->nodeCount = 0;
    self->edgeCount = 0;
    self->diagnosticCount = 0;
    self->complete = true;

    memset(&builder, 0, sizeof(builder));
    builder.graph = self;
    builder.words = words;
    builder.wordCount = wordCount;
    builder.startAddress = startAddress;
    builder.endAddress = (uint64_t)startAddress + (uint64_t)wordCount * 4U;

    /*
     * The graph is defined in terms of raw instruction identities, so pseudo
     * instruction remapping (beq->b, bgezal->bal, ...) must not influence it.
     */
    savedPseudos = RabbitizerConfig_Cfg.pseudos.enablePseudos;
    RabbitizerConfig_Cfg.pseudos.enablePseudos = false;

    /* Entry order and duplicates must not affect the canonical graph. */
    for (i = 0; i < entryCount; i++) {
        RabbitizerFlowGraphNode entry = {
            .address = entryAddresses[i],
            .kind = RAB_FG_NODE_KIND_NORMAL,
            ._takenEdgeKind = RAB_FG_EDGE_KIND_FALLTHROUGH,
            ._notTakenEdgeKind = -1,
            ._hasTakenAddress = true,
            ._linkReg = -1,
        };

        rabFg_pushItem(&builder, &entry);
    }

    while (builder.stackCount > 0) {
        RabbitizerFlowGraphNode *current;
        size_t topIndex;
        RabbitizerFlowGraphNode popped;
        size_t wordIndex;
        bool valid;

        /*
         * Swap-pop: finalized nodes occupy [0, nodeCount) and pending
         * dispatch positions occupy [nodeCount, nodeCount + stackCount).
         * Swapping the stack top into the first pending slot keeps both
         * regions contiguous without moving the whole pending stack.
         */
        topIndex = self->nodeCount + builder.stackCount - 1;
        popped = self->nodes[topIndex];
        builder.stackCount--;
        self->nodes[topIndex] = self->nodes[self->nodeCount];
        self->nodes[self->nodeCount] = popped;
        current = &self->nodes[self->nodeCount];
        self->nodeCount++;

        wordIndex = ((uint64_t)current->address - startAddress) / 4U;
        RabbitizerInstruction_init(&instr, words[wordIndex], current->address);
        RabbitizerInstruction_processUniqueId(&instr);
        valid = RabbitizerInstruction_isValid(&instr);

        current->word = instr.word;
        current->uniqueId = instr.uniqueId;

        if (!valid) {
            rabFg_emitDiagnostic(&builder, RAB_FG_DIAG_INVALID_INSTRUCTION, current->address,
                                 current->kind == RAB_FG_NODE_KIND_DELAY_SLOT, current->branchAddr);
            RabbitizerInstruction_destroy(&instr);
            continue;
        }

        if (current->kind == RAB_FG_NODE_KIND_DELAY_SLOT) {
            rabFg_processDelaySlot(&builder, current, &instr);
        } else {
            rabFg_processNormal(&builder, current, &instr);
        }

        RabbitizerInstruction_destroy(&instr);
    }

    RabbitizerConfig_Cfg.pseudos.enablePseudos = savedPseudos;

    /* Canonicalize nodes and diagnostics. */
    qsort(self->nodes, self->nodeCount, sizeof(*self->nodes), rabFg_compareNodes);
    qsort(self->diagnostics, self->diagnosticCount, sizeof(*self->diagnostics), rabFg_compareDiagnostics);

    /* Resolve edge endpoints against the sorted nodes. */
    for (i = 0; i < self->edgeCount; i++) {
        RabbitizerFlowGraphEdge *edge = &self->edges[i];
        bool dstIsDelaySlot = edge->kind == RAB_FG_EDGE_KIND_DELAY_ENTRY;

        edge->srcNode = rabFg_lookupNode(self, edge->_srcAddress, edge->_srcIsDelaySlot,
                                         edge->_srcBranchAddr);
        edge->dstNode = RAB_FG_INDEX_NONE;

        if (edge->hasDstAddress && (edge->dstAddress & 0x3U) == 0 &&
            (uint64_t)edge->dstAddress >= startAddress &&
            (uint64_t)edge->dstAddress < builder.endAddress) {
            /* A delay-entry edge always lands on the slot node owned by its
             * source branch; every other edge lands on a normal dispatch. */
            edge->dstNode = rabFg_lookupNode(self, edge->dstAddress, dstIsDelaySlot,
                                             dstIsDelaySlot ? edge->_srcAddress : 0);
        }
    }

    qsort(self->edges, self->edgeCount, sizeof(*self->edges), rabFg_compareEdges);

    if (builder.failedCapacity) {
        self->complete = false;
        returnStatus = RAB_FG_STATUS_CAPACITY;
    }

    return returnStatus;
}
