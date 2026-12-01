/*
 * tests/explore_cases.c
 *
 * Task test suite for ShemuExplore / ShemuExploreFree. Registered through
 * task_support/check.h task_cases in the three required groups:
 *   isolation - independent path state, fork ordering, CALL/RET, lifecycle
 *   origins   - self-modification provenance events and boundaries
 *   limits    - leaf capacity omission, global dispatch budget, determinism,
 *               entry rejection
 *
 * All machine code below is hand-written x86-64; this file only feeds bytes to
 * the decoder/emulator and never executes them.
 */

#include "../task_support/check.h"
#include "bdshemu.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Shared constants and fixtures                                       */
/* ------------------------------------------------------------------ */

#define T_BASE          0x100000ULL
#define T_STACK_BASE    0x200000ULL
#define T_STACK_SIZE    8192u
#define T_RSP_INIT      (T_STACK_BASE + 4096)
#define T_MAX_INSN      256ULL

typedef struct
{
    unsigned char *Code;
    unsigned char *Stack;
    unsigned char *Intbuf;
    size_t CodeSize;
    size_t StackSize;
    size_t IntbufSize;
    SHEMU_CONTEXT Ctx;
} Fixture;

static int
FixtureInit(Fixture *f, const unsigned char *code, size_t code_size,
             unsigned long long rax)
{
    memset(f, 0, sizeof(*f));
    f->CodeSize = code_size;
    f->StackSize = T_STACK_SIZE;
    f->IntbufSize = code_size + T_STACK_SIZE;

    f->Code = (unsigned char *)malloc(f->CodeSize);
    f->Stack = (unsigned char *)calloc(1, f->StackSize);
    f->Intbuf = (unsigned char *)calloc(1, f->IntbufSize);
    if (f->Code == NULL || f->Stack == NULL || f->Intbuf == NULL)
    {
        free(f->Code);
        free(f->Stack);
        free(f->Intbuf);
        return 0;
    }
    memcpy(f->Code, code, f->CodeSize);

    memset(&f->Ctx, 0, sizeof(f->Ctx));
    f->Ctx.ArchType = SHEMU_ARCH_TYPE_X86;
    f->Ctx.Arch.X86.Mode = ND_CODE_64;
    f->Ctx.Arch.X86.Ring = 3;
    f->Ctx.Shellcode = f->Code;
    f->Ctx.Stack = f->Stack;
    f->Ctx.Intbuf = f->Intbuf;
    f->Ctx.ShellcodeBase = T_BASE;
    f->Ctx.StackBase = T_STACK_BASE;
    f->Ctx.ShellcodeSize = f->CodeSize;
    f->Ctx.StackSize = f->StackSize;
    f->Ctx.IntbufSize = f->IntbufSize;
    f->Ctx.Arch.X86.Registers.RegRip = T_BASE;
    f->Ctx.Arch.X86.Registers.RegRsp = T_RSP_INIT;
    f->Ctx.Arch.X86.Registers.RegRax = rax;
    f->Ctx.MaxInstructionsCount = T_MAX_INSN;
    return 1;
}

static void
FixtureFreeBuffers(Fixture *f)
{
    free(f->Code);
    free(f->Stack);
    free(f->Intbuf);
    f->Code = f->Stack = f->Intbuf = NULL;
}

static SHEMU_STATUS
RunExplore(Fixture *f, const unsigned long long *offs, unsigned off_count,
            unsigned long long max_leaves, unsigned long long max_dispatch,
            SHEMU_EXPLORE_REPORT **report)
{
    SHEMU_EXPLORE_PARAMS params;
    memset(&params, 0, sizeof(params));
    params.JccOffsets = offs;
    params.JccOffsetCount = off_count;
    params.MaxLeaves = max_leaves;
    params.MaxDispatches = max_dispatch;
    return ShemuExplore(&f->Ctx, &params, report);
}

static const SHEMU_EXPLORE_LEAF *
LeafAt(const SHEMU_EXPLORE_REPORT *r, unsigned i)
{
    return &r->Leaves[i];
}

/* Decode the instruction at the given relative offset inside a leaf code copy. */
static int
LeafDecodeLength(const SHEMU_EXPLORE_LEAF *leaf, unsigned long long rel_off,
                  unsigned *out_len, unsigned *out_ins)
{
    ND_CONTEXT dc;
    INSTRUX ins;
    NDSTATUS st;
    size_t avail;

    memset(&dc, 0, sizeof(dc));
    dc.DefCode = ND_CODE_64;
    dc.DefData = ND_CODE_64;
    dc.DefStack = ND_CODE_64;
    dc.VendMode = ND_VEND_ANY;

    avail = (size_t)leaf->Context->ShellcodeSize - (size_t)rel_off;
    st = NdDecodeWithContext(&ins, leaf->Context->Shellcode + rel_off, avail, &dc);
    if (!ND_SUCCESS(st))
    {
        return 0;
    }
    *out_len = ins.Length;
    *out_ins = (unsigned)ins.Instruction;
    return 1;
}

/* ------------------------------------------------------------------ */
/* Hand-written machine code programs (all x86-64)                     */
/* ------------------------------------------------------------------ */

/* Canonical self-modifying immediate; designated Jcc at offset 2.
 * 00: 85 C0                test eax,eax
 * 02: 74 07                jz  0B
 * 04: C6 05 01000000 2A    mov byte [rip+1],0x2A   ; writes offset 0C
 * 0B: B8 07000000          mov eax,7              ; imm byte at 0C
 * 10: 0F 0B                ud2
 */
static unsigned char code_canon[] = {
    0x85, 0xC0,
    0x74, 0x07,
    0xC6, 0x05, 0x01, 0x00, 0x00, 0x00, 0x2A,
    0xB8, 0x07, 0x00, 0x00, 0x00,
    0x0F, 0x0B
};

/* Same successor address for both decisions (Jcc rel=0).
 * 00: 85 C0  test eax,eax
 * 02: 74 00  jz  04
 * 04: B8 01000000  mov eax,1
 * 09: 0F 0B  ud2
 */
static unsigned char code_same_succ[] = {
    0x85, 0xC0,
    0x74, 0x00,
    0xB8, 0x01, 0x00, 0x00, 0x00,
    0x0F, 0x0B
};

/* Same as canonical but the store writes the ORIGINAL immediate value 0x07. */
static unsigned char code_write_same[] = {
    0x85, 0xC0,
    0x74, 0x07,
    0xC6, 0x05, 0x01, 0x00, 0x00, 0x00, 0x07,
    0xB8, 0x07, 0x00, 0x00, 0x00,
    0x0F, 0x0B
};

/* Two overwrites of the same immediate byte X=0x13, then one consumer.
 * 00: 31 C0                      xor eax,eax
 * 02: 74 00                      jz  04                (designated A=2)
 * 04: C6 05 08000000 11          mov byte [rip+8],0x11 ; next=0B -> GLA 13 (W1)
 * 0B: C6 05 01000000 22          mov byte [rip+1],0x22 ; next=12 -> GLA 13 (W2)
 * 12: B8 00000000                mov eax,0             ; imm byte X at 13
 * 17: 0F 0B                      ud2
 */
static unsigned char code_two_writes[] = {
    0x31, 0xC0,
    0x74, 0x00,
    0xC6, 0x05, 0x08, 0x00, 0x00, 0x00, 0x11,
    0xC6, 0x05, 0x01, 0x00, 0x00, 0x00, 0x22,
    0xB8, 0x00, 0x00, 0x00, 0x00,
    0x0F, 0x0B
};

