/*
 * Copyright (c) 2020 Bitdefender
 * SPDX-License-Identifier: Apache-2.0
 */
//
// Minimal C example for the dynamic instruction graph API.
//
// Ownership rules demonstrated here:
// 1. ShemuEmulateGraph fills a PSHEMU_GRAPH owned by the caller. The report is independent of the emulation
//    context and of every input buffer: once it exists, the shellcode, stack and scratch buffers may be freed and
//    the report stays readable.
// 2. The report must be released with ShemuGraphFree. ShemuGraphFree(NULL) is allowed.
//
// The program below is a tiny hand-written byte sequence: it sets ebx to the address of a "mov eax, imm32"
// instruction, rewrites that instruction's immediate, and jumps to it. The two versions of the instruction live at
// the same address with the same length but with different bytes, so the graph reports them as separate nodes.
//

#include "bdshemu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SHELLCODE_BASE      0x200000ull
#define STACK_BASE          0x100000ull
#define STACK_SIZE          8192u

//
// mov ebx, 0x20000E ; mov byte [rbx], 2 ; jmp 0x20000D ; nops ; mov eax, 1 ; mov byte [rbx], 1 ;
// jmp 0x20000D ; nop
//
static const unsigned char g_program[] =
{
    0xBB, 0x0E, 0x00, 0x20, 0x00,
    0xC6, 0x03, 0x02,
    0xEB, 0x03,
    0x90, 0x90, 0x90,
    0xB8, 0x01, 0x00, 0x00, 0x00,
    0xC6, 0x03, 0x01,
    0xEB, 0xF6,
    0x90,
};

static const char *
edge_kind_name(ND_UINT32 Kind)
{
    switch (Kind)
    {
    case SHEMU_GRAPH_EDGE_SEQUENTIAL:            return "sequential";
    case SHEMU_GRAPH_EDGE_CONDITIONAL_TAKEN:     return "cond-taken";
    case SHEMU_GRAPH_EDGE_CONDITIONAL_NOT_TAKEN: return "cond-not-taken";
    case SHEMU_GRAPH_EDGE_UNCONDITIONAL:         return "unconditional";
    case SHEMU_GRAPH_EDGE_CALL:                  return "call";
    case SHEMU_GRAPH_EDGE_RETURN:                return "return";
    default:                                     return "unknown";
    }
}

int
main(void)
{
    unsigned char *shellcode;
    unsigned char *stack;
    unsigned char *scratch;
    SHEMU_CONTEXT ctx;
    PSHEMU_GRAPH graph = NULL;
    SHEMU_STATUS status;

    shellcode = (unsigned char *)malloc(sizeof(g_program));
    stack = (unsigned char *)calloc(1, STACK_SIZE);
    scratch = (unsigned char *)calloc(1, STACK_SIZE + sizeof(g_program));

    if (NULL == shellcode || NULL == stack || NULL == scratch)
    {
        fprintf(stderr, "allocation failed\n");
        free(shellcode);
        free(stack);
        free(scratch);
        return 1;
    }

    memcpy(shellcode, g_program, sizeof(g_program));

    memset(&ctx, 0, sizeof(ctx));
    ctx.ArchType = SHEMU_ARCH_TYPE_X86;
    ctx.Shellcode = shellcode;
    ctx.ShellcodeSize = sizeof(g_program);
    ctx.ShellcodeBase = SHELLCODE_BASE;
    ctx.Stack = stack;
    ctx.StackBase = STACK_BASE;
    ctx.StackSize = STACK_SIZE;
    ctx.Intbuf = scratch;
    ctx.IntbufSize = STACK_SIZE + sizeof(g_program);
    ctx.Arch.X86.Mode = ND_CODE_64;
    ctx.Arch.X86.Ring = 3;
    ctx.Arch.X86.Registers.RegRip = SHELLCODE_BASE;
    ctx.Arch.X86.Registers.RegRsp = 0x101000;
    ctx.Arch.X86.Registers.RegFlags = 2;
    ctx.MaxInstructionsCount = 9;

    // Run emulation and build the graph in one call. Status and side effects are the same as ShemuEmulate.
    status = ShemuEmulateGraph(&ctx, &graph);
    if (NULL == graph)
    {
        fprintf(stderr, "ShemuEmulateGraph failed to produce a graph, status=%u\n", status);
        free(shellcode);
        free(stack);
        free(scratch);
        return 1;
    }

    printf("emulation status=%u, nodes=%llu, edges=%llu\n", status,
           (unsigned long long)ShemuGraphNodeCount(graph),
           (unsigned long long)ShemuGraphEdgeCount(graph));

    // The report no longer depends on the inputs: free them now, before reading the graph.
    free(shellcode);
    free(stack);
    free(scratch);
    memset(&ctx, 0, sizeof(ctx));

    for (ND_UINT64 index = 0; index < ShemuGraphNodeCount(graph); index++)
    {
        const SHEMU_GRAPH_NODE *node = ShemuGraphGetNode(graph, index);

        printf("node %llu: rip=0x%llx length=%u exec=%llu bytes=",
               (unsigned long long)index, (unsigned long long)node->Rip, node->Length,
               (unsigned long long)node->ExecutionCount);

        for (ND_UINT32 byteIndex = 0; byteIndex < node->Length; byteIndex++)
        {
            printf("%02x", node->InstructionBytes[byteIndex]);
        }

        printf("\n");
    }

    for (ND_UINT64 index = 0; index < ShemuGraphEdgeCount(graph); index++)
    {
        const SHEMU_GRAPH_EDGE *edge = ShemuGraphGetEdge(graph, index);

        printf("edge %llu: %llu -> %llu kind=%s count=%llu\n",
               (unsigned long long)index, (unsigned long long)edge->Source,
               (unsigned long long)edge->Target, edge_kind_name(edge->Kind),
               (unsigned long long)edge->Count);
    }

    if (ShemuGraphGetTermination(graph)->Present)
    {
        const SHEMU_GRAPH_TERMINATION *termination = ShemuGraphGetTermination(graph);

        printf("stopped: attempted=0x%llx reason=%u status=%u last-success-next=0x%llx\n",
               (unsigned long long)termination->AttemptedRip, termination->Reason,
               termination->Status, (unsigned long long)termination->LastSuccessNextRip);
    }

    // Always release the report. NULL is accepted as well.
    ShemuGraphFree(graph);

    return 0;
}
