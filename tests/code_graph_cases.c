#include "../support/init.h"
#include "../support/check.h"
#include <string.h>

#define BASE        0x200000ull
#define STACK_BASE  0x100000ull
#define STACK_SIZE  8192u

typedef struct NodeView
{
    ND_UINT64 Rip;
    ND_UINT32 Length;
    ND_UINT32 Transfer;
    ND_UINT64 ExecutionCount;
    ND_UINT8  Bytes[ND_MAX_INSTRUCTION_LENGTH];
} NodeView;

typedef struct EdgeView
{
    ND_UINT64 Source;
    ND_UINT64 Target;
    ND_UINT32 Kind;
    ND_UINT64 Count;
} EdgeView;

typedef struct Run
{
    SHEMU_STATUS Status;
    ND_UINT64 Flags;
    PSHEMU_GRAPH Graph;
    unsigned char Stack[STACK_SIZE];
} Run;

static void
run_case(Run *r, unsigned char *code, size_t codeSize, ND_UINT64 maxInstructions, ShemuMemAccess accessMemory)
{
    unsigned char *scratch = (unsigned char *)malloc(STACK_SIZE + codeSize);
    SHEMU_CONTEXT c;

    TASK_CHECK(scratch != NULL);

    memset(r->Stack, 0, sizeof(r->Stack));
    memset(scratch, 0, STACK_SIZE + codeSize);
    init_context(&c, code, codeSize, r->Stack, scratch);
    c.MaxInstructionsCount = maxInstructions;
    c.AccessMemory = accessMemory;

    r->Status = ShemuEmulateGraph(&c, &r->Graph);
    r->Flags = c.Flags;

    free(scratch);
}

static void
free_run(Run *r)
{
    ShemuGraphFree(r->Graph);
    r->Graph = NULL;
}

static NodeView
node_at(const Run *r, ND_UINT64 index)
{
    const SHEMU_GRAPH_NODE *n;
    NodeView v;

    memset(&v, 0, sizeof(v));
    n = ShemuGraphGetNode(r->Graph, index);
    TASK_CHECK(n != NULL);
    v.Rip = n->Rip;
    v.Length = n->Length;
    v.Transfer = n->Transfer;
    v.ExecutionCount = n->ExecutionCount;
    memcpy(v.Bytes, n->InstructionBytes, ND_MAX_INSTRUCTION_LENGTH);
    return v;
}

static EdgeView
edge_at(const Run *r, ND_UINT64 index)
{
    const SHEMU_GRAPH_EDGE *e;
    EdgeView v;

    memset(&v, 0, sizeof(v));
    e = ShemuGraphGetEdge(r->Graph, index);
    TASK_CHECK(e != NULL);
    v.Source = e->Source;
    v.Target = e->Target;
    v.Kind = e->Kind;
    v.Count = e->Count;
    return v;
}

//
// Look up a node by its original RIP and exact bytes. Returns the node index, or -1.
//
static ND_SINT64
find_node(const Run *r, ND_UINT64 rip, const unsigned char *bytes, unsigned length)
{
    for (ND_UINT64 i = 0; i < ShemuGraphNodeCount(r->Graph); i++)
    {
        const SHEMU_GRAPH_NODE *n = ShemuGraphGetNode(r->Graph, i);

        if (n->Rip == rip && n->Length == length && memcmp(n->InstructionBytes, bytes, length) == 0)
        {
            return (ND_SINT64)i;
        }
    }

    return -1;
}

//
// Look up an edge by source and target node indices. Returns the edge index, or -1.
//
static ND_SINT64
find_edge(const Run *r, ND_UINT64 source, ND_UINT64 target, ND_UINT32 kind)
{
    for (ND_UINT64 i = 0; i < ShemuGraphEdgeCount(r->Graph); i++)
    {
        const SHEMU_GRAPH_EDGE *e = ShemuGraphGetEdge(r->Graph, i);

        if (e->Source == source && e->Target == target && e->Kind == kind)
        {
            return (ND_SINT64)i;
        }
    }

    return -1;
}

