/*
 * Copyright (c) 2026 Bitdefender
 * SPDX-License-Identifier: Apache-2.0
 */
//
// bdshemu_explore.c
//
// Counterfactual Jcc exploration built on top of the unchanged x86 emulator loop
// in bdshemu_x86.c. The engine owns a FIFO queue of independent path nodes; each
// node owns a deep copy of the SHEMU_CONTEXT plus its Shellcode/Stack/Intbuf
// buffers and per-path provenance tables. The emulator loop itself signals a fork
// at a designated ND_INS_Jcc (via the hooks declared in bdshemu_common.h) or a
// global dispatch-budget stop. Prefixes are executed once and fork children
// continue from snapshot state; the prefix is never replayed and the normal
// entry's instruction limit is never used to fake continuation.
//

#include "bdshemu.h"
#include "include/bdshemu_common.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>


// Internal allocation / control codes are shared with the emulator loop through
// bdshemu_common.h (SHEMU_EXPLORE_RC_FORK / SHEMU_EXPLORE_RC_BUDGET).
#define SHEMU_EXPLORE_RC_NO_MEMORY      ((SHEMU_STATUS)0x7E5A0003u)


//
// One queued/running exploration path. Every piece of state here is private to
// the path and is deep-copied at each fork.
//
typedef struct _SHEMU_EXPLORE_NODE
{
    // Fully independent emulation context. Ctx->Shellcode/Stack/Intbuf point at
    // the owned buffers below.
    SHEMU_CONTEXT       *Ctx;

    ND_UINT8            *Code;
    ND_UINT8            *Stack;
    ND_UINT8            *Intbuf;

    // Per-shellcode-byte write provenance. WriterRip[idx] == 0 means the byte
    // has never been committed by a write. Updated on every committed store,
    // including stores of the same value.
    ND_UINT64           *WriterRip;
    ND_UINT8            *Written;

    // Forced decision sequence from the entry (grows along fork ancestry).
    SHEMU_EXPLORE_DECISION *Decisions;
    ND_UINT32           DecisionCount;
    ND_UINT32           DecisionCap;

    // Omitted-fork records (capacity), in encounter order.
    SHEMU_EXPLORE_OMISSION *Omissions;
    ND_UINT32           OmissionCount;
    ND_UINT32           OmissionCap;

    // Append-only fetch/source events.
    SHEMU_EXPLORE_ORIGIN *Origins;
    ND_UINT32           OriginCount;
    ND_UINT32           OriginCap;

    // Designated offsets that have already forked on this path (each offset
    // forks at most once per path).
    ND_UINT64           *ForkedOffsets;
    ND_UINT32           ForkedCount;
    ND_UINT32           ForkedCap;

    // Outer dispatches already accounted for by ancestor segments (includes the
    // fork Jcc of the parent), and dispatches entered during this node's segment.
    ND_UINT64           BaseDispatches;
    ND_UINT64           SegDispatches;

} SHEMU_EXPLORE_NODE, *PSHEMU_EXPLORE_NODE;


//
// Per-exploration controller, reachable from the running SHEMU_CONTEXT through
// its internal ExploreCtl field.
//
typedef struct _SHEMU_EXPLORE_CTL
{
    const SHEMU_EXPLORE_PARAMS *Params;

    // Total outer dispatches entered across all segments of the exploration.
    ND_UINT64           GlobalDispatches;

    // Number of forks actually expanded (each adds one eventual leaf).
    ND_UINT64           ForksPerformed;

    // Node whose emulator segment is currently running.
    SHEMU_EXPLORE_NODE  *Current;

    // Set by the Jcc hook when a fork must be expanded.
    int                 ForkPending;
    ND_UINT64           ForkOffset;
    ND_UINT64           ForkJccRip;
    ND_UINT64           ForkFallRip;
    ND_UINT64           ForkTakenRip;

    // Set by the dispatch hook when the budget blocked the next dispatch.
    int                 BudgetStop;

} SHEMU_EXPLORE_CTL;


static void *
ExploreAlloc(
    size_t Size
    )
{
    void *p = malloc(Size == 0 ? 1 : Size);
    return p;
}


static void *
ExploreCalloc(
    size_t Size
    )
{
    void *p = calloc(Size == 0 ? 1 : Size, 1);
    return p;
}


static int
ExploreAddOverflow(
    ND_UINT64 A,
    ND_UINT64 B,
    ND_UINT64 *Result
    )
{
    if (B > (~(ND_UINT64)0 - A))
    {
        return 1;
    }

    *Result = A + B;
    return 0;
}