/* Loop that passes the designated D=0x07 repeatedly; the modified byte X=0x11
 * is the immediate of T=0x10 and sits inside the 16-byte fetch window of the
 * short loop-top test at 0x05 (length 2). W1 (0x09) records source E1 before
 * W2 (0x15) overwrites; the next iteration re-executes T.
 * 00: B9 02000000                mov ecx,2
 * 05: 85 C9                      test ecx,ecx         (L, len 2)
 * 07: 74 17                      jz  20                (D designated)
 * 09: C6 05 01000000 11          mov byte [rip+1],0x11 ; next=10 -> X=11 (W1)
 * 10: B8 00000000                mov eax,0             (T; X at 11)
 * 15: C6 05 F5FFFFFF 22          mov byte [rip-11],0x22; next=1C -> X=11 (W2)
 * 1C: FF C9                      dec ecx
 * 1E: EB E5                      jmp 05
 * 20: 0F 0B                      ud2
 */
static unsigned char code_loop_origin[] = {
    0xB9, 0x02, 0x00, 0x00, 0x00,
    0x85, 0xC9,
    0x74, 0x17,
    0xC6, 0x05, 0x01, 0x00, 0x00, 0x00, 0x11,
    0xB8, 0x00, 0x00, 0x00, 0x00,
    0xC6, 0x05, 0xF5, 0xFF, 0xFF, 0xFF, 0x22,
    0xFF, 0xC9,
    0xEB, 0xE5,
    0x0F, 0x0B
};

/* REP STOSB writes four zero bytes over the imm32 of mov eax at 0x17.
 * 00: B8 00000000                mov eax,0
 * 05: 48 BF 1800100000000000    mov rdi,0x100018
 * 0F: B9 04000000                mov ecx,4
 * 14: FC                          cld
 * 15: F3 AA                      rep stosb             (designated-list point: not a Jcc)
 * 17: B8 7F7F7F7F                mov eax,0x7F7F7F7F    ; imm at 18..1B
 * 1C: 0F 0B                      ud2
 */
static unsigned char code_rep[] = {
    0xB8, 0x00, 0x00, 0x00, 0x00,
    0x48, 0xBF, 0x18, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xB9, 0x04, 0x00, 0x00, 0x00,
    0xFC,
    0xF3, 0xAA,
    0xB8, 0x7F, 0x7F, 0x7F, 0x7F,
    0x0F, 0x0B
};

/* CALL/RET with a marker callee; designated D=0x07.
 * 00: B8 01000000                mov eax,1
 * 05: 85 C0                      test eax,eax
 * 07: 74 0C                      jz  15                (D designated)
 * 09: E8 13000000                call 21               ; return addr 0E
 * 0E: B8 11000000                mov eax,0x11
 * 13: EB 00                      jmp 15
 * 15: B8 22000000                mov eax,0x22          (join)
 * 1A: 0F 0B                      ud2
 * 1C..20: 90 x5                   NOP padding
 * 21: 48 BB EFBEADDE00000000     mov rbx,0xDEADBEEF
 * 2B: C3                         ret
 */
static unsigned char code_callret[] = {
    0xB8, 0x01, 0x00, 0x00, 0x00,
    0x85, 0xC0,
    0x74, 0x0C,
    0xE8, 0x13, 0x00, 0x00, 0x00,
    0xB8, 0x11, 0x00, 0x00, 0x00,
    0xEB, 0x00,
    0xB8, 0x22, 0x00, 0x00, 0x00,
    0x0F, 0x0B,
    0x90, 0x90, 0x90, 0x90, 0x90,
    0x48, 0xBB, 0xEF, 0xBE, 0xAD, 0xDE, 0x00, 0x00, 0x00, 0x00,
    0xC3
};

/* Two designated rel=0 Jccs A=0x02 and B=0x0B in a linear program.
 * 00: 31 C0                      xor eax,eax
 * 02: 74 00                      jz  04                (A)
 * 04: B8 01000000                mov eax,1
 * 09: 85 C0                      test eax,eax
 * 0B: 75 00                      jnz 0D                (B)
 * 0D: B8 02000000                mov eax,2
 * 12: 0F 0B                      ud2
 */
static unsigned char code_limits2[] = {
    0x31, 0xC0,
    0x74, 0x00,
    0xB8, 0x01, 0x00, 0x00, 0x00,
    0x85, 0xC0,
    0x75, 0x00,
    0xB8, 0x02, 0x00, 0x00, 0x00,
    0x0F, 0x0B
};

static ND_BOOL
DummyMemAccess(void *ShemuContext, ND_UINT64 Gla, ND_SIZET Size,
                ND_UINT8 *Buffer, ND_BOOL Store)
{
    (void)ShemuContext;
    (void)Gla;
    (void)Size;
    (void)Buffer;
    (void)Store;
    return ND_FALSE;
}

static void
DummyLog(char *Data, void *Context)
{
    (void)Data;
    (void)Context;
}

/* ================================================================== */
/* GROUP isolation                                                     */
/* ================================================================== */