//
// The core scenario: a short program writes the immediate byte of an instruction, jumps to it, then restores the
// original byte and jumps back. The same address is executed with two different immediates, same length. The nodes
// must stay separate, and the node bytes must be snapshots taken at decode time.
//
// Layout (base 0x200000):
//   0x00: BB 0E 00 20 00   mov ebx, 0x20000E      (address of the target's immediate byte)
//   0x05: C6 03 02         mov byte [rbx], 2
//   0x08: EB 03            jmp 0x20000D
//   0x0A: 90 90 90         nops (never executed)
//   0x0D: B8 01 00 00 00   mov eax, 1             (version with immediate 1)
//   0x12: C6 03 01         mov byte [rbx], 1
//   0x15: EB F6            jmp 0x20000D
//   0x17: 90               nop
//
static const unsigned char VersionProgram[] =
{
    /* 0x00 */ 0xBB, 0x0E, 0x00, 0x20, 0x00,              /* mov ebx, 0x20000E       */
    /* 0x05 */ 0xC6, 0x03, 0x02,                          /* mov byte [rbx], 2       */
    /* 0x08 */ 0xEB, 0x03,                                /* jmp 0x20000D            */
    /* 0x0A */ 0x90, 0x90, 0x90,                          /* nops                    */
    /* 0x0D */ 0xB8, 0x01, 0x00, 0x00, 0x00,              /* mov eax, 1              */
    /* 0x12 */ 0xC6, 0x03, 0x01,                          /* mov byte [rbx], 1       */
    /* 0x15 */ 0xEB, 0xF6,                                /* jmp 0x20000D            */
    /* 0x17 */ 0x90,                                      /* nop                     */
};

#define VERSION_TARGET_OFFSET   0x0D
#define VERSION_IMMEDIATE_OFFSET (VERSION_TARGET_OFFSET + 1)

static const unsigned char VersionOneBytes[5] = { 0xB8, 0x01, 0x00, 0x00, 0x00 };
static const unsigned char VersionTwoBytes[5] = { 0xB8, 0x02, 0x00, 0x00, 0x00 };

//
// Case 1: the same address is executed with two different immediates, same length, during one run. The two versions
// are distinct nodes. When the original bytes are executed once more they merge back into the first node and its
// execution count grows; the first node's byte copy is unaffected by the later writes.
//
static void
case_same_address_different_immediate(void)
{
    Run r;
    unsigned char code[sizeof(VersionProgram)];
    ND_SINT64 first, second;
    const SHEMU_GRAPH_TERMINATION *t;

    memcpy(code, VersionProgram, sizeof(code));
    // mov ebx; mov byte 2; jmp; mov eax (v2); mov byte 1; jmp; mov eax (v1); mov byte 1; jmp; mov eax (v1).
    // The final dispatch executes version 1 again, so it must merge with the earlier version-1 node.
    run_case(&r, code, sizeof(code), 10, NULL);
    TASK_CHECK(r.Status == SHEMU_SUCCESS);

    // Version 2 at 0x20000D (written before the first jump), then version 1 at the same address after the restore.
    first = find_node(&r, BASE + VERSION_TARGET_OFFSET, VersionOneBytes, 5);
    second = find_node(&r, BASE + VERSION_TARGET_OFFSET, VersionTwoBytes, 5);
    TASK_CHECK(first >= 0);
    TASK_CHECK(second >= 0);
    TASK_CHECK(first != second);

    // The same address and the same length, but the bytes differ, so they are separate nodes.
    TASK_CHECK(node_at(&r, (ND_UINT64)first).Rip == BASE + VERSION_TARGET_OFFSET);
    TASK_CHECK(node_at(&r, (ND_UINT64)second).Rip == BASE + VERSION_TARGET_OFFSET);
    TASK_CHECK(node_at(&r, (ND_UINT64)first).Length == 5);
    TASK_CHECK(node_at(&r, (ND_UINT64)second).Length == 5);
    TASK_CHECK(memcmp(node_at(&r, (ND_UINT64)first).Bytes, VersionOneBytes, 5) == 0);
    TASK_CHECK(memcmp(node_at(&r, (ND_UINT64)second).Bytes, VersionTwoBytes, 5) == 0);

    // Version 1 was executed twice (restored, then executed again): same address and bytes merge into one node.
    TASK_CHECK(node_at(&r, (ND_UINT64)first).ExecutionCount == 2);
    TASK_CHECK(node_at(&r, (ND_UINT64)second).ExecutionCount == 1);

    // The graph holds exactly the seven distinct instructions involved (both mov eax versions included).
    TASK_CHECK(ShemuGraphNodeCount(r.Graph) == 7);

    // The self-write detection is not disturbed by graph building.
    TASK_CHECK(r.Flags & SHEMU_FLAG_WRITE_SELF);

    // The run ended at the instruction limit; the prefix is queryable and the stop is recorded.
    t = ShemuGraphGetTermination(r.Graph);
    TASK_CHECK(t != NULL);
    TASK_CHECK(t->Present == ND_TRUE);
    TASK_CHECK(t->Reason == SHEMU_GRAPH_STOP_INSTRUCTION_LIMIT);

    free_run(&r);
}

//
// Case 2: a conditional branch whose target is exactly the sequential next address is still a taken conditional
// edge. The not-taken side is never executed and must not appear.
//
//   0: 85 C0         test eax, eax
//   2: 74 00         jz  +0   (target == 4, the sequential next address)
//   4: 90            nop
//   5: C3            ret (no stack value, but the branch outcome is what matters)
//
static const unsigned char CondNextProgram[] =
{
    /* 0x00 */ 0x85, 0xC0,        /* test eax, eax */
    /* 0x02 */ 0x74, 0x00,        /* jz +0 (next address) */
    /* 0x04 */ 0x90,             /* nop */
    /* 0x05 */ 0x90,             /* nop */
};