//
// Dynamic array append helpers. Return 0 on success, -1 on allocation failure.
//
static int
NodePushDecision(
    SHEMU_EXPLORE_NODE *Node,
    const SHEMU_EXPLORE_DECISION *Decision
    )
{
    if (Node->DecisionCount == Node->DecisionCap)
    {
        ND_UINT32 newCap = Node->DecisionCap ? Node->DecisionCap * 2 : 4;
        SHEMU_EXPLORE_DECISION *p = (SHEMU_EXPLORE_DECISION *)
            realloc(Node->Decisions, (size_t)newCap * sizeof(*p));
        if (ND_NULL == p)
        {
            return -1;
        }
        Node->Decisions = p;
        Node->DecisionCap = newCap;
    }

    Node->Decisions[Node->DecisionCount++] = *Decision;
    return 0;
}


static int
NodePushOmission(
    SHEMU_EXPLORE_NODE *Node,
    const SHEMU_EXPLORE_OMISSION *Omission
    )
{
    if (Node->OmissionCount == Node->OmissionCap)
    {
        ND_UINT32 newCap = Node->OmissionCap ? Node->OmissionCap * 2 : 4;
        SHEMU_EXPLORE_OMISSION *p = (SHEMU_EXPLORE_OMISSION *)
            realloc(Node->Omissions, (size_t)newCap * sizeof(*p));
        if (ND_NULL == p)
        {
            return -1;
        }
        Node->Omissions = p;
        Node->OmissionCap = newCap;
    }

    Node->Omissions[Node->OmissionCount++] = *Omission;
    return 0;
}


static int
NodePushOrigin(
    SHEMU_EXPLORE_NODE *Node,
    const SHEMU_EXPLORE_ORIGIN *Origin
    )
{
    if (Node->OriginCount == Node->OriginCap)
    {
        ND_UINT32 newCap = Node->OriginCap ? Node->OriginCap * 2 : 16;
        SHEMU_EXPLORE_ORIGIN *p = (SHEMU_EXPLORE_ORIGIN *)
            realloc(Node->Origins, (size_t)newCap * sizeof(*p));
        if (ND_NULL == p)
        {
            return -1;
        }
        Node->Origins = p;
        Node->OriginCap = newCap;
    }

    Node->Origins[Node->OriginCount++] = *Origin;
    return 0;
}


static int
NodePushForkedOffset(
    SHEMU_EXPLORE_NODE *Node,
    ND_UINT64 Offset
    )
{
    if (Node->ForkedCount == Node->ForkedCap)
    {
        ND_UINT32 newCap = Node->ForkedCap ? Node->ForkedCap * 2 : 8;
        ND_UINT64 *p = (ND_UINT64 *)realloc(Node->ForkedOffsets,
                                             (size_t)newCap * sizeof(*p));
        if (ND_NULL == p)
        {
            return -1;
        }
        Node->ForkedOffsets = p;
        Node->ForkedCap = newCap;
    }

    Node->ForkedOffsets[Node->ForkedCount++] = Offset;
    return 0;
}


static ND_BOOL
NodeHasForkedOffset(
    const SHEMU_EXPLORE_NODE *Node,
    ND_UINT64 Offset
    )
{
    ND_UINT32 i;

    for (i = 0; i < Node->ForkedCount; i++)
    {
        if (Node->ForkedOffsets[i] == Offset)
        {
            return ND_TRUE;
        }
    }

    return ND_FALSE;
}


//
// Create the root node as a deep copy of the caller context and its buffers.
// The caller's context and buffers are never touched.
//
static SHEMU_EXPLORE_NODE *
NodeCreateRoot(
    const SHEMU_CONTEXT *Initial
    )
{
    SHEMU_EXPLORE_NODE *node = (SHEMU_EXPLORE_NODE *)ExploreCalloc(sizeof(*node));
    if (ND_NULL == node)
    {
        return ND_NULL;
    }

    node->Ctx = (SHEMU_CONTEXT *)ExploreAlloc(sizeof(SHEMU_CONTEXT));
    if (ND_NULL == node->Ctx)
    {
        free(node);
        return ND_NULL;
    }
    memcpy(node->Ctx, Initial, sizeof(SHEMU_CONTEXT));

    node->Code = (ND_UINT8 *)ExploreAlloc((size_t)Initial->ShellcodeSize);
    node->Stack = (ND_UINT8 *)ExploreAlloc((size_t)Initial->StackSize);
    node->Intbuf = (ND_UINT8 *)ExploreAlloc((size_t)Initial->IntbufSize);
    node->WriterRip = (ND_UINT64 *)ExploreCalloc((size_t)Initial->ShellcodeSize * sizeof(ND_UINT64));
    node->Written = (ND_UINT8 *)ExploreCalloc((size_t)Initial->ShellcodeSize);

    if (ND_NULL == node->Code || ND_NULL == node->Stack || ND_NULL == node->Intbuf ||
        ND_NULL == node->WriterRip || ND_NULL == node->Written)
    {
        free(node->Code);
        free(node->Stack);
        free(node->Intbuf);
        free(node->WriterRip);
        free(node->Written);
        free(node->Ctx);
        free(node);
        return ND_NULL;
    }

    memcpy(node->Code, Initial->Shellcode, (size_t)Initial->ShellcodeSize);
    memcpy(node->Stack, Initial->Stack, (size_t)Initial->StackSize);
    memcpy(node->Intbuf, Initial->Intbuf, (size_t)Initial->IntbufSize);

    // Point the copied context at the private copies. Any integrator pointers are
    // cleared: the entry rejects non-NULL callbacks and Log anyway.
    node->Ctx->Shellcode = node->Code;
    node->Ctx->Stack = node->Stack;
    node->Ctx->Intbuf = node->Intbuf;
    node->Ctx->AuxData = ND_NULL;
    node->Ctx->LogContext = ND_NULL;
    node->Ctx->Log = ND_NULL;
    node->Ctx->AccessMemory = ND_NULL;
    node->Ctx->AccessShellcode = ND_NULL;
    node->Ctx->ExploreCtl = ND_NULL;

    return node;
}