static int
case_isolation_canonical_split_and_legacy(void)
{
    Fixture f;
    SHEMU_EXPLORE_REPORT *rep = NULL;
    const unsigned long long offs[] = { 0x2 };
    SHEMU_STATUS st;
    const SHEMU_EXPLORE_LEAF *l0, *l1;

    TASK_CHECK(FixtureInit(&f, code_canon, sizeof(code_canon), 1));

    st = RunExplore(&f, offs, 1, 4, 100000, &rep);
    TASK_CHECK(st == SHEMU_SUCCESS);
    TASK_CHECK(rep != NULL);
    TASK_CHECK(rep->LeafCount == 2);
    TASK_CHECK(rep->ForkCount == 1);
    TASK_CHECK(rep->GlobalDispatches == 7);

    l0 = LeafAt(rep, 0);   /* fall-through (not-taken) queued first */
    l1 = LeafAt(rep, 1);   /* taken queued second */

    /* --- fall-through leaf: self-modifies the immediate, executes 42 --- */
    TASK_CHECK(l0->Reason == SHEMU_EXPLORE_LEAF_NATIVE);
    TASK_CHECK(l0->NativeStatus == SHEMU_ABORT_CANT_EMULATE);
    TASK_CHECK(l0->DispatchCount == 5);
    TASK_CHECK(l0->Context != NULL);
    TASK_CHECK(l0->Context->Arch.X86.Registers.RegRip == T_BASE + 0x12);
    TASK_CHECK(l0->DecisionCount == 1);
    TASK_CHECK(l0->Decisions[0].Offset == 0x2);
    TASK_CHECK(l0->Decisions[0].JccRip == T_BASE + 0x2);
    TASK_CHECK(l0->Decisions[0].TargetRip == T_BASE + 0x0B);
    TASK_CHECK(l0->Decisions[0].Taken == 0);
    TASK_CHECK(l0->Context->Arch.X86.Registers.RegRax == 42);
    TASK_CHECK(l0->Context->Flags & SHEMU_FLAG_WRITE_SELF);
    TASK_CHECK(l0->Context->Shellcode[0x0C] == 0x2A);
    TASK_CHECK(l0->OriginCount == 1);
    TASK_CHECK(l0->Origins[0].ExecRip == T_BASE + 0x0B);
    TASK_CHECK(l0->Origins[0].ByteIndex == 1);
    TASK_CHECK(l0->Origins[0].Value == 0x2A);
    TASK_CHECK(l0->Origins[0].WriterRip == T_BASE + 0x04);

    /* --- taken leaf: original bytes, eax = 7, no provenance --- */
    TASK_CHECK(l1->Reason == SHEMU_EXPLORE_LEAF_NATIVE);
    TASK_CHECK(l1->NativeStatus == SHEMU_ABORT_CANT_EMULATE);
    TASK_CHECK(l1->DispatchCount == 4);
    TASK_CHECK(l1->Context->Arch.X86.Registers.RegRip == T_BASE + 0x12);
    TASK_CHECK(l1->DecisionCount == 1);
    TASK_CHECK(l1->Decisions[0].Taken == 1);
    TASK_CHECK(l1->Decisions[0].TargetRip == T_BASE + 0x0B);
    TASK_CHECK(l1->Context->Arch.X86.Registers.RegRax == 7);
    TASK_CHECK((l1->Context->Flags & SHEMU_FLAG_WRITE_SELF) == 0);
    TASK_CHECK(l1->Context->Shellcode[0x0C] == 0x07);
    TASK_CHECK(l1->OriginCount == 0);

    /* --- report memory is independent of the input buffers/context --- */
    TASK_CHECK(l0->Context->Shellcode != f.Code);
    TASK_CHECK(l1->Context->Shellcode != f.Code);
    TASK_CHECK(l0->Context->Shellcode != l1->Context->Shellcode);
    TASK_CHECK(l0->Context != l1->Context);

    /* --- the caller context and its buffers were not modified --- */
    TASK_CHECK(f.Ctx.Arch.X86.Registers.RegRax == 1);
    TASK_CHECK(f.Ctx.Arch.X86.Registers.RegRip == T_BASE);
    TASK_CHECK(f.Ctx.Flags == 0);
    TASK_CHECK(f.Ctx.InstructionsCount == 0);
    TASK_CHECK(f.Code[0x0C] == 0x07);

    /* --- compare against the disabled-exploration legacy entry --- */
    {
        unsigned char legacyCode[sizeof(code_canon)];
        unsigned char legacyStack[T_STACK_SIZE];
        unsigned char legacyInt[sizeof(code_canon) + T_STACK_SIZE];
        SHEMU_CONTEXT lc;
        SHEMU_STATUS ls;

        memcpy(legacyCode, code_canon, sizeof(code_canon));
        memset(legacyStack, 0, sizeof(legacyStack));
        memset(legacyInt, 0, sizeof(legacyInt));
        memset(&lc, 0, sizeof(lc));
        lc.ArchType = SHEMU_ARCH_TYPE_X86;
        lc.Arch.X86.Mode = ND_CODE_64;
        lc.Arch.X86.Ring = 3;
        lc.Shellcode = legacyCode;
        lc.Stack = legacyStack;
        lc.Intbuf = legacyInt;
        lc.ShellcodeBase = T_BASE;
        lc.StackBase = T_STACK_BASE;
        lc.ShellcodeSize = sizeof(legacyCode);
        lc.StackSize = sizeof(legacyStack);
        lc.IntbufSize = sizeof(legacyInt);
        lc.Arch.X86.Registers.RegRip = T_BASE;
        lc.Arch.X86.Registers.RegRsp = T_RSP_INIT;
        lc.Arch.X86.Registers.RegRax = 1;
        lc.MaxInstructionsCount = 64;
        ls = ShemuEmulate(&lc);
        TASK_CHECK(ls == SHEMU_ABORT_CANT_EMULATE);
        TASK_CHECK(lc.Arch.X86.Registers.RegRax == 42);
        TASK_CHECK(legacyCode[0x0C] == 0x2A);
        TASK_CHECK(lc.Flags & SHEMU_FLAG_WRITE_SELF);
        TASK_CHECK(lc.Arch.X86.Registers.RegRax ==
                   l0->Context->Arch.X86.Registers.RegRax);
        TASK_CHECK(lc.Flags == l0->Context->Flags);
        TASK_CHECK(ls == l0->NativeStatus);

        /* rax=0 follows the taken side natively. Use fresh zeroed stack and
         * internal bitmaps, exactly like two independent ShemuEmulate calls. */
        memcpy(legacyCode, code_canon, sizeof(code_canon));
        memset(legacyStack, 0, sizeof(legacyStack));
        memset(legacyInt, 0, sizeof(legacyInt));
        memset(&lc, 0, sizeof(lc));
        lc.ArchType = SHEMU_ARCH_TYPE_X86;
        lc.Arch.X86.Mode = ND_CODE_64;
        lc.Arch.X86.Ring = 3;
        lc.Shellcode = legacyCode;
        lc.Stack = legacyStack;
        lc.Intbuf = legacyInt;
        lc.ShellcodeBase = T_BASE;
        lc.StackBase = T_STACK_BASE;
        lc.ShellcodeSize = sizeof(legacyCode);
        lc.StackSize = sizeof(legacyStack);
        lc.IntbufSize = sizeof(legacyInt);
        lc.Arch.X86.Registers.RegRip = T_BASE;
        lc.Arch.X86.Registers.RegRsp = T_RSP_INIT;
        lc.Arch.X86.Registers.RegRax = 0;
        lc.MaxInstructionsCount = 64;
        ls = ShemuEmulate(&lc);
        TASK_CHECK(ls == SHEMU_ABORT_CANT_EMULATE);
        TASK_CHECK(lc.Arch.X86.Registers.RegRax == 7);
        TASK_CHECK(legacyCode[0x0C] == 0x07);
        TASK_CHECK((lc.Flags & SHEMU_FLAG_WRITE_SELF) == 0);
        TASK_CHECK(lc.Arch.X86.Registers.RegRax ==
                   l1->Context->Arch.X86.Registers.RegRax);
    }

    ShemuExploreFree(rep);
    FixtureFreeBuffers(&f);
    return 0;
}

static int
case_isolation_same_successor_distinct_records(void)
{
    Fixture f;
    SHEMU_EXPLORE_REPORT *rep = NULL;
    const unsigned long long offs[] = { 0x2 };
    const SHEMU_EXPLORE_LEAF *l0, *l1;

    TASK_CHECK(FixtureInit(&f, code_same_succ, sizeof(code_same_succ), 0));
    TASK_CHECK(RunExplore(&f, offs, 1, 4, 100000, &rep) == SHEMU_SUCCESS);
    TASK_CHECK(rep != NULL);
    TASK_CHECK(rep->LeafCount == 2);
    TASK_CHECK(rep->GlobalDispatches == 6);

    l0 = LeafAt(rep, 0);
    l1 = LeafAt(rep, 1);

    /* Both successors land on the same address (0x100004). */
    TASK_CHECK(l0->Decisions[0].TargetRip == T_BASE + 0x04);
    TASK_CHECK(l1->Decisions[0].TargetRip == T_BASE + 0x04);
    TASK_CHECK(l0->Decisions[0].Taken == 0);
    TASK_CHECK(l1->Decisions[0].Taken == 1);

    TASK_CHECK(l0->Context->Arch.X86.Registers.RegRip == T_BASE + 0x0B);
    TASK_CHECK(l1->Context->Arch.X86.Registers.RegRip == T_BASE + 0x0B);
    TASK_CHECK(l0->Context->Arch.X86.Registers.RegRax == 1);
    TASK_CHECK(l1->Context->Arch.X86.Registers.RegRax == 1);
    TASK_CHECK(l0->DispatchCount == 4);
    TASK_CHECK(l1->DispatchCount == 4);

    /* Equal successor address still yields two separate decision records and
     * two independent path states. */
    TASK_CHECK(l0->DecisionCount == 1 && l1->DecisionCount == 1);
    TASK_CHECK(l0->Context != l1->Context);
    TASK_CHECK(l0->Context->Shellcode != l1->Context->Shellcode);
    TASK_CHECK(l0->Decisions != l1->Decisions);

    ShemuExploreFree(rep);
    FixtureFreeBuffers(&f);
    return 0;
}