static void
case_conditional_to_next_address(void)
{
    Run r;
    unsigned char code[sizeof(CondNextProgram)];
    ND_SINT64 jzNode, nopNode;
    ND_SINT64 e;

    // Budget for test, jz, and the nop at the branch target (which is the sequential next address).
    memcpy(code, CondNextProgram, sizeof(code));
    run_case(&r, code, sizeof(code), 3, NULL);

    // The emulator's test instruction sets ZF based on eax=0, so JZ is taken.
    TASK_CHECK(r.Status == SHEMU_SUCCESS);
    jzNode = find_node(&r, BASE + 2, code + 2, 2);
    TASK_CHECK(jzNode >= 0);
    nopNode = find_node(&r, BASE + 4, code + 4, 1);
    TASK_CHECK(nopNode >= 0);

    // The edge is conditional-taken, even though source+2 equals target (addresses are consecutive).
    e = find_edge(&r, (ND_UINT64)jzNode, (ND_UINT64)nopNode, SHEMU_GRAPH_EDGE_CONDITIONAL_TAKEN);
    TASK_CHECK(e >= 0);
    TASK_CHECK(edge_at(&r, (ND_UINT64)e).Count == 1);

    // No conditional-not-taken edge exists between those nodes, and neither side of the branch was synthesised:
    // the graph holds exactly the three dispatched instructions.
    TASK_CHECK(find_edge(&r, (ND_UINT64)jzNode, (ND_UINT64)nopNode, SHEMU_GRAPH_EDGE_CONDITIONAL_NOT_TAKEN) < 0);
    TASK_CHECK(ShemuGraphNodeCount(r.Graph) == 3);
    free_run(&r);
}

//
// Case 3: near call / ret.
//   0: E8 05 00 00 00   call 0x20000A
//   5: 90               nop
//   6: 90               nop
//   7: 90               nop
//   8: 90               nop
//   9: 90               nop
//   A: B8 07 00 00 00   mov eax, 7
//   F: C3               ret
//
static const unsigned char CallProgram[] =
{
    /* 0x00 */ 0xE8, 0x05, 0x00, 0x00, 0x00,  /* call 0x20000A */
    /* 0x05 */ 0x90,                          /* nop */
    /* 0x06 */ 0x90,
    /* 0x07 */ 0x90,
    /* 0x08 */ 0x90,
    /* 0x09 */ 0x90,
    /* 0x0A */ 0xB8, 0x07, 0x00, 0x00, 0x00,  /* mov eax, 7 */
    /* 0x0F */ 0xC3,                          /* ret */
};

static void
case_call_and_return(void)
{
    Run r;
    unsigned char code[sizeof(CallProgram)];
    ND_SINT64 callNode, targetNode, retNode, nopNode;
    ND_SINT64 e;

    memcpy(code, CallProgram, sizeof(code));
    // Budget: call, mov, ret, nop. The ret target is the instruction right after the call.
    run_case(&r, code, sizeof(code), 4, NULL);

    TASK_CHECK(r.Status == SHEMU_SUCCESS);
    callNode = find_node(&r, BASE + 0, code + 0, 5);
    targetNode = find_node(&r, BASE + 0xA, code + 0xA, 5);
    retNode = find_node(&r, BASE + 0xF, code + 0xF, 1);
    nopNode = find_node(&r, BASE + 5, code + 5, 1);
    TASK_CHECK(callNode >= 0);
    TASK_CHECK(targetNode >= 0);
    TASK_CHECK(retNode >= 0);
    TASK_CHECK(nopNode >= 0);

    e = find_edge(&r, (ND_UINT64)callNode, (ND_UINT64)targetNode, SHEMU_GRAPH_EDGE_CALL);
    TASK_CHECK(e >= 0);
    TASK_CHECK(edge_at(&r, (ND_UINT64)e).Count == 1);

    e = find_edge(&r, (ND_UINT64)targetNode, (ND_UINT64)retNode, SHEMU_GRAPH_EDGE_SEQUENTIAL);
    TASK_CHECK(e >= 0);

    e = find_edge(&r, (ND_UINT64)retNode, (ND_UINT64)nopNode, SHEMU_GRAPH_EDGE_RETURN);
    TASK_CHECK(e >= 0);

    TASK_CHECK(node_at(&r, (ND_UINT64)callNode).Transfer == SHEMU_GRAPH_NODE_CALL);
    TASK_CHECK(node_at(&r, (ND_UINT64)retNode).Transfer == SHEMU_GRAPH_NODE_RETURN);
    TASK_CHECK(ShemuGraphNodeCount(r.Graph) == 4);
    free_run(&r);
}