//
// Release a node and everything it owns. Used for fork parents (their state has
// been copied into the two successors) and on allocation failure.
//
static void
NodeDestroy(
    SHEMU_EXPLORE_NODE *Node
    );


//
// Deep-copy a fork-state node into one successor and attach the new decision
// record. The parent context is at the common fork state: RegRip already points
// at the fall-through successor (the loop advances RIP before dispatching). For
// the taken successor RIP is set to the decoded target; everything else is copied
// byte-for-byte, so the two successors differ only in RIP and their records.
//
static SHEMU_EXPLORE_NODE *
NodeCloneFork(
    const SHEMU_EXPLORE_NODE *Parent,
    int Taken,
    const SHEMU_EXPLORE_CTL *Ctl,
    const SHEMU_EXPLORE_DECISION *Decision
    )
{
    SHEMU_EXPLORE_NODE *node = (SHEMU_EXPLORE_NODE *)ExploreCalloc(sizeof(*node));
    if (ND_NULL == node)
    {
        return ND_NULL;
    }

    node->Ctx = (SHEMU_CONTEXT *)ExploreAlloc(sizeof(SHEMU_CONTEXT));
    if (ND_NULL == node->Ctx)
    {
        free(node);
        return ND_NULL;
    }
    memcpy(node->Ctx, Parent->Ctx, sizeof(SHEMU_CONTEXT));

    node->Code = (ND_UINT8 *)ExploreAlloc((size_t)Parent->Ctx->ShellcodeSize);
    node->Stack = (ND_UINT8 *)ExploreAlloc((size_t)Parent->Ctx->StackSize);
    node->Intbuf = (ND_UINT8 *)ExploreAlloc((size_t)Parent->Ctx->IntbufSize);
    node->WriterRip = (ND_UINT64 *)ExploreAlloc(
        (size_t)Parent->Ctx->ShellcodeSize * sizeof(ND_UINT64));
    node->Written = (ND_UINT8 *)ExploreAlloc((size_t)Parent->Ctx->ShellcodeSize);

    if (ND_NULL == node->Code || ND_NULL == node->Stack || ND_NULL == node->Intbuf ||
        ND_NULL == node->WriterRip || ND_NULL == node->Written)
    {
        NodeDestroy(node);
        return ND_NULL;
    }

    memcpy(node->Code, Parent->Code, (size_t)Parent->Ctx->ShellcodeSize);
    memcpy(node->Stack, Parent->Stack, (size_t)Parent->Ctx->StackSize);
    memcpy(node->Intbuf, Parent->Intbuf, (size_t)Parent->Ctx->IntbufSize);
    memcpy(node->WriterRip, Parent->WriterRip,
           (size_t)Parent->Ctx->ShellcodeSize * sizeof(ND_UINT64));
    memcpy(node->Written, Parent->Written, (size_t)Parent->Ctx->ShellcodeSize);

    node->Ctx->Shellcode = node->Code;
    node->Ctx->Stack = node->Stack;
    node->Ctx->Intbuf = node->Intbuf;
    node->Ctx->ExploreCtl = ND_NULL;

    // Copy the per-path record chains.
    if (Parent->DecisionCount != 0)
    {
        node->Decisions = (SHEMU_EXPLORE_DECISION *)ExploreAlloc(
            (size_t)Parent->DecisionCount * sizeof(*node->Decisions));
        if (ND_NULL == node->Decisions)
        {
            NodeDestroy(node);
            return ND_NULL;
        }
        memcpy(node->Decisions, Parent->Decisions,
               (size_t)Parent->DecisionCount * sizeof(*node->Decisions));
        node->DecisionCount = Parent->DecisionCount;
        node->DecisionCap = Parent->DecisionCount;
    }

    if (Parent->OmissionCount != 0)
    {
        node->Omissions = (SHEMU_EXPLORE_OMISSION *)ExploreAlloc(
            (size_t)Parent->OmissionCount * sizeof(*node->Omissions));
        if (ND_NULL == node->Omissions)
        {
            NodeDestroy(node);
            return ND_NULL;
        }
        memcpy(node->Omissions, Parent->Omissions,
               (size_t)Parent->OmissionCount * sizeof(*node->Omissions));
        node->OmissionCount = Parent->OmissionCount;
        node->OmissionCap = Parent->OmissionCount;
    }

    if (Parent->OriginCount != 0)
    {
        node->Origins = (SHEMU_EXPLORE_ORIGIN *)ExploreAlloc(
            (size_t)Parent->OriginCount * sizeof(*node->Origins));
        if (ND_NULL == node->Origins)
        {
            NodeDestroy(node);
            return ND_NULL;
        }
        memcpy(node->Origins, Parent->Origins,
               (size_t)Parent->OriginCount * sizeof(*node->Origins));
        node->OriginCount = Parent->OriginCount;
        node->OriginCap = Parent->OriginCount;
    }

    if (Parent->ForkedCount != 0)
    {
        node->ForkedOffsets = (ND_UINT64 *)ExploreAlloc(
            (size_t)Parent->ForkedCount * sizeof(*node->ForkedOffsets));
        if (ND_NULL == node->ForkedOffsets)
        {
            NodeDestroy(node);
            return ND_NULL;
        }
        memcpy(node->ForkedOffsets, Parent->ForkedOffsets,
               (size_t)Parent->ForkedCount * sizeof(*node->ForkedOffsets));
        node->ForkedCount = Parent->ForkedCount;
        node->ForkedCap = Parent->ForkedCount;
    }

    // Ancestor segment dispatches (including the parent fork Jcc) become the
    // entry-relative base for this successor; this segment starts with zero.
    node->BaseDispatches = Parent->BaseDispatches + Parent->SegDispatches;
    node->SegDispatches = 0;

    if (NodePushDecision(node, Decision) != 0 ||
        NodePushForkedOffset(node, Ctl->ForkOffset) != 0)
    {
        NodeDestroy(node);
        return ND_NULL;
    }

    if (Taken)
    {
        node->Ctx->Arch.X86.Registers.RegRip = Ctl->ForkTakenRip;
    }
    // The not-taken successor already has RegRip == Ctl->ForkFallRip.

    return node;
}