static int
case_isolation_call_ret_uses_emulator(void)
{
    Fixture f;
    SHEMU_EXPLORE_REPORT *rep = NULL;
    const unsigned long long offs[] = { 0x7 };
    const SHEMU_EXPLORE_LEAF *callLeaf, *skipLeaf;
    const unsigned char *stackCopy;
    unsigned i;
    unsigned char expectedRet[8] = { 0x0E, 0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00 };

    TASK_CHECK(FixtureInit(&f, code_callret, sizeof(code_callret), 1));
    TASK_CHECK(RunExplore(&f, offs, 1, 4, 100000, &rep) == SHEMU_SUCCESS);
    TASK_CHECK(rep != NULL);
    TASK_CHECK(rep->LeafCount == 2);
    TASK_CHECK(rep->GlobalDispatches == 12);

    callLeaf = LeafAt(rep, 0);   /* not-taken at D -> falls into CALL */
    skipLeaf = LeafAt(rep, 1);   /* taken at D -> joins at 0x15 */

    TASK_CHECK(callLeaf->Decisions[0].Taken == 0);
    TASK_CHECK(callLeaf->Decisions[0].TargetRip == T_BASE + 0x15);
    TASK_CHECK(callLeaf->NativeStatus == SHEMU_ABORT_CANT_EMULATE);
    TASK_CHECK(callLeaf->DispatchCount == 10);

    /* The CALL transferred to the 0x21 callee, which set rbx, and RET returned
     * to 0x0E; the join marker then sets rax = 0x22. */
    TASK_CHECK(callLeaf->Context->Arch.X86.Registers.RegRbx == 0xDEADBEEF);
    TASK_CHECK(callLeaf->Context->Arch.X86.Registers.RegRax == 0x22);
    TASK_CHECK(callLeaf->Context->Arch.X86.Registers.RegRsp == T_RSP_INIT);
    TASK_CHECK(callLeaf->Context->Arch.X86.Registers.RegRip == T_BASE + 0x1C);

    /* The stack copy still holds the pushed return address at RSP_INIT-8. */
    stackCopy = callLeaf->Context->Stack;
    for (i = 0; i < 8; i++)
    {
        TASK_CHECK(stackCopy[(T_RSP_INIT - 8 - T_STACK_BASE) + i] == expectedRet[i]);
    }

    /* The taken side never executed the CALL/callee. */
    TASK_CHECK(skipLeaf->Decisions[0].Taken == 1);
    TASK_CHECK(skipLeaf->Decisions[0].TargetRip == T_BASE + 0x15);
    TASK_CHECK(skipLeaf->DispatchCount == 5);
    TASK_CHECK(skipLeaf->Context->Arch.X86.Registers.RegRbx == 0);
    TASK_CHECK(skipLeaf->Context->Arch.X86.Registers.RegRax == 0x22);
    TASK_CHECK(skipLeaf->Context->Arch.X86.Registers.RegRsp == T_RSP_INIT);

    ShemuExploreFree(rep);
    FixtureFreeBuffers(&f);
    return 0;
}

static int
case_isolation_report_readable_after_input_release(void)
{
    Fixture f;
    SHEMU_EXPLORE_REPORT *rep = NULL;
    const unsigned long long offs[] = { 0x2 };
    const SHEMU_EXPLORE_LEAF *l0;

    TASK_CHECK(FixtureInit(&f, code_canon, sizeof(code_canon), 1));
    TASK_CHECK(RunExplore(&f, offs, 1, 4, 100000, &rep) == SHEMU_SUCCESS);
    TASK_CHECK(rep != NULL);
    TASK_CHECK(rep->LeafCount == 2);
    l0 = LeafAt(rep, 0);

    /* Release every input buffer the caller owns (the context itself is stack
     * memory in this test; its pointers are gone with the fixture). */
    FixtureFreeBuffers(&f);

    /* The report must remain fully readable with independent copies. */
    TASK_CHECK(l0->Context != NULL);
    TASK_CHECK(l0->Context->Arch.X86.Registers.RegRax == 42);
    TASK_CHECK(l0->Context->Shellcode[0x0C] == 0x2A);
    TASK_CHECK(l0->Context->Stack != NULL);
    TASK_CHECK(l0->OriginCount == 1);
    TASK_CHECK(l0->Origins[0].WriterRip == T_BASE + 0x04);
    TASK_CHECK(LeafAt(rep, 1)->Context->Arch.X86.Registers.RegRax == 7);

    ShemuExploreFree(rep);
    return 0;
}

/* ================================================================== */
/* GROUP origins                                                       */
/* ================================================================== */

static int
case_origins_modified_immediate_events(void)
{
    Fixture f;
    SHEMU_EXPLORE_REPORT *rep = NULL;
    const unsigned long long offs[] = { 0x2 };
    const SHEMU_EXPLORE_LEAF *modified, *original;
    unsigned decodedLen = 0, decodedIns = 0;

    TASK_CHECK(FixtureInit(&f, code_canon, sizeof(code_canon), 1));
    TASK_CHECK(RunExplore(&f, offs, 1, 4, 100000, &rep) == SHEMU_SUCCESS);
    TASK_CHECK(rep != NULL);

    modified = LeafAt(rep, 0);
    original = LeafAt(rep, 1);

    TASK_CHECK(modified->OriginCount == 1);
    TASK_CHECK(modified->Origins[0].ExecRip == T_BASE + 0x0B);
    TASK_CHECK(modified->Origins[0].ByteIndex == 1);
    TASK_CHECK(modified->Origins[0].Value == modified->Context->Shellcode[0x0C]);
    TASK_CHECK(modified->Origins[0].Value == 0x2A);
    TASK_CHECK(modified->Origins[0].WriterRip == T_BASE + 0x04);

    /* The event byte index is inside the final decoded instruction length. */
    TASK_CHECK(LeafDecodeLength(modified, 0x0B, &decodedLen, &decodedIns));
    TASK_CHECK(decodedIns == (unsigned)ND_INS_MOV);
    TASK_CHECK(modified->Origins[0].ByteIndex < decodedLen);

    /* The writing instruction itself produced no fetch-source event (its bytes
     * were not sourced at its fetch time). */
    {
        unsigned i;
        for (i = 0; i < modified->OriginCount; i++)
        {
            TASK_CHECK(modified->Origins[i].ExecRip != T_BASE + 0x04);
        }
    }

    /* The sibling path never saw the write. */
    TASK_CHECK(original->OriginCount == 0);

    ShemuExploreFree(rep);
    FixtureFreeBuffers(&f);
    return 0;
}

static int
case_origins_write_back_original_value(void)
{
    Fixture f;
    SHEMU_EXPLORE_REPORT *rep = NULL;
    const unsigned long long offs[] = { 0x2 };
    const SHEMU_EXPLORE_LEAF *l0;

    TASK_CHECK(FixtureInit(&f, code_write_same, sizeof(code_write_same), 1));
    TASK_CHECK(RunExplore(&f, offs, 1, 4, 100000, &rep) == SHEMU_SUCCESS);
    TASK_CHECK(rep != NULL);
    l0 = LeafAt(rep, 0);

    /* Writing the same value that was already there is still a real write and
     * the executed byte keeps a source. */
    TASK_CHECK(l0->Context->Shellcode[0x0C] == 0x07);
    TASK_CHECK(l0->Context->Arch.X86.Registers.RegRax == 7);
    TASK_CHECK(l0->Context->Flags & SHEMU_FLAG_WRITE_SELF);
    TASK_CHECK(l0->OriginCount == 1);
    TASK_CHECK(l0->Origins[0].Value == 0x07);
    TASK_CHECK(l0->Origins[0].ExecRip == T_BASE + 0x0B);
    TASK_CHECK(l0->Origins[0].ByteIndex == 1);
    TASK_CHECK(l0->Origins[0].WriterRip == T_BASE + 0x04);

    ShemuExploreFree(rep);
    FixtureFreeBuffers(&f);
    return 0;
}