//
// Case 4: unconditional branch edge kind.
//   0: EB 00   jmp +0 -> jumps to the next address, still an unconditional edge.
//   2: 90      nop
//
static const unsigned char JmpProgram[] =
{
    /* 0x00 */ 0xEB, 0x00,      /* jmp +0 */
    /* 0x02 */ 0x90,             /* nop */
};

static void
case_unconditional_to_next_address(void)
{
    Run r;
    unsigned char code[sizeof(JmpProgram)];
    ND_SINT64 jmpNode, nopNode, e;

    memcpy(code, JmpProgram, sizeof(code));
    run_case(&r, code, sizeof(code), 2, NULL);
    TASK_CHECK(r.Status == SHEMU_SUCCESS);
    jmpNode = find_node(&r, BASE + 0, code + 0, 2);
    nopNode = find_node(&r, BASE + 2, code + 2, 1);
    TASK_CHECK(jmpNode >= 0);
    TASK_CHECK(nopNode >= 0);
    e = find_edge(&r, (ND_UINT64)jmpNode, (ND_UINT64)nopNode, SHEMU_GRAPH_EDGE_UNCONDITIONAL);
    TASK_CHECK(e >= 0);
    TASK_CHECK(find_edge(&r, (ND_UINT64)jmpNode, (ND_UINT64)nopNode, SHEMU_GRAPH_EDGE_SEQUENTIAL) < 0);
    free_run(&r);
}

//
// Case 5: a successful prefix followed by a rejected memory access. The prefix stays queryable; one termination
// record describes the rejected instruction. No edge points into the rejected instruction.
//
//   0: B8 78 56 34 12      mov eax, 0x12345678
//   5: 8B 00               mov eax, dword [rax]   -> external access, denied
//
static const unsigned char DeniedProgram[] =
{
    /* 0x00 */ 0xB8, 0x78, 0x56, 0x34, 0x12,   /* mov eax, 0x12345678 */
    /* 0x05 */ 0x8B, 0x00,                     /* mov eax, [rax]      */
};

static ND_BOOL
deny_all_memory(void *ShemuContext, ND_UINT64 Gla, ND_SIZET Size, ND_UINT8 *Buffer, ND_BOOL Store)
{
    (void)ShemuContext;
    (void)Gla;
    (void)Size;
    (void)Buffer;
    (void)Store;
    return ND_FALSE;
}

static void
case_successful_prefix_then_denied_access(void)
{
    Run r;
    unsigned char code[sizeof(DeniedProgram)];
    ND_SINT64 movNode, deniedNode;
    const SHEMU_GRAPH_TERMINATION *t;

    memcpy(code, DeniedProgram, sizeof(code));
    run_case(&r, code, sizeof(code), 8, deny_all_memory);

    // The failure is reported like a regular ShemuEmulate run.
    TASK_CHECK(r.Status == SHEMU_ABORT_GLA_OUTSIDE);

    // The prefix node was already recorded and stays queryable.
    movNode = find_node(&r, BASE + 0, code + 0, 5);
    TASK_CHECK(movNode >= 0);
    TASK_CHECK(node_at(&r, (ND_UINT64)movNode).ExecutionCount == 1);

    // The rejected instruction never became a node.
    deniedNode = find_node(&r, BASE + 5, code + 5, 2);
    TASK_CHECK(deniedNode < 0);
    TASK_CHECK(ShemuGraphNodeCount(r.Graph) == 1);
    TASK_CHECK(ShemuGraphEdgeCount(r.Graph) == 0);

    // One termination record, with the attempted address, original status and the previous next RIP.
    t = ShemuGraphGetTermination(r.Graph);
    TASK_CHECK(t != NULL);
    TASK_CHECK(t->Present == ND_TRUE);
    TASK_CHECK(t->AttemptedRip == BASE + 5);
    TASK_CHECK(t->Status == SHEMU_ABORT_GLA_OUTSIDE);
    TASK_CHECK(t->Reason == SHEMU_GRAPH_STOP_MEMORY_ACCESS_DENIED);
    TASK_CHECK(t->LastSuccessNextRip == BASE + 5);

    free_run(&r);
}

//
// Case 6: normal instruction-limit stop is recorded, and the successful node count is exact (not InstructionsCount).
// REP string iterations are not split into nodes.
//
static const unsigned char RepStosProgram[] =
{
    /* 0x00 */ 0xBF, 0x00, 0x00, 0x10, 0x00,   /* mov edi, 0x100000 (inside the virtual stack) */
    /* 0x05 */ 0xB9, 0x03, 0x00, 0x00, 0x00,   /* mov ecx, 3        */
    /* 0x0A */ 0xB8, 0x41, 0x00, 0x00, 0x00,   /* mov eax, 'A'      */
    /* 0x0F */ 0xF3, 0xAA,                     /* rep stosb         */
    /* 0x11 */ 0x90,                           /* nop               */
};