//
// Release a node and everything it owns. Used for fork parents (their state has
// been copied into the two successors) and on allocation failure.
//
static void
NodeDestroy(
    SHEMU_EXPLORE_NODE *Node
    )
{
    if (ND_NULL == Node)
    {
        return;
    }

    free(Node->Code);
    free(Node->Stack);
    free(Node->Intbuf);
    free(Node->Ctx);
    free(Node->WriterRip);
    free(Node->Written);
    free(Node->Decisions);
    free(Node->Omissions);
    free(Node->Origins);
    free(Node->ForkedOffsets);
    free(Node);
}


//
// Append a node to the FIFO queue, growing the backing array as needed.
// Returns 0 on success, -1 on allocation failure.
//
static int
QueuePush(
    SHEMU_EXPLORE_NODE ***Queue,
    size_t *QueueCount,
    size_t *QueueCap,
    SHEMU_EXPLORE_NODE *Node
    )
{
    SHEMU_EXPLORE_NODE **newQueue;

    if (*QueueCount == *QueueCap)
    {
        size_t newCap = *QueueCap ? *QueueCap * 2 : 4;
        newQueue = (SHEMU_EXPLORE_NODE **)realloc(*Queue, newCap * sizeof(*newQueue));
        if (ND_NULL == newQueue)
        {
            return -1;
        }
        *Queue = newQueue;
        *QueueCap = newCap;
    }

    (*Queue)[(*QueueCount)++] = Node;
    return 0;
}


