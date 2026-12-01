/*
 * Copyright (c) 2026 Bitdefender
 * SPDX-License-Identifier: Apache-2.0
 *
 * explore_demo.c - minimal demonstration of the ShemuExplore counterfactual
 * Jcc exploration API.
 *
 * The hand-written x86-64 shellcode is the same one used by task_support/baseline.c:
 *
 *   0x100000: 85 C0                test eax, eax
 *   0x100002: 74 07                jz  0x10000B        ; designated offset 2
 *   0x100004: C6 05 01000000 2A    mov byte [rip+1], 0x2A  ; overwrite imm at 0x10000C
 *   0x10000B: B8 07000000          mov eax, 7
 *   0x100010: 0F 0B                ud2
 *
 * The designated Jcc at relative offset 2 is forked regardless of the concrete
 * flags: the fall-through leaf executes the self-modifying store and then runs
 * the modified immediate (eax = 42, provenance event for byte 0x10000C), while
 * the taken leaf jumps straight to the original "mov eax, 7" (eax = 7, no
 * provenance). Both leaves are independent owned copies; the caller's context
 * and buffers are never modified.
 *
 * Build with the project CMake (see docs/ShemuExplore.md), or directly:
 *   cc -std=c11 -Iinc examples/explore_demo.c \
 *      .task-build/cmake/libbdshemu.a .task-build/cmake/libbddisasm.a \
 *      -o explore_demo
 *
 * This program only decodes/interprets machine code through bdshemu; it never
 * executes the shellcode bytes.
 */

#include "bdshemu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void print_origin(const SHEMU_EXPLORE_ORIGIN *o)
{
    printf("      origin execRip=0x%016llx byte=%u value=0x%02X writerRip=0x%016llx\n",
           (unsigned long long)o->ExecRip,
           (unsigned)o->ByteIndex,
           (unsigned)o->Value,
           (unsigned long long)o->WriterRip);
}

static void print_leaf(const SHEMU_EXPLORE_LEAF *leaf, unsigned index)
{
    const SHEMU_CONTEXT *ctx = leaf->Context;
    unsigned i;

    printf("  leaf %u: reason=%s nativeStatus=%u dispatches=%llu finalRip=0x%016llx\n",
           index,
           leaf->Reason == SHEMU_EXPLORE_LEAF_BUDGET ? "budget" : "native",
           (unsigned)leaf->NativeStatus,
           (unsigned long long)leaf->DispatchCount,
           (unsigned long long)ctx->Arch.X86.Registers.RegRip);

    printf("    decisions (%u):", leaf->DecisionCount);
    for (i = 0; i < leaf->DecisionCount; i++)
    {
        const SHEMU_EXPLORE_DECISION *d = &leaf->Decisions[i];
        printf(" [off=0x%llx jcc=0x%llx %s -> 0x%llx]",
               (unsigned long long)d->Offset,
               (unsigned long long)d->JccRip,
               d->Taken ? "taken" : "fall",
               (unsigned long long)d->TargetRip);
    }
    printf("\n");

    printf("    omissions (%u):", leaf->OmissionCount);
    for (i = 0; i < leaf->OmissionCount; i++)
    {
        printf(" [off=0x%llx reason=%u]",
               (unsigned long long)leaf->Omissions[i].Offset,
               (unsigned)leaf->Omissions[i].Reason);
    }
    printf("\n");

    printf("    rax=0x%016llx flags=0x%016llx selfWrite=%s code[0x0C]=0x%02X\n",
           (unsigned long long)ctx->Arch.X86.Registers.RegRax,
           (unsigned long long)ctx->Flags,
           (ctx->Flags & SHEMU_FLAG_WRITE_SELF) ? "yes" : "no",
           (unsigned)ctx->Shellcode[0x0C]);

    printf("    origins (%u):\n", leaf->OriginCount);
    for (i = 0; i < leaf->OriginCount; i++)
    {
        print_origin(&leaf->Origins[i]);
    }
}

int main(void)
{
    /* Hand-written x86-64 machine code (see header comment). */
    unsigned char code[] = {
        0x85, 0xC0,                                   /* test eax, eax */
        0x74, 0x07,                                   /* jz  0x10000B  */
        0xC6, 0x05, 0x01, 0x00, 0x00, 0x00, 0x2A,     /* mov byte [rip+1], 42 */
        0xB8, 0x07, 0x00, 0x00, 0x00,                 /* mov eax, 7 */
        0x0F, 0x0B                                    /* ud2 */
    };
    enum { CODE_SIZE = sizeof(code) };
    enum { STACK_SIZE = 8192 };

    unsigned char *stack = (unsigned char *)calloc(1, STACK_SIZE);
    unsigned char *internal = (unsigned char *)calloc(1, CODE_SIZE + STACK_SIZE);
    SHEMU_CONTEXT initial;
    SHEMU_EXPLORE_PARAMS params;
    SHEMU_EXPLORE_REPORT *report = NULL;
    const ND_UINT64 jccOffsets[] = { 0x2 };
    SHEMU_STATUS status;

    if (stack == NULL || internal == NULL)
    {
        fprintf(stderr, "allocation failed\n");
        free(stack);
        free(internal);
        return 1;
    }

    memset(&initial, 0, sizeof(initial));
    initial.ArchType = SHEMU_ARCH_TYPE_X86;
    initial.Arch.X86.Mode = ND_CODE_64;
    initial.Arch.X86.Ring = 3;
    initial.Shellcode = code;
    initial.Stack = stack;
    initial.Intbuf = internal;
    initial.ShellcodeBase = 0x100000;
    initial.StackBase = 0x200000;
    initial.ShellcodeSize = CODE_SIZE;
    initial.StackSize = STACK_SIZE;
    initial.IntbufSize = CODE_SIZE + STACK_SIZE;
    initial.Arch.X86.Registers.RegRip = initial.ShellcodeBase;
    initial.Arch.X86.Registers.RegRsp = initial.StackBase + 4096;
    initial.Arch.X86.Registers.RegRax = 1;
    initial.MaxInstructionsCount = 128;

    memset(&params, 0, sizeof(params));
    params.JccOffsets = jccOffsets;
    params.JccOffsetCount = sizeof(jccOffsets) / sizeof(jccOffsets[0]);
    params.MaxLeaves = 4;
    params.MaxDispatches = 256;

    status = ShemuExplore(&initial, &params, &report);
    if (status != SHEMU_SUCCESS || report == NULL)
    {
        fprintf(stderr, "ShemuExplore failed: status=%u\n", (unsigned)status);
        free(stack);
        free(internal);
        return 1;
    }

    printf("ShemuExplore: leaves=%u forks=%llu globalDispatches=%llu\n",
           report->LeafCount,
           (unsigned long long)report->ForkCount,
           (unsigned long long)report->GlobalDispatches);

    for (unsigned i = 0; i < report->LeafCount; i++)
    {
        print_leaf(&report->Leaves[i], i);
    }

    /* The report owns all its memory; releasing the caller buffers afterwards
       must not affect the report. */
    ShemuExploreFree(report);
    free(stack);
    free(internal);

    printf("explore_demo OK\n");
    return 0;
}