static void
case_instruction_limit_and_rep_granularity(void)
{
    Run r;
    unsigned char code[sizeof(RepStosProgram)];
    const SHEMU_GRAPH_TERMINATION *t;

    memcpy(code, RepStosProgram, sizeof(code));
    // The rep stosb performs three iterations; the budget lets all of them plus the trailing nop complete.
    run_case(&r, code, sizeof(code), 8, NULL);
    TASK_CHECK(r.Status == SHEMU_SUCCESS);

    // mov edi, mov ecx, mov eax, rep stosb, nop = 5 nodes. InstructionsCount is 8 because it also counts the two
    // extra REP iterations, which must not become separate nodes.
    TASK_CHECK(ShemuGraphNodeCount(r.Graph) == 5);
    TASK_CHECK(find_node(&r, BASE + 0x0F, code + 0x0F, 2) >= 0);
    TASK_CHECK(find_node(&r, BASE + 0x11, code + 0x11, 1) >= 0);

    t = ShemuGraphGetTermination(r.Graph);
    TASK_CHECK(t != NULL);
    TASK_CHECK(t->Present == ND_TRUE);
    TASK_CHECK(t->Reason == SHEMU_GRAPH_STOP_INSTRUCTION_LIMIT);
    TASK_CHECK(t->Status == SHEMU_SUCCESS);

    free_run(&r);
}

//
// Case 7: unsupported instruction aborts, prefix stays queryable, termination carries the attempted address.
//   0: 90      nop
//   1: 0F 0B   ud2 (decodes, but cannot be emulated)
//
static const unsigned char Ud2Program[] =
{
    /* 0x00 */ 0x90,             /* nop         */
    /* 0x01 */ 0x0F, 0x0B,       /* ud2         */
};

static void
case_unsupported_instruction(void)
{
    Run r;
    unsigned char code[sizeof(Ud2Program)];
    const SHEMU_GRAPH_TERMINATION *t;

    memcpy(code, Ud2Program, sizeof(code));
    run_case(&r, code, sizeof(code), 8, NULL);

    TASK_CHECK(r.Status == SHEMU_ABORT_CANT_EMULATE);
    TASK_CHECK(ShemuGraphNodeCount(r.Graph) == 1);
    TASK_CHECK(find_node(&r, BASE + 0, code + 0, 1) >= 0);
    TASK_CHECK(find_node(&r, BASE + 1, code + 1, 2) < 0);

    t = ShemuGraphGetTermination(r.Graph);
    TASK_CHECK(t != NULL);
    TASK_CHECK(t->Present == ND_TRUE);
    TASK_CHECK(t->AttemptedRip == BASE + 1);
    TASK_CHECK(t->Status == SHEMU_ABORT_CANT_EMULATE);
    TASK_CHECK(t->Reason == SHEMU_GRAPH_STOP_CANT_EMULATE);
    TASK_CHECK(t->LastSuccessNextRip == BASE + 1);
    free_run(&r);
}

//
// Case 7b: an invalid encoding aborts decoding. The prefix node is kept and the termination reports the decode
// failure at the attempted address, with the next RIP from the last success.
//
//   0: 90      nop
//   1: 06      invalid in 64-bit mode (push es)
//
static const unsigned char BadDecodeProgram[] =
{
    /* 0x00 */ 0x90,
    /* 0x01 */ 0x06,
};

static void
case_invalid_decode(void)
{
    Run r;
    unsigned char code[sizeof(BadDecodeProgram)];
    const SHEMU_GRAPH_TERMINATION *t;

    memcpy(code, BadDecodeProgram, sizeof(code));
    run_case(&r, code, sizeof(code), 8, NULL);

    TASK_CHECK(r.Status == SHEMU_ABORT_DECODE_ERROR);
    TASK_CHECK(ShemuGraphNodeCount(r.Graph) == 1);
    TASK_CHECK(find_node(&r, BASE + 0, code + 0, 1) >= 0);

    t = ShemuGraphGetTermination(r.Graph);
    TASK_CHECK(t != NULL);
    TASK_CHECK(t->Present == ND_TRUE);
    TASK_CHECK(t->AttemptedRip == BASE + 1);
    TASK_CHECK(t->Status == SHEMU_ABORT_DECODE_ERROR);
    TASK_CHECK(t->Reason == SHEMU_GRAPH_STOP_DECODE_ERROR);
    TASK_CHECK(t->LastSuccessNextRip == BASE + 1);

    free_run(&r);
}