//
// Adopt a terminal node into the report as a leaf. The context and record arrays
// transfer ownership to the report; node-private provenance tables are released.
//
static SHEMU_STATUS
ReportAdoptLeaf(
    SHEMU_EXPLORE_REPORT *Report,
    SHEMU_EXPLORE_NODE *Node,
    SHEMU_EXPLORE_LEAF_REASON Reason,
    SHEMU_STATUS NativeStatus
    )
{
    SHEMU_EXPLORE_LEAF *leaves;
    SHEMU_EXPLORE_LEAF *leaf;

    leaves = (SHEMU_EXPLORE_LEAF *)realloc(Report->Leaves,
        (size_t)(Report->LeafCount + 1) * sizeof(*leaves));
    if (ND_NULL == leaves)
    {
        return SHEMU_EXPLORE_RC_NO_MEMORY;
    }
    Report->Leaves = leaves;

    leaf = &Report->Leaves[Report->LeafCount];
    memset(leaf, 0, sizeof(*leaf));

    leaf->Reason = Reason;
    leaf->NativeStatus = NativeStatus;
    leaf->DispatchCount = Node->BaseDispatches + Node->SegDispatches;

    // Transfer the full machine state and record chains.
    leaf->Context = Node->Ctx;
    Node->Ctx = ND_NULL;
    leaf->Decisions = Node->Decisions;
    leaf->DecisionCount = Node->DecisionCount;
    Node->Decisions = ND_NULL;
    Node->DecisionCount = 0;
    leaf->Omissions = Node->Omissions;
    leaf->OmissionCount = Node->OmissionCount;
    Node->Omissions = ND_NULL;
    Node->OmissionCount = 0;
    leaf->Origins = Node->Origins;
    leaf->OriginCount = Node->OriginCount;
    Node->Origins = ND_NULL;
    Node->OriginCount = 0;

    Report->LeafCount++;

    // Release node-only working tables and the wrapper. The buffers owned through
    // leaf->Context (Code/Stack/Intbuf) are freed by ShemuExploreFree.
    free(Node->WriterRip);
    free(Node->Written);
    free(Node->ForkedOffsets);
    free(Node);

    return SHEMU_SUCCESS;
}


//
// ---- Emulator hooks (see bdshemu_common.h) ----
//

SHEMU_STATUS
ShemuExploreHookDispatch(
    SHEMU_CONTEXT *Context
    )
{
    SHEMU_EXPLORE_CTL *ctl = (SHEMU_EXPLORE_CTL *)Context->ExploreCtl;

    if (ND_NULL == ctl)
    {
        return SHEMU_SUCCESS;
    }

    // The quota counts outer dispatches actually entered. When it is already
    // exhausted, block this dispatch and let the engine retain every state as a
    // budget leaf.
    if (ctl->GlobalDispatches >= ctl->Params->MaxDispatches)
    {
        ctl->BudgetStop = 1;
        return SHEMU_EXPLORE_RC_BUDGET;
    }

    ctl->GlobalDispatches++;
    if (ND_NULL != ctl->Current)
    {
        ctl->Current->SegDispatches++;
    }

    return SHEMU_SUCCESS;
}


SHEMU_STATUS
ShemuExploreHookJcc(
    SHEMU_CONTEXT *Context
    )
{
    SHEMU_EXPLORE_CTL *ctl = (SHEMU_EXPLORE_CTL *)Context->ExploreCtl;
    SHEMU_EXPLORE_NODE *node;
    INSTRUX *ins;
    ND_UINT64 jccRip, offset, fallRip, takenRip, rel;
    ND_UINT32 i;
    int designated = 0;

    if (ND_NULL == ctl)
    {
        return SHEMU_SUCCESS;
    }

    node = ctl->Current;
    ins = &Context->Arch.X86.Instruction;

    // The loop advances RIP by the instruction length before emulating, so the
    // Jcc's own RIP is RegRip - Length and the current RegRip is the
    // fall-through successor address.
    jccRip = Context->Arch.X86.Registers.RegRip - ins->Length;
    offset = jccRip - Context->ShellcodeBase;
    fallRip = Context->Arch.X86.Registers.RegRip;

    for (i = 0; i < ctl->Params->JccOffsetCount; i++)
    {
        if (ctl->Params->JccOffsets[i] == offset)
        {
            designated = 1;
            break;
        }
    }

    // Not a designated location, or this offset already forked on this path:
    // run the original concrete condition and loop handling.
    if (!designated || NodeHasForkedOffset(node, offset))
    {
        return SHEMU_SUCCESS;
    }

    // A performed fork increases the final leaf requirement by one: the current
    // single leaf slot becomes two. Require 1 + ForksPerformed + 1 <= MaxLeaves.
    if (ctl->ForksPerformed + 2 > ctl->Params->MaxLeaves)
    {
        SHEMU_EXPLORE_OMISSION omission;

        // Capacity exhausted for this fork: the current path continues with the
        // native decision (the Jcc case below runs unchanged), and the omission
        // is recorded on the path. Already-queued siblings are never removed.
        memset(&omission, 0, sizeof(omission));
        omission.Offset = offset;
        omission.JccRip = jccRip;
        omission.Reason = SHEMU_EXPLORE_OMIT_CAPACITY;

        if (NodePushOmission(node, &omission) != 0)
        {
            return SHEMU_ABORT_INVALID_PARAMETER;
        }

        return SHEMU_SUCCESS;
    }

    // Expand the fork. Compute the taken target with the same unsigned wrapping
    // arithmetic the emulator Jcc case uses (the decoder sign-extends Rel into
    // the ND_UINT64 field).
    rel = ins->Operands[0].Info.RelativeOffset.Rel;
    takenRip = fallRip + rel;

    ctl->ForkPending = 1;
    ctl->ForkOffset = offset;
    ctl->ForkJccRip = jccRip;
    ctl->ForkFallRip = fallRip;
    ctl->ForkTakenRip = takenRip;
    ctl->ForksPerformed++;

    return SHEMU_EXPLORE_RC_FORK;
}