static int
case_origins_two_overwrites_last_writer(void)
{
    Fixture f;
    SHEMU_EXPLORE_REPORT *rep = NULL;
    const unsigned long long offs[] = { 0x2 };
    const SHEMU_EXPLORE_LEAF *l0;

    TASK_CHECK(FixtureInit(&f, code_two_writes, sizeof(code_two_writes), 0));
    TASK_CHECK(RunExplore(&f, offs, 1, 4, 100000, &rep) == SHEMU_SUCCESS);
    TASK_CHECK(rep != NULL);
    TASK_CHECK(rep->LeafCount == 2);
    l0 = LeafAt(rep, 0);

    /* The consumer executes after both stores; the retained source is the last
     * writer (W2 at 0x0B) and the fetched value is the final one (0x22). */
    TASK_CHECK(l0->Context->Shellcode[0x13] == 0x22);
    TASK_CHECK(l0->Context->Arch.X86.Registers.RegRax == 0x22);
    TASK_CHECK(l0->OriginCount == 1);
    TASK_CHECK(l0->Origins[0].ExecRip == T_BASE + 0x12);
    TASK_CHECK(l0->Origins[0].ByteIndex == 1);
    TASK_CHECK(l0->Origins[0].Value == 0x22);
    TASK_CHECK(l0->Origins[0].WriterRip == T_BASE + 0x0B);

    ShemuExploreFree(rep);
    FixtureFreeBuffers(&f);
    return 0;
}

static int
case_origins_loop_repass_prefetch_boundary(void)
{
    Fixture f;
    SHEMU_EXPLORE_REPORT *rep = NULL;
    const unsigned long long offs[] = { 0x7 };
    const SHEMU_EXPLORE_LEAF *loopLeaf, *takenLeaf;
    unsigned i;
    unsigned decodedLen = 0, decodedIns = 0;

    TASK_CHECK(FixtureInit(&f, code_loop_origin, sizeof(code_loop_origin), 0));
    TASK_CHECK(RunExplore(&f, offs, 1, 4, 100000, &rep) == SHEMU_SUCCESS);
    TASK_CHECK(rep != NULL);
    TASK_CHECK(rep->LeafCount == 2);
    TASK_CHECK(rep->GlobalDispatches == 19);

    loopLeaf = LeafAt(rep, 0);   /* forced not-taken at D -> two iterations */
    takenLeaf = LeafAt(rep, 1);  /* forced taken -> ud2 at 0x20 */

    TASK_CHECK(loopLeaf->Decisions[0].Offset == 0x7);
    TASK_CHECK(loopLeaf->Decisions[0].Taken == 0);
    TASK_CHECK(loopLeaf->Decisions[0].TargetRip == T_BASE + 0x20);
    /* D is passed again by the loop but never forks a second time: only the one
     * decision record exists, while the exact dispatch count (18) accounts for
     * both extra passes through D and the loop jumps. */
    TASK_CHECK(loopLeaf->DecisionCount == 1);
    TASK_CHECK(loopLeaf->OmissionCount == 0);
    TASK_CHECK(loopLeaf->DispatchCount == 18);
    TASK_CHECK(loopLeaf->NativeStatus == SHEMU_ABORT_CANT_EMULATE);
    TASK_CHECK(loopLeaf->Context->Arch.X86.Registers.RegRcx == 0);
    TASK_CHECK(loopLeaf->Context->Arch.X86.Registers.RegRax == 0x11);
    TASK_CHECK(loopLeaf->Context->Arch.X86.Registers.RegRip == T_BASE + 0x22);

    /* Two T fetches, one per iteration, in execution order. The first event was
     * snapshotted with W1 as writer and must keep that record even though W2
     * overwrote the byte afterwards (final map writer is W2). */
    TASK_CHECK(loopLeaf->OriginCount == 2);
    TASK_CHECK(loopLeaf->Origins[0].ExecRip == T_BASE + 0x10);
    TASK_CHECK(loopLeaf->Origins[0].ByteIndex == 1);
    TASK_CHECK(loopLeaf->Origins[0].Value == 0x11);
    TASK_CHECK(loopLeaf->Origins[0].WriterRip == T_BASE + 0x09);
    TASK_CHECK(loopLeaf->Origins[1].ExecRip == T_BASE + 0x10);
    TASK_CHECK(loopLeaf->Origins[1].ByteIndex == 1);
    TASK_CHECK(loopLeaf->Origins[1].Value == 0x11);
    TASK_CHECK(loopLeaf->Origins[1].WriterRip == T_BASE + 0x09);

    /* The modified byte X=0x11 lies inside the 16-byte fetch window of the
     * 2-byte loop-top test at 0x05 (prefetch tail index 12); it must never be
     * attributed to that instruction, and every event index must be within the
     * decoded length of its own instruction. */
    TASK_CHECK(LeafDecodeLength(loopLeaf, 0x05, &decodedLen, &decodedIns));
    TASK_CHECK(decodedIns == (unsigned)ND_INS_TEST);
    TASK_CHECK(decodedLen == 2);
    for (i = 0; i < loopLeaf->OriginCount; i++)
    {
        unsigned elen = 0, eins = 0;
        unsigned rel = (unsigned)(loopLeaf->Origins[i].ExecRip - T_BASE);
        TASK_CHECK(loopLeaf->Origins[i].ExecRip != T_BASE + 0x05);
        TASK_CHECK(LeafDecodeLength(loopLeaf, rel, &elen, &eins));
        TASK_CHECK(loopLeaf->Origins[i].ByteIndex < elen);
    }

    TASK_CHECK(takenLeaf->Decisions[0].Taken == 1);
    TASK_CHECK(takenLeaf->DispatchCount == 4);
    TASK_CHECK(takenLeaf->OriginCount == 0);

    ShemuExploreFree(rep);
    FixtureFreeBuffers(&f);
    return 0;
}

static int
case_origins_rep_writes_attributed_to_rep(void)
{
    Fixture f;
    SHEMU_EXPLORE_REPORT *rep = NULL;
    /* 0x15 is the REP STOSB instruction, NOT an ND_INS_Jcc: it must not fork. */
    const unsigned long long offs[] = { 0x15 };
    const SHEMU_EXPLORE_LEAF *leaf;
    unsigned i;

    TASK_CHECK(FixtureInit(&f, code_rep, sizeof(code_rep), 0));
    TASK_CHECK(RunExplore(&f, offs, 1, 4, 100000, &rep) == SHEMU_SUCCESS);
    TASK_CHECK(rep != NULL);
    TASK_CHECK(rep->LeafCount == 1);
    TASK_CHECK(rep->ForkCount == 0);
    leaf = LeafAt(rep, 0);

    TASK_CHECK(leaf->DecisionCount == 0);
    TASK_CHECK(leaf->NativeStatus == SHEMU_ABORT_CANT_EMULATE);
    /* One outer dispatch for the whole REP, not four plus the other insns. */
    TASK_CHECK(leaf->DispatchCount == 7);
    TASK_CHECK(leaf->Context->Arch.X86.Registers.RegRax == 0);
    TASK_CHECK(leaf->Context->Arch.X86.Registers.RegRcx == 0);
    TASK_CHECK(leaf->Context->Arch.X86.Registers.RegRdi == T_BASE + 0x1C);
    TASK_CHECK(leaf->Context->Flags & SHEMU_FLAG_WRITE_SELF);
    for (i = 0x18; i <= 0x1B; i++)
    {
        TASK_CHECK(leaf->Context->Shellcode[i] == 0x00);
    }

    /* Four sourced immediate bytes, ordered by byte index, all attributed to
     * the single REP RIP. */
    TASK_CHECK(leaf->OriginCount == 4);
    for (i = 0; i < 4; i++)
    {
        TASK_CHECK(leaf->Origins[i].ExecRip == T_BASE + 0x17);
        TASK_CHECK(leaf->Origins[i].ByteIndex == 1 + i);
        TASK_CHECK(leaf->Origins[i].Value == 0x00);
        TASK_CHECK(leaf->Origins[i].WriterRip == T_BASE + 0x15);
    }

    ShemuExploreFree(rep);
    FixtureFreeBuffers(&f);
    return 0;
}