//
// Case 7c: execution leaving the code area (RIP outside the shellcode) is a termination, not a fabricated node.
//
static const unsigned char RipOutsideProgram[] =
{
    /* 0x00 */ 0xEB, 0x7F,      /* jmp far outside the tiny shellcode */
};

static void
case_rip_outside(void)
{
    Run r;
    unsigned char code[sizeof(RipOutsideProgram)];
    const SHEMU_GRAPH_TERMINATION *t;

    memcpy(code, RipOutsideProgram, sizeof(code));
    run_case(&r, code, sizeof(code), 8, NULL);

    TASK_CHECK(r.Status == SHEMU_ABORT_RIP_OUTSIDE);
    // The jump itself completed successfully, so exactly one node exists: the instruction after it never did.
    TASK_CHECK(ShemuGraphNodeCount(r.Graph) == 1);

    t = ShemuGraphGetTermination(r.Graph);
    TASK_CHECK(t != NULL);
    TASK_CHECK(t->Present == ND_TRUE);
    TASK_CHECK(t->Status == SHEMU_ABORT_RIP_OUTSIDE);
    TASK_CHECK(t->Reason == SHEMU_GRAPH_STOP_RIP_OUTSIDE);

    free_run(&r);
}

//
// Case 7d: an instruction which decodes but is not emulated (LEAVE is unsupported). The prefix is kept and the
// termination reason is the unsupported-instruction class.
//
static const unsigned char UnsupportedProgram[] =
{
    /* 0x00 */ 0x90,      /* nop    */
    /* 0x01 */ 0xC9,      /* leave  */
};

static void
case_unsupported_encodable_instruction(void)
{
    Run r;
    unsigned char code[sizeof(UnsupportedProgram)];
    const SHEMU_GRAPH_TERMINATION *t;

    memcpy(code, UnsupportedProgram, sizeof(code));
    run_case(&r, code, sizeof(code), 8, NULL);

    TASK_CHECK(r.Status == SHEMU_ABORT_INSTRUX_NOT_SUPPORTED);
    TASK_CHECK(ShemuGraphNodeCount(r.Graph) == 1);
    TASK_CHECK(find_node(&r, BASE + 1, code + 1, 1) < 0);

    t = ShemuGraphGetTermination(r.Graph);
    TASK_CHECK(t != NULL);
    TASK_CHECK(t->Present == ND_TRUE);
    TASK_CHECK(t->AttemptedRip == BASE + 1);
    TASK_CHECK(t->Status == SHEMU_ABORT_INSTRUX_NOT_SUPPORTED);
    TASK_CHECK(t->Reason == SHEMU_GRAPH_STOP_UNSUPPORTED_INSTRUCTION);
    TASK_CHECK(t->LastSuccessNextRip == BASE + 1);

    free_run(&r);
}

//
// Case 8: direct mapped shellcode keeps the existing behavior (self writes forced to bypass). The same address is
// only ever observed with its original bytes: no artificial second version appears.
//
static unsigned char g_directCode[sizeof(VersionProgram)];

static ND_BOOL
direct_access_shellcode(void *ShemuContext, ND_UINT64 Gla, ND_SIZET Size, ND_UINT8 *Buffer, ND_BOOL Store)
{
    ND_UINT64 offset = Gla - BASE;

    (void)ShemuContext;

    if (offset + Size > sizeof(g_directCode))
    {
        return ND_FALSE;
    }

    if (Store)
    {
        // Direct mapped shellcode must never be modified; discard the store.
        return ND_TRUE;
    }

    memcpy(Buffer, g_directCode + offset, Size);
    return ND_TRUE;
}

static void
case_direct_mapped_keeps_bypass(void)
{
    SHEMU_CONTEXT c;
    PSHEMU_GRAPH g = NULL;
    unsigned char stack[STACK_SIZE];
    unsigned char scratch[STACK_SIZE + sizeof(g_directCode)];
    const SHEMU_GRAPH_NODE *n;
    ND_UINT64 selfWrittenNodes = 0;

    memcpy(g_directCode, VersionProgram, sizeof(g_directCode));

    memset(stack, 0, sizeof(stack));
    memset(scratch, 0, sizeof(scratch));
    init_context(&c, g_directCode, sizeof(g_directCode), stack, scratch);

    // Direct mapped mode requires AccessShellcode, and must force BYPASS_SELF_WRITES.
    c.Options = SHEMU_OPT_DIRECT_MAPPED_SHELL;
    c.AccessShellcode = direct_access_shellcode;
    c.MaxInstructionsCount = 4;

    TASK_CHECK(ShemuEmulateGraph(&c, &g) == SHEMU_SUCCESS);
    TASK_CHECK((c.Options & SHEMU_OPT_BYPASS_SELF_WRITES) != 0);
    TASK_CHECK((ShemuGraphGetOptions(g) & SHEMU_OPT_BYPASS_SELF_WRITES) != 0);

    for (ND_UINT64 i = 0; i < ShemuGraphNodeCount(g); i++)
    {
        n = ShemuGraphGetNode(g, i);

        if (n->Rip == BASE + VERSION_TARGET_OFFSET && n->Length == 5)
        {
            // The bound instruction is still the original "mov eax, 1": no new byte version was created.
            TASK_CHECK(memcmp(n->InstructionBytes, VersionOneBytes, 5) == 0);
            selfWrittenNodes++;
        }
    }

    TASK_CHECK(selfWrittenNodes >= 1);
    ShemuGraphFree(g);
}