void
ShemuExploreHookFetch(
    SHEMU_CONTEXT *Context,
    ND_UINT64 ExecRip,
    const ND_UINT8 *Bytes,
    ND_UINT32 Length
    )
{
    SHEMU_EXPLORE_CTL *ctl = (SHEMU_EXPLORE_CTL *)Context->ExploreCtl;
    SHEMU_EXPLORE_NODE *node;
    ND_UINT64 execOffset;
    ND_UINT32 i;

    if (ND_NULL == ctl || ND_NULL == ctl->Current)
    {
        return;
    }

    node = ctl->Current;
    execOffset = ExecRip - Context->ShellcodeBase;

    // Only bytes inside the final decoded instruction length are examined; the
    // up-to-16-byte fetch window beyond Length is prefetch data, not executed.
    for (i = 0; i < Length; i++)
    {
        ND_UINT64 idx = execOffset + i;
        SHEMU_EXPLORE_ORIGIN event;

        if (idx >= Context->ShellcodeSize)
        {
            break;
        }

        if (!node->Written[idx])
        {
            continue;
        }

        memset(&event, 0, sizeof(event));
        event.ExecRip = ExecRip;
        event.WriterRip = node->WriterRip[idx];
        event.ByteIndex = i;
        event.Value = Bytes[i];

        // Appending in byte order within the instruction and in dispatch order
        // across instructions gives the required event ordering. A failure here
        // cannot be surfaced mid-decode; the exploration allocations are tiny and
        // the store hook/engine treat OOM as a fatal status elsewhere.
        (void)NodePushOrigin(node, &event);
    }
}


void
ShemuExploreHookWrite(
    SHEMU_CONTEXT *Context,
    ND_UINT64 Gla,
    ND_UINT64 Size,
    const ND_UINT8 *Value
    )
{
    SHEMU_EXPLORE_CTL *ctl = (SHEMU_EXPLORE_CTL *)Context->ExploreCtl;
    SHEMU_EXPLORE_NODE *node;
    ND_UINT64 offset;
    ND_UINT64 writerRip;
    ND_UINT64 i;

    (void)Value;

    if (ND_NULL == ctl || ND_NULL == ctl->Current)
    {
        return;
    }

    node = ctl->Current;

    // This hook is only invoked for committed shellcode stores.
    if (!ShemuIsShellcodePtr(Context, Gla, Size))
    {
        return;
    }

    offset = Gla - Context->ShellcodeBase;

    // The loop has already advanced RIP past the writing instruction, so recover
    // the instruction RIP. For REP string operations all internal element writes
    // happen while the same REP instruction is current, so they all attribute to
    // that REP RIP.
    writerRip = Context->Arch.X86.Registers.RegRip -
                Context->Arch.X86.Instruction.Length;

    for (i = 0; i < Size; i++)
    {
        ND_UINT64 idx = offset + i;

        if (idx >= Context->ShellcodeSize)
        {
            break;
        }

        // Every committed byte is remembered; overwriting with the same value is
        // still a write and refreshes the last-writer RIP.
        node->Written[idx] = 1;
        node->WriterRip[idx] = writerRip;
    }
}