/* ================================================================== */
/* GROUP limits                                                        */
/* ================================================================== */

static int
case_limits_capacity_omission_keeps_queued(void)
{
    Fixture f;
    SHEMU_EXPLORE_REPORT *rep = NULL;
    const unsigned long long offs[] = { 0x2, 0x0B };
    const SHEMU_EXPLORE_LEAF *l0, *l1;

    TASK_CHECK(FixtureInit(&f, code_limits2, sizeof(code_limits2), 0));
    /* MaxLeaves=2 permits exactly the A fork; every B encounter is omitted. */
    TASK_CHECK(RunExplore(&f, offs, 2, 2, 100000, &rep) == SHEMU_SUCCESS);
    TASK_CHECK(rep != NULL);
    TASK_CHECK(rep->LeafCount == 2);
    TASK_CHECK(rep->ForkCount == 1);
    TASK_CHECK(rep->GlobalDispatches == 12);

    l0 = LeafAt(rep, 0);
    l1 = LeafAt(rep, 1);

    TASK_CHECK(l0->Reason == SHEMU_EXPLORE_LEAF_NATIVE);
    TASK_CHECK(l0->DecisionCount == 1);
    TASK_CHECK(l0->Decisions[0].Offset == 0x2);
    TASK_CHECK(l0->Decisions[0].Taken == 0);
    TASK_CHECK(l0->OmissionCount == 1);
    TASK_CHECK(l0->Omissions[0].Offset == 0x0B);
    TASK_CHECK(l0->Omissions[0].Reason == SHEMU_EXPLORE_OMIT_CAPACITY);
    /* The omitted B still ran with the native condition and the path reached
     * the marker mov eax,2 and ud2. */
    TASK_CHECK(l0->NativeStatus == SHEMU_ABORT_CANT_EMULATE);
    TASK_CHECK(l0->DispatchCount == 7);
    TASK_CHECK(l0->Context->Arch.X86.Registers.RegRax == 2);
    TASK_CHECK(l0->Context->Arch.X86.Registers.RegRip == T_BASE + 0x14);

    /* The already-queued A-taken sibling is retained and reported too. */
    TASK_CHECK(l1->DecisionCount == 1);
    TASK_CHECK(l1->Decisions[0].Offset == 0x2);
    TASK_CHECK(l1->Decisions[0].Taken == 1);
    TASK_CHECK(l1->OmissionCount == 1);
    TASK_CHECK(l1->Omissions[0].Offset == 0x0B);
    TASK_CHECK(l1->Omissions[0].Reason == SHEMU_EXPLORE_OMIT_CAPACITY);
    TASK_CHECK(l1->DispatchCount == 7);
    TASK_CHECK(l1->Context->Arch.X86.Registers.RegRax == 2);

    ShemuExploreFree(rep);
    FixtureFreeBuffers(&f);
    return 0;
}

static int
case_limits_capacity_tree_fifo_order(void)
{
    Fixture f;
    SHEMU_EXPLORE_REPORT *rep = NULL;
    const unsigned long long offs[] = { 0x2, 0x0B };
    const SHEMU_EXPLORE_LEAF *l0, *l1, *l2;

    TASK_CHECK(FixtureInit(&f, code_limits2, sizeof(code_limits2), 0));
    /* MaxLeaves=3: A and the A-not-taken B expand (3 leaves); the A-taken
     * path's B would be the 4th leaf and is omitted. FIFO order puts the
     * already-queued A-taken path first when it terminates. */
    TASK_CHECK(RunExplore(&f, offs, 2, 3, 100000, &rep) == SHEMU_SUCCESS);
    TASK_CHECK(rep != NULL);
    TASK_CHECK(rep->LeafCount == 3);
    TASK_CHECK(rep->ForkCount == 2);
    TASK_CHECK(rep->GlobalDispatches == 14);

    l0 = LeafAt(rep, 0);
    l1 = LeafAt(rep, 1);
    l2 = LeafAt(rep, 2);

    /* leaf 0: A=taken queued sibling, B omitted by capacity, native finish. */
    TASK_CHECK(l0->Reason == SHEMU_EXPLORE_LEAF_NATIVE);
    TASK_CHECK(l0->DecisionCount == 1);
    TASK_CHECK(l0->Decisions[0].Offset == 0x2);
    TASK_CHECK(l0->Decisions[0].Taken == 1);
    TASK_CHECK(l0->OmissionCount == 1);
    TASK_CHECK(l0->Omissions[0].Offset == 0x0B);
    TASK_CHECK(l0->Omissions[0].Reason == SHEMU_EXPLORE_OMIT_CAPACITY);
    TASK_CHECK(l0->DispatchCount == 7);
    TASK_CHECK(l0->NativeStatus == SHEMU_ABORT_CANT_EMULATE);

    /* leaf 1: A=fall, B=fall. */
    TASK_CHECK(l1->DecisionCount == 2);
    TASK_CHECK(l1->Decisions[0].Offset == 0x2);
    TASK_CHECK(l1->Decisions[0].Taken == 0);
    TASK_CHECK(l1->Decisions[1].Offset == 0x0B);
    TASK_CHECK(l1->Decisions[1].Taken == 0);
    TASK_CHECK(l1->OmissionCount == 0);
    TASK_CHECK(l1->DispatchCount == 7);
    TASK_CHECK(l1->Context->Arch.X86.Registers.RegRax == 2);

    /* leaf 2: A=fall, B=taken (rel=0 so same successor address). */
    TASK_CHECK(l2->DecisionCount == 2);
    TASK_CHECK(l2->Decisions[0].Taken == 0);
    TASK_CHECK(l2->Decisions[1].Offset == 0x0B);
    TASK_CHECK(l2->Decisions[1].Taken == 1);
    TASK_CHECK(l2->OmissionCount == 0);
    TASK_CHECK(l2->DispatchCount == 7);

    ShemuExploreFree(rep);
    FixtureFreeBuffers(&f);
    return 0;
}

static int
case_limits_shared_budget_retains_queue(void)
{
    Fixture f;
    SHEMU_EXPLORE_REPORT *rep = NULL;
    const unsigned long long offs[] = { 0x2, 0x0B };
    const SHEMU_EXPLORE_LEAF *cur, *q0, *q1;

    TASK_CHECK(FixtureInit(&f, code_limits2, sizeof(code_limits2), 0));
    /* Six outer dispatches: shared prefix xor + A Jcc (2), A-fall segment
     * mov/test/B Jcc (3 -> total 5), then the A-taken path's mov (6). The next
     * dispatch (test at 0x09) is blocked: the running A-taken node and the two
     * B children already queued from the A-fall fork all become budget leaves. */
    TASK_CHECK(RunExplore(&f, offs, 2, 8, 6, &rep) == SHEMU_SUCCESS);
    TASK_CHECK(rep != NULL);
    TASK_CHECK(rep->LeafCount == 3);
    TASK_CHECK(rep->ForkCount == 2);
    TASK_CHECK(rep->GlobalDispatches == 6);

    cur = LeafAt(rep, 0);  /* running node when quota hit: A-taken path */
    q0 = LeafAt(rep, 1);   /* queued B-fall child of the A-fall path */
    q1 = LeafAt(rep, 2);   /* queued B-taken child of the A-fall path */

    TASK_CHECK(cur->Reason == SHEMU_EXPLORE_LEAF_BUDGET);
    TASK_CHECK(cur->NativeStatus == 0);
    TASK_CHECK(cur->DispatchCount == 3);
    TASK_CHECK(cur->Context->Arch.X86.Registers.RegRip == T_BASE + 0x09);
    TASK_CHECK(cur->Context->Arch.X86.Registers.RegRax == 1);
    TASK_CHECK(cur->DecisionCount == 1);
    TASK_CHECK(cur->Decisions[0].Offset == 0x2);
    TASK_CHECK(cur->Decisions[0].Taken == 1);

    TASK_CHECK(q0->Reason == SHEMU_EXPLORE_LEAF_BUDGET);
    TASK_CHECK(q0->DispatchCount == 5);
    TASK_CHECK(q0->Context->Arch.X86.Registers.RegRip == T_BASE + 0x0D);
    TASK_CHECK(q0->Context->Arch.X86.Registers.RegRax == 1);
    TASK_CHECK(q0->DecisionCount == 2);
    TASK_CHECK(q0->Decisions[0].Taken == 0);
    TASK_CHECK(q0->Decisions[1].Offset == 0x0B);
    TASK_CHECK(q0->Decisions[1].Taken == 0);

    TASK_CHECK(q1->Reason == SHEMU_EXPLORE_LEAF_BUDGET);
    TASK_CHECK(q1->DispatchCount == 5);
    TASK_CHECK(q1->Context->Arch.X86.Registers.RegRip == T_BASE + 0x0D);
    TASK_CHECK(q1->DecisionCount == 2);
    TASK_CHECK(q1->Decisions[1].Taken == 1);

    /* No leaf was allowed to dispatch past the quota. */
    TASK_CHECK(rep->GlobalDispatches <= 6);

    ShemuExploreFree(rep);
    FixtureFreeBuffers(&f);
    return 0;
}