//
// Case 9: parity between ShemuEmulate and ShemuEmulateGraph. Registers, flags, memory, detection flags and status
// must be identical, and the legacy entry point must not build a graph.
//
static void
case_parity_with_plain_emulate(void)
{
    unsigned char codeA[sizeof(VersionProgram)];
    unsigned char codeB[sizeof(VersionProgram)];
    unsigned char stackA[STACK_SIZE], stackB[STACK_SIZE];
    unsigned char *scratchA, *scratchB;
    SHEMU_CONTEXT a, b;
    const SHEMU_GRAPH_NODE *nA, *nB;
    PSHEMU_GRAPH g = NULL;
    SHEMU_STATUS sa, sb;

    // The shellcode is self-modifying, so each run gets its own private copy of the input buffer.
    memcpy(codeA, VersionProgram, sizeof(codeA));
    memcpy(codeB, VersionProgram, sizeof(codeB));

    scratchA = (unsigned char *)malloc(STACK_SIZE + sizeof(codeA));
    scratchB = (unsigned char *)malloc(STACK_SIZE + sizeof(codeB));
    TASK_CHECK(scratchA != NULL && scratchB != NULL);

    memset(stackA, 0, sizeof(stackA));
    memset(stackB, 0, sizeof(stackB));
    memset(scratchA, 0, STACK_SIZE + sizeof(codeA));
    memset(scratchB, 0, STACK_SIZE + sizeof(codeB));

    init_context(&a, codeA, sizeof(codeA), stackA, scratchA);
    init_context(&b, codeB, sizeof(codeB), stackB, scratchB);
    a.MaxInstructionsCount = b.MaxInstructionsCount = 6;

    sa = ShemuEmulate(&a);
    sb = ShemuEmulateGraph(&b, &g);
    TASK_CHECK(sa == sb);

    TASK_CHECK(memcmp(&a.Arch.X86.Registers, &b.Arch.X86.Registers, sizeof(SHEMU_X86_GPR_REGS)) == 0);
    TASK_CHECK(memcmp(stackA, stackB, sizeof(stackA)) == 0);
    TASK_CHECK(a.Flags == b.Flags);
    TASK_CHECK(a.InstructionsCount == b.InstructionsCount);
    TASK_CHECK(a.UniqueCount == b.UniqueCount);
    TASK_CHECK(memcmp(codeA, codeB, sizeof(codeA)) == 0);

    // The legacy entry point built no graph; GraphContext was never installed.
    TASK_CHECK(a.GraphContext == NULL);
    TASK_CHECK(a.Flags & SHEMU_FLAG_WRITE_SELF);
    TASK_CHECK(g != NULL);

    // Each successful instruction recorded once; the two mov-eax versions coexist.
    TASK_CHECK(ShemuGraphNodeCount(g) == ShemuGraphEdgeCount(g) + 1);
    nA = ShemuGraphGetNode(g, 0);
    nB = ShemuGraphGetNode(g, ShemuGraphNodeCount(g) - 1);
    TASK_CHECK(nA != NULL && nB != NULL);
    TASK_CHECK(nA->Rip == BASE && nA->Length == 5);
    TASK_CHECK(nB->Rip == BASE + 0x15 && nB->Length == 2);
    // A run stopped after six dispatches has just reached version 2; version 1 was not executed in this run.
    TASK_CHECK(ShemuGraphNodeCount(g) == 6);

    ShemuGraphFree(g);
    free(scratchA);
    free(scratchB);
}