//
// Public API
//
SHEMU_STATUS
ShemuExplore(
    const SHEMU_CONTEXT *Initial,
    const SHEMU_EXPLORE_PARAMS *Params,
    SHEMU_EXPLORE_REPORT **Report
    )
{
    SHEMU_EXPLORE_REPORT *report = ND_NULL;
    SHEMU_EXPLORE_CTL ctl;
    SHEMU_EXPLORE_NODE **queue = ND_NULL;
    size_t queueCount = 0;
    size_t queueCap = 0;
    size_t queueHead = 0;
    SHEMU_EXPLORE_NODE *root = ND_NULL;
    SHEMU_STATUS status;

    if (ND_NULL == Report)
    {
        return SHEMU_ABORT_INVALID_PARAMETER;
    }
    *Report = ND_NULL;

    if (ND_NULL == Initial || ND_NULL == Params)
    {
        return SHEMU_ABORT_INVALID_PARAMETER;
    }

    // Supported scope: local-buffered x86-64 user mode.
    if (Initial->ArchType != SHEMU_ARCH_TYPE_X86 ||
        Initial->Arch.X86.Mode != ND_CODE_64 ||
        Initial->Arch.X86.Ring != 3)
    {
        return SHEMU_ABORT_INVALID_PARAMETER;
    }

    if (ND_NULL == Initial->Shellcode || ND_NULL == Initial->Stack || ND_NULL == Initial->Intbuf)
    {
        return SHEMU_ABORT_INVALID_PARAMETER;
    }

    if (Initial->ShellcodeSize == 0 || Initial->StackSize == 0 || Initial->IntbufSize == 0)
    {
        return SHEMU_ABORT_INVALID_PARAMETER;
    }

    // Intbuf must hold the stack bitmap followed by the shellcode bitmap, matching
    // the legacy entry's requirement. Check the sum without overflow.
    {
        ND_UINT64 requiredIntbuf;
        if (ExploreAddOverflow(Initial->StackSize, Initial->ShellcodeSize, &requiredIntbuf) ||
            Initial->IntbufSize < requiredIntbuf)
        {
            return SHEMU_ABORT_INVALID_PARAMETER;
        }
    }

    // The new entry owns all memory and determinism itself: external memory and
    // shellcode callbacks and tracing are rejected. The legacy ShemuEmulate keeps
    // supporting them.
    if (ND_NULL != Initial->AccessMemory ||
        ND_NULL != Initial->AccessShellcode ||
        ND_NULL != Initial->Log)
    {
        return SHEMU_ABORT_INVALID_PARAMETER;
    }

    if (0 != (Initial->Options & (SHEMU_OPT_DIRECT_MAPPED_SHELL |
                                  SHEMU_OPT_BYPASS_SELF_WRITES |
                                  SHEMU_OPT_STOP_ON_EXPLOIT)))
    {
        return SHEMU_ABORT_INVALID_PARAMETER;
    }

    if (Params->MaxLeaves < 1)
    {
        return SHEMU_ABORT_INVALID_PARAMETER;
    }

    if (Params->JccOffsetCount != 0 && ND_NULL == Params->JccOffsets)
    {
        return SHEMU_ABORT_INVALID_PARAMETER;
    }

    // Address interval validation: base + size must not overflow and the code and
    // stack virtual intervals must not overlap.
    {
        ND_UINT64 codeEnd, stackEnd;

        if (ExploreAddOverflow(Initial->ShellcodeBase, Initial->ShellcodeSize, &codeEnd) ||
            ExploreAddOverflow(Initial->StackBase, Initial->StackSize, &stackEnd))
        {
            return SHEMU_ABORT_INVALID_PARAMETER;
        }

        if (Initial->ShellcodeBase < stackEnd && Initial->StackBase < codeEnd)
        {
            return SHEMU_ABORT_INVALID_PARAMETER;
        }
    }

    report = (SHEMU_EXPLORE_REPORT *)ExploreCalloc(sizeof(*report));
    if (ND_NULL == report)
    {
        return SHEMU_EXPLORE_RC_NO_MEMORY;
    }
    report->MaxLeaves = Params->MaxLeaves;
    report->MaxDispatches = Params->MaxDispatches;

    memset(&ctl, 0, sizeof(ctl));
    ctl.Params = Params;
    ctl.GlobalDispatches = 0;
    ctl.ForksPerformed = 0;

    root = NodeCreateRoot(Initial);
    if (ND_NULL == root)
    {
        ShemuExploreFree(report);
        return SHEMU_EXPLORE_RC_NO_MEMORY;
    }

    // FIFO work queue of path nodes.
    queue = ND_NULL;
    queueCount = 0;
    queueCap = 0;
    if (QueuePush(&queue, &queueCount, &queueCap, root) != 0)
    {
        NodeDestroy(root);
        ShemuExploreFree(report);
        return SHEMU_EXPLORE_RC_NO_MEMORY;
    }

    while (queueHead < queueCount)
    {
        SHEMU_EXPLORE_NODE *node = queue[queueHead++];
        SHEMU_STATUS runStatus;

        ctl.Current = node;
        ctl.ForkPending = 0;
        ctl.BudgetStop = 0;
        node->SegDispatches = 0;
        node->Ctx->ExploreCtl = &ctl;

        // Reuse the exact existing emulator loop. No second interpreter is written:
        // CALL/RET/Jcc/REP and all detection logic run inside ShemuX86Emulate.
        runStatus = ShemuX86Emulate(node->Ctx);

        node->Ctx->ExploreCtl = ND_NULL;

        if (runStatus == SHEMU_EXPLORE_RC_FORK && ctl.ForkPending)
        {
            SHEMU_EXPLORE_DECISION notTaken;
            SHEMU_EXPLORE_DECISION taken;
            SHEMU_EXPLORE_NODE *ntNode;
            SHEMU_EXPLORE_NODE *tkNode;

            memset(&notTaken, 0, sizeof(notTaken));
            memset(&taken, 0, sizeof(taken));

            notTaken.Offset = ctl.ForkOffset;
            notTaken.JccRip = ctl.ForkJccRip;
            notTaken.TargetRip = ctl.ForkTakenRip;
            notTaken.Taken = 0;

            taken.Offset = ctl.ForkOffset;
            taken.JccRip = ctl.ForkJccRip;
            taken.TargetRip = ctl.ForkTakenRip;
            taken.Taken = 1;

            // Queue the fall-through child first, then the taken child, as required.
            ntNode = NodeCloneFork(node, 0, &ctl, &notTaken);
            tkNode = NodeCloneFork(node, 1, &ctl, &taken);

            if (ND_NULL == ntNode || ND_NULL == tkNode)
            {
                if (ND_NULL != ntNode)
                {
                    NodeDestroy(ntNode);
                }
                if (ND_NULL != tkNode)
                {
                    NodeDestroy(tkNode);
                }
                NodeDestroy(node);
                free(queue);
                ShemuExploreFree(report);
                return SHEMU_EXPLORE_RC_NO_MEMORY;
            }

            if (QueuePush(&queue, &queueCount, &queueCap, ntNode) != 0 ||
                QueuePush(&queue, &queueCount, &queueCap, tkNode) != 0)
            {
                NodeDestroy(ntNode);
                NodeDestroy(tkNode);
                NodeDestroy(node);
                free(queue);
                ShemuExploreFree(report);
                return SHEMU_EXPLORE_RC_NO_MEMORY;
            }

            // The parent's state now lives in the two snapshots.
            NodeDestroy(node);
        }
        else if (runStatus == SHEMU_EXPLORE_RC_BUDGET || ctl.BudgetStop)
        {
            // Quota exhausted on the current segment: keep the current state and
            // every queued state as budget leaves, dispatching nothing further.
            status = ReportAdoptLeaf(report, node, SHEMU_EXPLORE_LEAF_BUDGET, 0);
            if (SHEMU_SUCCESS != status)
            {
                NodeDestroy(node);
                free(queue);
                ShemuExploreFree(report);
                return status;
            }

            while (queueHead < queueCount)
            {
                SHEMU_EXPLORE_NODE *queued = queue[queueHead++];
                status = ReportAdoptLeaf(report, queued, SHEMU_EXPLORE_LEAF_BUDGET, 0);
                if (SHEMU_SUCCESS != status)
                {
                    NodeDestroy(queued);
                    while (queueHead < queueCount)
                    {
                        NodeDestroy(queue[queueHead++]);
                    }
                    free(queue);
                    ShemuExploreFree(report);
                    return status;
                }
            }

            break;
        }
        else
        {
            // Natural termination (emulator success or abort status).
            status = ReportAdoptLeaf(report, node, SHEMU_EXPLORE_LEAF_NATIVE, runStatus);
            if (SHEMU_SUCCESS != status)
            {
                NodeDestroy(node);
                free(queue);
                ShemuExploreFree(report);
                return status;
            }
        }
    }

    free(queue);

    report->GlobalDispatches = ctl.GlobalDispatches;
    report->ForkCount = ctl.ForksPerformed;

    *Report = report;
    return SHEMU_SUCCESS;
}


void
ShemuExploreFree(
    SHEMU_EXPLORE_REPORT *Report
    )
{
    ND_UINT32 i;

    if (ND_NULL == Report)
    {
        return;
    }

    for (i = 0; i < Report->LeafCount; i++)
    {
        SHEMU_EXPLORE_LEAF *leaf = &Report->Leaves[i];

        if (ND_NULL != leaf->Context)
        {
            free(leaf->Context->Shellcode);
            free(leaf->Context->Stack);
            free(leaf->Context->Intbuf);
            free(leaf->Context);
        }

        free(leaf->Decisions);
        free(leaf->Omissions);
        free(leaf->Origins);
    }

    free(Report->Leaves);
    free(Report);
}