static int
case_limits_deterministic_full_tree(void)
{
    Fixture f;
    SHEMU_EXPLORE_REPORT *r1 = NULL, *r2 = NULL;
    const unsigned long long offs[] = { 0x2, 0x0B };
    unsigned i;

    TASK_CHECK(FixtureInit(&f, code_limits2, sizeof(code_limits2), 0));
    TASK_CHECK(RunExplore(&f, offs, 2, 8, 100000, &r1) == SHEMU_SUCCESS);
    TASK_CHECK(RunExplore(&f, offs, 2, 8, 100000, &r2) == SHEMU_SUCCESS);
    TASK_CHECK(r1 != NULL && r2 != NULL);
    TASK_CHECK(r1->LeafCount == 4);
    TASK_CHECK(r2->LeafCount == 4);
    TASK_CHECK(r1->ForkCount == 3);
    TASK_CHECK(r1->GlobalDispatches == 16);

    /* Expected FIFO/lexicographic decision order: (A0,B0) (A0,B1) (A1,B0)
     * (A1,B1), all native with the same marker result. */
    for (i = 0; i < 4; i++)
    {
        const SHEMU_EXPLORE_LEAF *a = &r1->Leaves[i];
        const SHEMU_EXPLORE_LEAF *b = &r2->Leaves[i];
        unsigned expectA = (i >> 1) & 1;
        unsigned expectB = i & 1;

        TASK_CHECK(a->Reason == SHEMU_EXPLORE_LEAF_NATIVE);
        TASK_CHECK(a->NativeStatus == SHEMU_ABORT_CANT_EMULATE);
        TASK_CHECK(a->DispatchCount == 7);
        TASK_CHECK(a->DecisionCount == 2);
        TASK_CHECK(a->Decisions[0].Taken == expectA);
        TASK_CHECK(a->Decisions[1].Taken == expectB);
        TASK_CHECK(a->Context->Arch.X86.Registers.RegRax == 2);

        /* Identical inputs/limits => identical order, reasons, counts and RIP. */
        TASK_CHECK(b->Reason == a->Reason);
        TASK_CHECK(b->NativeStatus == a->NativeStatus);
        TASK_CHECK(b->DispatchCount == a->DispatchCount);
        TASK_CHECK(b->Context->Arch.X86.Registers.RegRip ==
                   a->Context->Arch.X86.Registers.RegRip);
        TASK_CHECK(b->DecisionCount == a->DecisionCount);
        TASK_CHECK(b->Decisions[0].Taken == a->Decisions[0].Taken);
        TASK_CHECK(b->Decisions[1].Taken == a->Decisions[1].Taken);
        TASK_CHECK(b->OriginCount == a->OriginCount);
    }

    ShemuExploreFree(r1);
    ShemuExploreFree(r2);
    FixtureFreeBuffers(&f);
    return 0;
}

static int
case_limits_max_leaves_one_omits_every_fork(void)
{
    Fixture f;
    SHEMU_EXPLORE_REPORT *rep = NULL;
    const unsigned long long offs[] = { 0x2, 0x0B };
    const SHEMU_EXPLORE_LEAF *leaf;

    TASK_CHECK(FixtureInit(&f, code_limits2, sizeof(code_limits2), 0));
    /* MaxLeaves is at least 1: with capacity 1 no fork can ever be expanded, so
     * the single path runs every designated Jcc natively and records both
     * omissions in encounter order. */
    TASK_CHECK(RunExplore(&f, offs, 2, 1, 100000, &rep) == SHEMU_SUCCESS);
    TASK_CHECK(rep != NULL);
    TASK_CHECK(rep->LeafCount == 1);
    TASK_CHECK(rep->ForkCount == 0);
    TASK_CHECK(rep->GlobalDispatches == 7);

    leaf = LeafAt(rep, 0);
    TASK_CHECK(leaf->Reason == SHEMU_EXPLORE_LEAF_NATIVE);
    TASK_CHECK(leaf->NativeStatus == SHEMU_ABORT_CANT_EMULATE);
    TASK_CHECK(leaf->DecisionCount == 0);
    TASK_CHECK(leaf->OmissionCount == 2);
    TASK_CHECK(leaf->Omissions[0].Offset == 0x2);
    TASK_CHECK(leaf->Omissions[0].Reason == SHEMU_EXPLORE_OMIT_CAPACITY);
    TASK_CHECK(leaf->Omissions[1].Offset == 0x0B);
    TASK_CHECK(leaf->Omissions[1].Reason == SHEMU_EXPLORE_OMIT_CAPACITY);
    TASK_CHECK(leaf->DispatchCount == 7);
    TASK_CHECK(leaf->Context->Arch.X86.Registers.RegRax == 2);
    TASK_CHECK(leaf->Context->Arch.X86.Registers.RegRip == T_BASE + 0x14);

    ShemuExploreFree(rep);
    FixtureFreeBuffers(&f);
    return 0;
}

static int
case_limits_zero_dispatch_quota(void)
{
    Fixture f;
    SHEMU_EXPLORE_REPORT *rep = NULL;
    const unsigned long long offs[] = { 0x2 };
    const SHEMU_EXPLORE_LEAF *leaf;

    TASK_CHECK(FixtureInit(&f, code_canon, sizeof(code_canon), 1));
    /* A zero quota blocks the very first outer dispatch: the root state is
     * retained as the sole budget leaf with zero dispatches and the entry RIP. */
    TASK_CHECK(RunExplore(&f, offs, 1, 4, 0, &rep) == SHEMU_SUCCESS);
    TASK_CHECK(rep != NULL);
    TASK_CHECK(rep->LeafCount == 1);
    TASK_CHECK(rep->ForkCount == 0);
    TASK_CHECK(rep->GlobalDispatches == 0);

    leaf = LeafAt(rep, 0);
    TASK_CHECK(leaf->Reason == SHEMU_EXPLORE_LEAF_BUDGET);
    TASK_CHECK(leaf->NativeStatus == 0);
    TASK_CHECK(leaf->DispatchCount == 0);
    TASK_CHECK(leaf->DecisionCount == 0);
    TASK_CHECK(leaf->Context->Arch.X86.Registers.RegRip == T_BASE);
    TASK_CHECK(leaf->Context->Arch.X86.Registers.RegRax == 1);

    ShemuExploreFree(rep);
    FixtureFreeBuffers(&f);
    return 0;
}