//
// Case 10: storage ownership. The report must remain readable after the inputs (code, stack, scratch) are freed.
//
static void
case_report_outlives_inputs(void)
{
    PSHEMU_GRAPH g = NULL;
    unsigned char *code, *stack, *scratch;
    SHEMU_CONTEXT c;
    SHEMU_STATUS st;
    const SHEMU_GRAPH_NODE *n;

    code = (unsigned char *)malloc(sizeof(VersionProgram));
    stack = (unsigned char *)malloc(STACK_SIZE);
    scratch = (unsigned char *)malloc(STACK_SIZE + sizeof(VersionProgram));
    TASK_CHECK(code != NULL && stack != NULL && scratch != NULL);

    memcpy(code, VersionProgram, sizeof(VersionProgram));
    memset(stack, 0, STACK_SIZE);
    memset(scratch, 0, STACK_SIZE + sizeof(VersionProgram));
    init_context(&c, code, sizeof(VersionProgram), stack, scratch);
    c.MaxInstructionsCount = 2;

    st = ShemuEmulateGraph(&c, &g);
    TASK_CHECK(st == SHEMU_SUCCESS);
    TASK_CHECK(g != NULL);

    free(code);
    free(stack);
    free(scratch);
    memset(&c, 0, sizeof(c));

    // Still readable after the inputs are gone. The first two dispatches are "mov ebx, 0x20000E" and
    // "mov byte [rbx], 2".
    TASK_CHECK(ShemuGraphNodeCount(g) == 2);
    n = ShemuGraphGetNode(g, 0);
    TASK_CHECK(n != NULL);
    TASK_CHECK(n->Rip == BASE);
    TASK_CHECK(n->Length == 5);
    TASK_CHECK(n->ExecutionCount == 1);
    TASK_CHECK(memcmp(n->InstructionBytes, VersionProgram, 5) == 0);
    TASK_CHECK(ShemuGraphGetNode(g, 99) == NULL);

    ShemuGraphFree(g);

    // Freeing NULL is allowed.
    ShemuGraphFree(NULL);

    // A graph pointer initialized to NULL is ignored too.
    g = NULL;
    ShemuGraphFree(g);
}

//
// Case 11: node bytes are snapshots taken at decode time. The program executes "mov eax, 1" and then rewrites that
// very instruction's own immediate in the local shellcode buffer, without executing the new version. The live
// buffer changes; the node keeps the bytes it was decoded from.
//
static const unsigned char SnapshotProgram[] =
{
    /* 0x00 */ 0xB8, 0x01, 0x00, 0x00, 0x00,   /* mov eax, 1 (immediate byte at 0x01)   */
    /* 0x05 */ 0xBB, 0x01, 0x00, 0x20, 0x00,   /* mov ebx, 0x200001                     */
    /* 0x0A */ 0xC6, 0x03, 0x99,              /* mov byte [rbx], 0x99 (rewrites the mov) */
    /* 0x0D */ 0xEB, 0x05,                    /* jmp 0x200014 (skip a re-execution)    */
    /* 0x0F */ 0x90, 0x90, 0x90, 0x90, 0x90, /* padding                               */
    /* 0x14 */ 0x90,                          /* nop                                   */
};

static void
case_copied_bytes_are_snapshots(void)
{
    Run r;
    unsigned char code[sizeof(SnapshotProgram)];
    ND_SINT64 movNode;
    const SHEMU_GRAPH_NODE *n;

    memcpy(code, SnapshotProgram, sizeof(code));
    run_case(&r, code, sizeof(code), 5, NULL);
    TASK_CHECK(r.Status == SHEMU_SUCCESS);

    // The node for "mov eax, 1" holds the bytes decoded before the self-write.
    movNode = find_node(&r, BASE + 0x00, SnapshotProgram + 0x00, 5);
    TASK_CHECK(movNode >= 0);
    n = ShemuGraphGetNode(r.Graph, (ND_UINT64)movNode);
    TASK_CHECK(n != NULL);
    TASK_CHECK(memcmp(n->InstructionBytes, SnapshotProgram, 5) == 0);

    // The live shellcode buffer was modified by the program, but the node did not follow it.
    TASK_CHECK(code[0x01] == 0x99);
    TASK_CHECK(n->InstructionBytes[1] == 0x01);

    // No second version of the instruction was ever executed, so no extra node appeared.
    TASK_CHECK(find_node(&r, BASE + 0x00, code + 0x00, 5) < 0);
    TASK_CHECK(ShemuGraphNodeCount(r.Graph) == 5);

    free_run(&r);
}

const TaskCase task_cases[] =
{
    { "same_address_different_immediate", case_same_address_different_immediate },
    { "conditional_to_next_address", case_conditional_to_next_address },
    { "call_and_return", case_call_and_return },
    { "unconditional_to_next_address", case_unconditional_to_next_address },
    { "successful_prefix_then_denied_access", case_successful_prefix_then_denied_access },
    { "instruction_limit_and_rep_granularity", case_instruction_limit_and_rep_granularity },
    { "unsupported_instruction", case_unsupported_instruction },
    { "invalid_decode", case_invalid_decode },
    { "unsupported_encodable_instruction", case_unsupported_encodable_instruction },
    { "rip_outside", case_rip_outside },
    { "direct_mapped_keeps_bypass", case_direct_mapped_keeps_bypass },
    { "parity_with_plain_emulate", case_parity_with_plain_emulate },
    { "report_outlives_inputs", case_report_outlives_inputs },
    { "copied_bytes_are_snapshots", case_copied_bytes_are_snapshots },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