static int
case_limits_rejects_unsupported_configurations(void)
{
    Fixture f;
    SHEMU_EXPLORE_REPORT *rep = NULL;
    SHEMU_EXPLORE_PARAMS params;
    const unsigned long long offs[] = { 0x2 };
    SHEMU_CONTEXT c;
    SHEMU_STATUS st;

    TASK_CHECK(FixtureInit(&f, code_canon, sizeof(code_canon), 1));
    memset(&params, 0, sizeof(params));
    params.JccOffsets = offs;
    params.JccOffsetCount = 1;
    params.MaxLeaves = 4;
    params.MaxDispatches = 100;

    /* MaxLeaves must be at least 1. */
    params.MaxLeaves = 0;
    st = ShemuExplore(&f.Ctx, &params, &rep);
    TASK_CHECK(st == SHEMU_ABORT_INVALID_PARAMETER);
    TASK_CHECK(rep == NULL);
    params.MaxLeaves = 4;

    /* Non-NULL AccessMemory / AccessShellcode / Log are rejected. */
    c = f.Ctx;
    c.AccessMemory = DummyMemAccess;
    st = ShemuExplore(&c, &params, &rep);
    TASK_CHECK(st == SHEMU_ABORT_INVALID_PARAMETER);
    TASK_CHECK(rep == NULL);

    c = f.Ctx;
    c.AccessShellcode = DummyMemAccess;
    st = ShemuExplore(&c, &params, &rep);
    TASK_CHECK(st == SHEMU_ABORT_INVALID_PARAMETER);
    TASK_CHECK(rep == NULL);

    c = f.Ctx;
    c.Log = DummyLog;
    st = ShemuExplore(&c, &params, &rep);
    TASK_CHECK(st == SHEMU_ABORT_INVALID_PARAMETER);
    TASK_CHECK(rep == NULL);

    /* Forbidden options. */
    c = f.Ctx;
    c.Options |= SHEMU_OPT_DIRECT_MAPPED_SHELL;
    st = ShemuExplore(&c, &params, &rep);
    TASK_CHECK(st == SHEMU_ABORT_INVALID_PARAMETER);
    TASK_CHECK(rep == NULL);

    c = f.Ctx;
    c.Options |= SHEMU_OPT_BYPASS_SELF_WRITES;
    st = ShemuExplore(&c, &params, &rep);
    TASK_CHECK(st == SHEMU_ABORT_INVALID_PARAMETER);
    TASK_CHECK(rep == NULL);

    c = f.Ctx;
    c.Options |= SHEMU_OPT_STOP_ON_EXPLOIT;
    st = ShemuExplore(&c, &params, &rep);
    TASK_CHECK(st == SHEMU_ABORT_INVALID_PARAMETER);
    TASK_CHECK(rep == NULL);

    /* Overlapping code and stack virtual intervals. */
    c = f.Ctx;
    c.StackBase = T_BASE + 4;
    st = ShemuExplore(&c, &params, &rep);
    TASK_CHECK(st == SHEMU_ABORT_INVALID_PARAMETER);
    TASK_CHECK(rep == NULL);

    /* Address addition overflow for the code interval. */
    c = f.Ctx;
    c.ShellcodeBase = ~(ND_UINT64)0 - 10;
    c.ShellcodeSize = 20;
    c.IntbufSize = (ND_UINT64)(1u << 20);
    st = ShemuExplore(&c, &params, &rep);
    TASK_CHECK(st == SHEMU_ABORT_INVALID_PARAMETER);
    TASK_CHECK(rep == NULL);

    /* NULL arguments. */
    st = ShemuExplore(NULL, &params, &rep);
    TASK_CHECK(st == SHEMU_ABORT_INVALID_PARAMETER);
    TASK_CHECK(rep == NULL);
    st = ShemuExplore(&f.Ctx, NULL, &rep);
    TASK_CHECK(st == SHEMU_ABORT_INVALID_PARAMETER);
    TASK_CHECK(rep == NULL);
    st = ShemuExplore(&f.Ctx, &params, NULL);
    TASK_CHECK(st == SHEMU_ABORT_INVALID_PARAMETER);

    /* The legacy entry still accepts the callback/option capabilities. */
    {
        unsigned char legacyCode[sizeof(code_canon)];
        unsigned char legacyStack[T_STACK_SIZE];
        unsigned char legacyInt[sizeof(code_canon) + T_STACK_SIZE];
        SHEMU_CONTEXT lc;
        memcpy(legacyCode, code_canon, sizeof(code_canon));
        memset(legacyStack, 0, sizeof(legacyStack));
        memset(legacyInt, 0, sizeof(legacyInt));
        memset(&lc, 0, sizeof(lc));
        lc.ArchType = SHEMU_ARCH_TYPE_X86;
        lc.Arch.X86.Mode = ND_CODE_64;
        lc.Arch.X86.Ring = 3;
        lc.Shellcode = legacyCode;
        lc.Stack = legacyStack;
        lc.Intbuf = legacyInt;
        lc.ShellcodeBase = T_BASE;
        lc.StackBase = T_STACK_BASE;
        lc.ShellcodeSize = sizeof(legacyCode);
        lc.StackSize = sizeof(legacyStack);
        lc.IntbufSize = sizeof(legacyInt);
        lc.AccessMemory = DummyMemAccess;
        lc.Log = DummyLog;
        lc.Arch.X86.Registers.RegRip = T_BASE;
        lc.Arch.X86.Registers.RegRsp = T_RSP_INIT;
        lc.Arch.X86.Registers.RegRax = 0;
        lc.MaxInstructionsCount = 64;
        st = ShemuEmulate(&lc);
        /* rax=0 takes the jz to the original mov; the dummy AccessMemory is
         * never needed; the legacy entry runs normally. */
        TASK_CHECK(st == SHEMU_ABORT_CANT_EMULATE);
        TASK_CHECK(lc.Arch.X86.Registers.RegRax == 7);
    }

    FixtureFreeBuffers(&f);
    return 0;
}

/* ------------------------------------------------------------------ */
/* task_cases registration                                             */
/* ------------------------------------------------------------------ */

const struct task_case task_cases[] = {
    { "isolation", "canonical_split_and_legacy_compare",
      case_isolation_canonical_split_and_legacy },
    { "isolation", "same_successor_distinct_records",
      case_isolation_same_successor_distinct_records },
    { "isolation", "call_ret_uses_emulator",
      case_isolation_call_ret_uses_emulator },
    { "isolation", "report_readable_after_input_release",
      case_isolation_report_readable_after_input_release },

    { "origins", "modified_immediate_events",
      case_origins_modified_immediate_events },
    { "origins", "write_back_original_value",
      case_origins_write_back_original_value },
    { "origins", "two_overwrites_last_writer",
      case_origins_two_overwrites_last_writer },
    { "origins", "loop_repass_prefetch_boundary",
      case_origins_loop_repass_prefetch_boundary },
    { "origins", "rep_writes_attributed_to_rep",
      case_origins_rep_writes_attributed_to_rep },

    { "limits", "capacity_omission_keeps_queued",
      case_limits_capacity_omission_keeps_queued },
    { "limits", "capacity_tree_fifo_order",
      case_limits_capacity_tree_fifo_order },
    { "limits", "shared_budget_retains_queue",
      case_limits_shared_budget_retains_queue },
    { "limits", "deterministic_full_tree",
      case_limits_deterministic_full_tree },
    { "limits", "max_leaves_one_omits_every_fork",
      case_limits_max_leaves_one_omits_every_fork },
    { "limits", "zero_dispatch_quota",
      case_limits_zero_dispatch_quota },
    { "limits", "rejects_unsupported_configurations",
      case_limits_rejects_unsupported_configurations },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
