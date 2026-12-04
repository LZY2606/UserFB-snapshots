/***************************************************************************************************

  Zyan Disassembler Library (Zydis)

  Original Author : Florian Bernd

 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.

***************************************************************************************************/

/**
 * @file
 * Regression tests for the offline watchpoint planning module (`Zydis/WatchPlan.h`).
 */

#include <Zydis/WatchPlan.h>

#include <stdio.h>
#include <string.h>

/* ============================================================================================== */
/* Test framework                                                                                 */
/* ============================================================================================== */

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond) \
    do \
    { \
        ++g_checks; \
        if (!(cond)) \
        { \
            ++g_failures; \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

/* ============================================================================================== */
/* Instruction encodings (64-bit mode)                                                            */
/* ============================================================================================== */

static const ZyanU8 I_MOV_RAX_mRBX[]   = { 0x48, 0x8B, 0x03 };       // mov rax, [rbx]
static const ZyanU8 I_MOV_mRBX_RAX[]   = { 0x48, 0x89, 0x03 };       // mov [rbx], rax
static const ZyanU8 I_MOV_EAX_mRBX[]   = { 0x8B, 0x03 };             // mov eax, [rbx]
static const ZyanU8 I_MOV_mRBX_EAX[]   = { 0x89, 0x03 };             // mov [rbx], eax
static const ZyanU8 I_MOV_ECX_mRBX[]   = { 0x8B, 0x0B };             // mov ecx, [rbx]
static const ZyanU8 I_MOV_RCX_mRBX[]   = { 0x48, 0x8B, 0x0B };       // mov rcx, [rbx]
static const ZyanU8 I_MOV_mRBX_RCX[]   = { 0x48, 0x89, 0x0B };       // mov [rbx], rcx
static const ZyanU8 I_MOV_CL_mRBX[]    = { 0x8A, 0x0B };             // mov cl, [rbx]
static const ZyanU8 I_MOV_mRBX_CX[]    = { 0x66, 0x89, 0x0B };       // mov [rbx], cx
static const ZyanU8 I_ADD_mRBX_EAX[]   = { 0x01, 0x03 };             // add [rbx], eax
static const ZyanU8 I_XCHG_mRDX_RCX[]  = { 0x48, 0x87, 0x0A };       // xchg [rdx], rcx
static const ZyanU8 I_LEA_RAX_mRBX8[]  = { 0x48, 0x8D, 0x43, 0x08 }; // lea rax, [rbx+8]
static const ZyanU8 I_MOV_RAX_mRIP[]   = { 0x48, 0x8B, 0x05, 0x00, 0x01, 0x00, 0x00 };
static const ZyanU8 I_MOV_mRIP_RAX[]   = { 0x48, 0x89, 0x05, 0x00, 0x01, 0x00, 0x00 };
static const ZyanU8 I_MOV_EAX_mEBX[]   = { 0x67, 0x8B, 0x03 };       // mov eax, [ebx]
static const ZyanU8 I_MOV_EAX_mEBX1[]  = { 0x67, 0x8B, 0x43, 0x01 }; // mov eax, [ebx+1]
static const ZyanU8 I_MOV_AL_MOFFS[]   = { 0xA0, 0x34, 0x12, 0, 0, 0, 0, 0, 0 };
static const ZyanU8 I_MOV_FS_mRBX[]    = { 0x64, 0x48, 0x89, 0x03 }; // mov fs:[rbx], rax
static const ZyanU8 I_REP_MOVSB[]      = { 0xF3, 0xA4 };             // rep movsb
static const ZyanU8 I_INC_mRBX[]       = { 0x48, 0xFF, 0x03 };       // inc qword [rbx]
static const ZyanU8 I_NOT_mRBX[]       = { 0x48, 0xF7, 0x13 };       // not qword [rbx]
static const ZyanU8 I_CMP_mRBX_EAX[]   = { 0x39, 0x03 };             // cmp [rbx], eax
static const ZyanU8 I_MOVZX_EAX_mRBX[] = { 0x0F, 0xB6, 0x03 };       // movzx eax, byte [rbx]
static const ZyanU8 I_MOVAPS_mRBX[]    = { 0x0F, 0x29, 0x03 };       // movaps [rbx], xmm0
static const ZyanU8 I_PUSH_RAX[]       = { 0x50 };                   // push rax
static const ZyanU8 I_MOV_RAX_SIB[]    = { 0x48, 0x8B, 0x44, 0x8B, 0x10 };
                                                    // mov rax, [rbx + rcx*4 + 0x10]

#define GPR_ALL 0xFFFFu

/* ============================================================================================== */
/* Helpers                                                                                        */
/* ============================================================================================== */

static ZydisWatchRecord MakeRecord(ZyanU64 runtime_address, const ZyanU8* bytes,
    ZyanU8 length)
{
    ZydisWatchRecord record;
    memset(&record, 0, sizeof(record));
    record.runtime_address = runtime_address;
    record.instruction = bytes;
    record.instruction_length = length;
    record.gpr_valid = GPR_ALL;
    return record;
}

static ZyanU8 CountAccesses(const ZydisWatchRecord* record,
    ZydisWatchMemAccess accesses[ZYDIS_WATCH_MAX_RECORD_ACCESSES])
{
    ZyanU8 count = 0;
    const ZyanStatus status = ZydisWatchRecordAccesses(record, accesses, &count, NULL);
    CHECK(status == ZYAN_STATUS_SUCCESS);
    return count;
}

/* ============================================================================================== */
/* Extraction tests                                                                               */
/* ============================================================================================== */

static void TestExtractBasic(void)
{
    ZydisWatchMemAccess acc[ZYDIS_WATCH_MAX_RECORD_ACCESSES];
    ZydisWatchRecord rec;
    ZyanU8 count;

    // mov rax, [rbx] -- 8-byte read
    rec = MakeRecord(0x1000, I_MOV_RAX_mRBX, sizeof(I_MOV_RAX_mRBX));
    rec.gpr[ZYDIS_WATCH_GPR_RBX] = 0x2000;
    count = CountAccesses(&rec, acc);
    CHECK(count == 1);
    CHECK(acc[0].address == 0x2000);
    CHECK(acc[0].size == 8);
    CHECK(acc[0].access == ZYDIS_WATCH_ACCESS_READ);

    // mov [rbx], rax -- 8-byte write
    rec = MakeRecord(0x1000, I_MOV_mRBX_RAX, sizeof(I_MOV_mRBX_RAX));
    rec.gpr[ZYDIS_WATCH_GPR_RBX] = 0x2008;
    count = CountAccesses(&rec, acc);
    CHECK(count == 1);
    CHECK(acc[0].address == 0x2008);
    CHECK(acc[0].size == 8);
    CHECK(acc[0].access == ZYDIS_WATCH_ACCESS_WRITE);

    // add [rbx], eax -- 4-byte read-modify-write
    rec = MakeRecord(0x1000, I_ADD_mRBX_EAX, sizeof(I_ADD_mRBX_EAX));
    rec.gpr[ZYDIS_WATCH_GPR_RBX] = 0x3004;
    count = CountAccesses(&rec, acc);
    CHECK(count == 1);
    CHECK(acc[0].address == 0x3004);
    CHECK(acc[0].size == 4);
    CHECK(acc[0].access == ZYDIS_WATCH_ACCESS_READWRITE);

    // xchg [rdx], rcx -- 8-byte read-modify-write
    rec = MakeRecord(0x1000, I_XCHG_mRDX_RCX, sizeof(I_XCHG_mRDX_RCX));
    rec.gpr[ZYDIS_WATCH_GPR_RDX] = 0x4000;
    count = CountAccesses(&rec, acc);
    CHECK(count == 1);
    CHECK(acc[0].address == 0x4000);
    CHECK(acc[0].size == 8);
    CHECK(acc[0].access == ZYDIS_WATCH_ACCESS_READWRITE);

    // lea rax, [rbx+8] -- no memory access
    rec = MakeRecord(0x1000, I_LEA_RAX_mRBX8, sizeof(I_LEA_RAX_mRBX8));
    rec.gpr[ZYDIS_WATCH_GPR_RBX] = 0x5000;
    count = CountAccesses(&rec, acc);
    CHECK(count == 0);

    // cmp [rbx], eax -- 4-byte read
    rec = MakeRecord(0x1000, I_CMP_mRBX_EAX, sizeof(I_CMP_mRBX_EAX));
    rec.gpr[ZYDIS_WATCH_GPR_RBX] = 0x6000;
    count = CountAccesses(&rec, acc);
    CHECK(count == 1);
    CHECK(acc[0].size == 4);
    CHECK(acc[0].access == ZYDIS_WATCH_ACCESS_READ);

    // inc qword [rbx] -- 8-byte read-modify-write
    rec = MakeRecord(0x1000, I_INC_mRBX, sizeof(I_INC_mRBX));
    rec.gpr[ZYDIS_WATCH_GPR_RBX] = 0x7000;
    count = CountAccesses(&rec, acc);
    CHECK(count == 1);
    CHECK(acc[0].size == 8);
    CHECK(acc[0].access == ZYDIS_WATCH_ACCESS_READWRITE);

    // not qword [rbx] -- 8-byte read-modify-write
    rec = MakeRecord(0x1000, I_NOT_mRBX, sizeof(I_NOT_mRBX));
    rec.gpr[ZYDIS_WATCH_GPR_RBX] = 0x7100;
    count = CountAccesses(&rec, acc);
    CHECK(count == 1);
    CHECK(acc[0].size == 8);
    CHECK(acc[0].access == ZYDIS_WATCH_ACCESS_READWRITE);

    // movzx eax, byte [rbx] -- 1-byte read
    rec = MakeRecord(0x1000, I_MOVZX_EAX_mRBX, sizeof(I_MOVZX_EAX_mRBX));
    rec.gpr[ZYDIS_WATCH_GPR_RBX] = 0x7200;
    count = CountAccesses(&rec, acc);
    CHECK(count == 1);
    CHECK(acc[0].size == 1);
    CHECK(acc[0].access == ZYDIS_WATCH_ACCESS_READ);

    // mov [rbx], cx -- 2-byte write
    rec = MakeRecord(0x1000, I_MOV_mRBX_CX, sizeof(I_MOV_mRBX_CX));
    rec.gpr[ZYDIS_WATCH_GPR_RBX] = 0x7300;
    count = CountAccesses(&rec, acc);
    CHECK(count == 1);
    CHECK(acc[0].size == 2);
    CHECK(acc[0].access == ZYDIS_WATCH_ACCESS_WRITE);

    // mov rax, [rbx + rcx*4 + 0x10] -- SIB addressing
    rec = MakeRecord(0x1000, I_MOV_RAX_SIB, sizeof(I_MOV_RAX_SIB));
    rec.gpr[ZYDIS_WATCH_GPR_RBX] = 0x100;
    rec.gpr[ZYDIS_WATCH_GPR_RCX] = 0x10;
    count = CountAccesses(&rec, acc);
    CHECK(count == 1);
    CHECK(acc[0].address == 0x100 + 0x10 * 4 + 0x10);
    CHECK(acc[0].size == 8);

    // mov al, [0x1234] -- absolute moffs addressing
    rec = MakeRecord(0x1000, I_MOV_AL_MOFFS, sizeof(I_MOV_AL_MOFFS));
    count = CountAccesses(&rec, acc);
    CHECK(count == 1);
    CHECK(acc[0].address == 0x1234);
    CHECK(acc[0].size == 1);
    CHECK(acc[0].access == ZYDIS_WATCH_ACCESS_READ);
}

static void TestExtractRipRelative(void)
{
    ZydisWatchMemAccess acc[ZYDIS_WATCH_MAX_RECORD_ACCESSES];
    ZydisWatchRecord rec;
    ZyanU8 count;

    // mov rax, [rip+0x100] at 0x1000: EA = 0x1000 + 7 + 0x100 = 0x1107
    rec = MakeRecord(0x1000, I_MOV_RAX_mRIP, sizeof(I_MOV_RAX_mRIP));
    count = CountAccesses(&rec, acc);
    CHECK(count == 1);
    CHECK(acc[0].address == 0x1107);
    CHECK(acc[0].size == 8);
    CHECK(acc[0].access == ZYDIS_WATCH_ACCESS_READ);

    // Same instruction at a different runtime address moves with the instruction.
    rec = MakeRecord(0x2000, I_MOV_RAX_mRIP, sizeof(I_MOV_RAX_mRIP));
    count = CountAccesses(&rec, acc);
    CHECK(count == 1);
    CHECK(acc[0].address == 0x2107);

    // mov [rip+0x100], rax at 0x3000: EA = 0x3000 + 7 + 0x100 = 0x3107
    rec = MakeRecord(0x3000, I_MOV_mRIP_RAX, sizeof(I_MOV_mRIP_RAX));
    count = CountAccesses(&rec, acc);
    CHECK(count == 1);
    CHECK(acc[0].address == 0x3107);
    CHECK(acc[0].access == ZYDIS_WATCH_ACCESS_WRITE);
}

static void TestExtractAddressWidth32(void)
{
    ZydisWatchMemAccess acc[ZYDIS_WATCH_MAX_RECORD_ACCESSES];
    ZydisWatchRecord rec;
    ZyanU8 count;

    // mov eax, [ebx] with RBX = 0x1_0000_0005: truncated to 32 bits -> EA = 5
    rec = MakeRecord(0x1000, I_MOV_EAX_mEBX, sizeof(I_MOV_EAX_mEBX));
    rec.gpr[ZYDIS_WATCH_GPR_RBX] = 0x100000005ULL;
    count = CountAccesses(&rec, acc);
    CHECK(count == 1);
    CHECK(acc[0].address == 5);
    CHECK(acc[0].size == 4);

    // mov eax, [ebx+1] with EBX = 0xFFFFFFFF: wraps at 32 bits, zero-extended -> EA = 0
    rec = MakeRecord(0x1000, I_MOV_EAX_mEBX1, sizeof(I_MOV_EAX_mEBX1));
    rec.gpr[ZYDIS_WATCH_GPR_RBX] = 0xFFFFFFFFULL;
    count = CountAccesses(&rec, acc);
    CHECK(count == 1);
    CHECK(acc[0].address == 0);
    CHECK(acc[0].size == 4);
}

static void TestExtractUnsupported(void)
{
    ZydisWatchMemAccess acc[ZYDIS_WATCH_MAX_RECORD_ACCESSES];
    ZydisWatchPlanDiag diag;
    ZydisWatchRecord rec;
    ZyanU8 count;
    ZyanStatus status;

    // Missing register value.
    rec = MakeRecord(0x1000, I_MOV_RAX_mRBX, sizeof(I_MOV_RAX_mRBX));
    rec.gpr_valid = GPR_ALL & ~(1u << ZYDIS_WATCH_GPR_RBX);
    status = ZydisWatchRecordAccesses(&rec, acc, &count, &diag);
    CHECK(status == ZYDIS_STATUS_WATCH_UNSUPPORTED);
    CHECK(diag.record == 0);
    CHECK(diag.operand == 1); // the memory operand of `mov rax, [rbx]`

    // Non-zero segment base (FS) can not be resolved from the record.
    rec = MakeRecord(0x1000, I_MOV_FS_mRBX, sizeof(I_MOV_FS_mRBX));
    rec.gpr[ZYDIS_WATCH_GPR_RBX] = 0x2000;
    status = ZydisWatchRecordAccesses(&rec, acc, &count, &diag);
    CHECK(status == ZYDIS_STATUS_WATCH_UNSUPPORTED);
    CHECK(diag.operand == 0); // the memory operand of `mov fs:[rbx], rax`

    // String-repeat semantics.
    rec = MakeRecord(0x1000, I_REP_MOVSB, sizeof(I_REP_MOVSB));
    status = ZydisWatchRecordAccesses(&rec, acc, &count, &diag);
    CHECK(status == ZYDIS_STATUS_WATCH_UNSUPPORTED);

    // Unsupported instruction (no explicit scalar memory operand semantics).
    rec = MakeRecord(0x1000, I_PUSH_RAX, sizeof(I_PUSH_RAX));
    status = ZydisWatchRecordAccesses(&rec, acc, &count, &diag);
    CHECK(status == ZYDIS_STATUS_WATCH_UNSUPPORTED);

    // Unsupported instruction (vector move, 16-byte width).
    rec = MakeRecord(0x1000, I_MOVAPS_mRBX, sizeof(I_MOVAPS_mRBX));
    rec.gpr[ZYDIS_WATCH_GPR_RBX] = 0x2000;
    status = ZydisWatchRecordAccesses(&rec, acc, &count, &diag);
    CHECK(status == ZYDIS_STATUS_WATCH_UNSUPPORTED);

    // Undecodable bytes.
    {
        static const ZyanU8 bad[] = { 0x0F, 0x0B }; // ud2: no memory operand, unsupported
        rec = MakeRecord(0x1000, bad, sizeof(bad));
        status = ZydisWatchRecordAccesses(&rec, acc, &count, &diag);
        CHECK(status == ZYDIS_STATUS_WATCH_UNSUPPORTED);
    }

    // Address range overflow: 8-byte access at 0xFFFFFFFFFFFFFFFC.
    rec = MakeRecord(0x1000, I_MOV_RAX_mRBX, sizeof(I_MOV_RAX_mRBX));
    rec.gpr[ZYDIS_WATCH_GPR_RBX] = 0xFFFFFFFFFFFFFFFCULL;
    status = ZydisWatchRecordAccesses(&rec, acc, &count, &diag);
    CHECK(status == ZYDIS_STATUS_WATCH_OVERFLOW);
}

/* ============================================================================================== */
/* Planner directed tests                                                                         */
/* ============================================================================================== */

static void TestPlanBasicWidening(void)
{
    // Two adjacent write targets share one 2-byte slot.
    const ZydisWatchTarget targets[] = {
        { 0x100, 1, ZYDIS_WATCH_ACCESS_WRITE },
        { 0x101, 1, ZYDIS_WATCH_ACCESS_WRITE },
    };
    ZydisWatchRecord records[2];
    records[0] = MakeRecord(0x1000, I_MOV_mRBX_RAX, sizeof(I_MOV_mRBX_RAX));
    records[0].gpr[ZYDIS_WATCH_GPR_RBX] = 0x100; // writes the targets: genuine
    records[1] = MakeRecord(0x1000, I_MOV_EAX_mRBX, sizeof(I_MOV_EAX_mRBX));
    records[1].gpr[ZYDIS_WATCH_GPR_RBX] = 0x102; // reads nearby non-target bytes

    ZydisWatchPlan plan;
    ZyanStatus status = ZydisWatchPlanCreate(records, 2, targets, 2, 4, &plan, NULL);
    CHECK(status == ZYAN_STATUS_SUCCESS);
    CHECK(plan.feasible);
    CHECK(plan.slot_count == 1);
    CHECK(plan.slots[0].address == 0x100);
    CHECK(plan.slots[0].length == 2);
    CHECK(plan.slots[0].trigger == ZYDIS_WATCH_TRIGGER_WRITE);
    CHECK(plan.noise_count == 0);
    CHECK(plan.watched_bytes == 2);
    CHECK(plan.target_count == 2);
    CHECK(plan.target_slots[0] == 0x1);
    CHECK(plan.target_slots[1] == 0x1);
    CHECK(plan.record_flags[0] == ZYDIS_WATCH_RECORD_FLAG_TARGET);
    CHECK(plan.record_triggered[0] == 0x1);
    CHECK(plan.record_flags[1] == 0);
    CHECK(plan.record_triggered[1] == 0);
}

static void TestPlanNoiseMultiSlotCountsOnce(void)
{
    // Read-watched targets at 0x100 and 0x104. One 8-byte write at 0x0FE hits both
    // 1-byte slots but only counts as a single noise record. A 1-byte read at 0x102
    // makes the 8-byte slot alternative strictly worse.
    const ZydisWatchTarget targets[] = {
        { 0x100, 1, ZYDIS_WATCH_ACCESS_READ },
        { 0x104, 1, ZYDIS_WATCH_ACCESS_READ },
    };
    ZydisWatchRecord records[2];
    records[0] = MakeRecord(0x1000, I_MOV_mRBX_RCX, sizeof(I_MOV_mRBX_RCX));
    records[0].gpr[ZYDIS_WATCH_GPR_RBX] = 0x0FE; // writes 0x0FE..0x105
    records[1] = MakeRecord(0x1000, I_MOV_CL_mRBX, sizeof(I_MOV_CL_mRBX));
    records[1].gpr[ZYDIS_WATCH_GPR_RBX] = 0x102; // reads 0x102

    ZydisWatchPlan plan;
    ZyanStatus status = ZydisWatchPlanCreate(records, 2, targets, 2, 4, &plan, NULL);
    CHECK(status == ZYAN_STATUS_SUCCESS);
    CHECK(plan.feasible);
    CHECK(plan.slot_count == 2);
    CHECK(plan.slots[0].address == 0x100);
    CHECK(plan.slots[0].length == 1);
    CHECK(plan.slots[0].trigger == ZYDIS_WATCH_TRIGGER_READWRITE);
    CHECK(plan.slots[1].address == 0x104);
    CHECK(plan.slots[1].length == 1);
    CHECK(plan.slots[1].trigger == ZYDIS_WATCH_TRIGGER_READWRITE);
    CHECK(plan.noise_count == 1);
    CHECK(plan.watched_bytes == 2);
    // The write touches the target bytes but not with the watched (read) class.
    CHECK(plan.record_flags[0] == ZYDIS_WATCH_RECORD_FLAG_NOISE);
    CHECK(plan.record_triggered[0] == 0x3); // hits both slots, counts once
    CHECK(plan.record_flags[1] == 0);
    CHECK(plan.record_triggered[1] == 0);
    CHECK(plan.target_slots[0] == 0x1);
    CHECK(plan.target_slots[1] == 0x2);
}

static void TestPlanReadModifyWrite(void)
{
    // Write-watched 4-byte range. A read-modify-write record is genuine, a pure read
    // neither counts as genuine nor triggers a write-only slot.
    const ZydisWatchTarget targets[] = {
        { 0x200, 4, ZYDIS_WATCH_ACCESS_WRITE },
    };
    ZydisWatchRecord records[3];
    records[0] = MakeRecord(0x1000, I_ADD_mRBX_EAX, sizeof(I_ADD_mRBX_EAX));
    records[0].gpr[ZYDIS_WATCH_GPR_RBX] = 0x200; // RMW on the target
    records[1] = MakeRecord(0x1000, I_MOV_EAX_mRBX, sizeof(I_MOV_EAX_mRBX));
    records[1].gpr[ZYDIS_WATCH_GPR_RBX] = 0x200; // pure read of the target
    records[2] = MakeRecord(0x1000, I_MOV_mRBX_EAX, sizeof(I_MOV_mRBX_EAX));
    records[2].gpr[ZYDIS_WATCH_GPR_RBX] = 0x204; // write just past the slot

    ZydisWatchPlan plan;
    ZyanStatus status = ZydisWatchPlanCreate(records, 3, targets, 1, 4, &plan, NULL);
    CHECK(status == ZYAN_STATUS_SUCCESS);
    CHECK(plan.slot_count == 1);
    CHECK(plan.slots[0].address == 0x200);
    CHECK(plan.slots[0].length == 4);
    CHECK(plan.slots[0].trigger == ZYDIS_WATCH_TRIGGER_WRITE);
    CHECK(plan.noise_count == 0);
    CHECK(plan.record_flags[0] == ZYDIS_WATCH_RECORD_FLAG_TARGET);
    CHECK(plan.record_triggered[0] == 0x1); // RMW fires the write slot
    CHECK(plan.record_flags[1] == 0);
    CHECK(plan.record_triggered[1] == 0);   // pure read does not fire a write slot
    CHECK(plan.record_flags[2] == 0);
    CHECK(plan.record_triggered[2] == 0);
}

static void TestPlanCrossingAlignmentBoundary(void)
{
    // Targets at 0x107 and 0x108 can not share a single naturally aligned slot.
    const ZydisWatchTarget targets[] = {
        { 0x107, 1, ZYDIS_WATCH_ACCESS_WRITE },
        { 0x108, 1, ZYDIS_WATCH_ACCESS_WRITE },
    };
    ZydisWatchPlan plan;
    ZyanStatus status = ZydisWatchPlanCreate(NULL, 0, targets, 2, 4, &plan, NULL);
    CHECK(status == ZYAN_STATUS_SUCCESS);
    CHECK(plan.feasible);
    CHECK(plan.slot_count == 2);
    CHECK(plan.slots[0].address == 0x107);
    CHECK(plan.slots[0].length == 1);
    CHECK(plan.slots[1].address == 0x108);
    CHECK(plan.slots[1].length == 1);
    CHECK(plan.noise_count == 0);
    CHECK(plan.target_slots[0] == 0x1);
    CHECK(plan.target_slots[1] == 0x2);
}

static void TestPlanRipRelative(void)
{
    const ZydisWatchTarget targets[] = {
        { 0x1107, 1, ZYDIS_WATCH_ACCESS_WRITE },
    };
    ZydisWatchRecord records[3];
    // Reads the target (not genuine for a write watch, does not fire a write slot).
    records[0] = MakeRecord(0x1000, I_MOV_RAX_mRIP, sizeof(I_MOV_RAX_mRIP));
    // Writes the target (genuine).
    records[1] = MakeRecord(0x1000, I_MOV_mRIP_RAX, sizeof(I_MOV_mRIP_RAX));
    // Writes 0x2107 (different instruction address, unrelated range).
    records[2] = MakeRecord(0x2000, I_MOV_mRIP_RAX, sizeof(I_MOV_mRIP_RAX));

    ZydisWatchPlan plan;
    ZyanStatus status = ZydisWatchPlanCreate(records, 3, targets, 1, 4, &plan, NULL);
    CHECK(status == ZYAN_STATUS_SUCCESS);
    CHECK(plan.slot_count == 1);
    CHECK(plan.slots[0].address == 0x1107);
    CHECK(plan.slots[0].length == 1);
    CHECK(plan.slots[0].trigger == ZYDIS_WATCH_TRIGGER_WRITE);
    CHECK(plan.noise_count == 0);
    CHECK(plan.record_triggered[0] == 0);
    CHECK(plan.record_flags[1] == ZYDIS_WATCH_RECORD_FLAG_TARGET);
    CHECK(plan.record_triggered[1] == 0x1);
    CHECK(plan.record_triggered[2] == 0);
}

static void TestPlanAddressWidth32(void)
{
    // 32-bit address width wraps at 32 bits and zero-extends: the record reads
    // address 0 even though RBX holds 0xFFFFFFFF.
    const ZydisWatchTarget targets[] = {
        { 0x0, 1, ZYDIS_WATCH_ACCESS_READ },
    };
    ZydisWatchRecord records[1];
    records[0] = MakeRecord(0x1000, I_MOV_EAX_mEBX1, sizeof(I_MOV_EAX_mEBX1));
    records[0].gpr[ZYDIS_WATCH_GPR_RBX] = 0xFFFFFFFFULL;

    ZydisWatchPlan plan;
    ZyanStatus status = ZydisWatchPlanCreate(records, 1, targets, 1, 4, &plan, NULL);
    CHECK(status == ZYAN_STATUS_SUCCESS);
    CHECK(plan.slot_count == 1);
    CHECK(plan.slots[0].address == 0x0);
    CHECK(plan.slots[0].length == 1);
    CHECK(plan.slots[0].trigger == ZYDIS_WATCH_TRIGGER_READWRITE);
    CHECK(plan.noise_count == 0);
    CHECK(plan.record_flags[0] == ZYDIS_WATCH_RECORD_FLAG_TARGET);
}

static void TestPlanRepeatedAddresses(void)
{
    // Three identical records writing a read-watched target byte: each one is a
    // separate noise record.
    const ZydisWatchTarget targets[] = {
        { 0x300, 1, ZYDIS_WATCH_ACCESS_READ },
        { 0x308, 1, ZYDIS_WATCH_ACCESS_READ },
    };
    ZydisWatchRecord records[3];
    for (int i = 0; i < 3; ++i)
    {
        records[i] = MakeRecord(0x1000, I_MOV_mRBX_RCX, sizeof(I_MOV_mRBX_RCX));
        records[i].gpr[ZYDIS_WATCH_GPR_RBX] = 0x300; // writes 0x300..0x307
    }

    ZydisWatchPlan plan;
    ZyanStatus status = ZydisWatchPlanCreate(records, 3, targets, 2, 4, &plan, NULL);
    CHECK(status == ZYAN_STATUS_SUCCESS);
    CHECK(plan.slot_count == 2);
    CHECK(plan.slots[0].address == 0x300);
    CHECK(plan.slots[1].address == 0x308);
    CHECK(plan.noise_count == 3);
    for (int i = 0; i < 3; ++i)
    {
        CHECK(plan.record_flags[i] == ZYDIS_WATCH_RECORD_FLAG_NOISE);
        CHECK(plan.record_triggered[i] == 0x1);
    }
}

static void TestPlanTriggerLexTieBreak(void)
{
    // No records: every feasible plan has zero noise. The write trigger sorts before
    // the read-write trigger and must win the tie-break for write-only targets.
    // The targets sit in different 8-byte-aligned regions, so two slots are needed.
    const ZydisWatchTarget targets[] = {
        { 0x100, 1, ZYDIS_WATCH_ACCESS_WRITE },
        { 0x108, 1, ZYDIS_WATCH_ACCESS_WRITE },
    };
    ZydisWatchPlan plan;
    ZyanStatus status = ZydisWatchPlanCreate(NULL, 0, targets, 2, 4, &plan, NULL);
    CHECK(status == ZYAN_STATUS_SUCCESS);
    CHECK(plan.slot_count == 2);
    CHECK(plan.slots[0].address == 0x100);
    CHECK(plan.slots[0].length == 1);
    CHECK(plan.slots[0].trigger == ZYDIS_WATCH_TRIGGER_WRITE);
    CHECK(plan.slots[1].address == 0x108);
    CHECK(plan.slots[1].length == 1);
    CHECK(plan.slots[1].trigger == ZYDIS_WATCH_TRIGGER_WRITE);
    CHECK(plan.watched_bytes == 2);

    // A single write-watched byte prefers the smallest slot.
    const ZydisWatchTarget one[] = {
        { 0x104, 1, ZYDIS_WATCH_ACCESS_WRITE },
    };
    status = ZydisWatchPlanCreate(NULL, 0, one, 1, 4, &plan, NULL);
    CHECK(status == ZYAN_STATUS_SUCCESS);
    CHECK(plan.slot_count == 1);
    CHECK(plan.slots[0].address == 0x104);
    CHECK(plan.slots[0].length == 1);
    CHECK(plan.slots[0].trigger == ZYDIS_WATCH_TRIGGER_WRITE);
}

static void TestPlanMixedAccessClasses(void)
{
    // A read-watched and a write-watched byte share one slot: the slot must use the
    // read-write trigger to cover the read-watched byte.
    const ZydisWatchTarget targets[] = {
        { 0x100, 1, ZYDIS_WATCH_ACCESS_READ },
        { 0x101, 1, ZYDIS_WATCH_ACCESS_WRITE },
    };
    ZydisWatchRecord records[2];
    records[0] = MakeRecord(0x1000, I_MOV_CL_mRBX, sizeof(I_MOV_CL_mRBX));
    records[0].gpr[ZYDIS_WATCH_GPR_RBX] = 0x100; // reads the read-watched byte
    records[1] = MakeRecord(0x1000, I_MOV_mRBX_CX, sizeof(I_MOV_mRBX_CX));
    records[1].gpr[ZYDIS_WATCH_GPR_RBX] = 0x100; // writes both bytes

    ZydisWatchPlan plan;
    ZyanStatus status = ZydisWatchPlanCreate(records, 2, targets, 2, 4, &plan, NULL);
    CHECK(status == ZYAN_STATUS_SUCCESS);
    CHECK(plan.slot_count == 1);
    CHECK(plan.slots[0].address == 0x100);
    CHECK(plan.slots[0].length == 2);
    CHECK(plan.slots[0].trigger == ZYDIS_WATCH_TRIGGER_READWRITE);
    CHECK(plan.target_slots[0] == 0x1);
    CHECK(plan.target_slots[1] == 0x1);
    CHECK(plan.noise_count == 0);
    CHECK(plan.record_flags[0] == ZYDIS_WATCH_RECORD_FLAG_TARGET);
    CHECK(plan.record_flags[1] == ZYDIS_WATCH_RECORD_FLAG_TARGET);
}

static void TestPlanInfeasible(void)
{
    // Five scattered write targets can not be covered by four slots.
    ZydisWatchTarget targets[5];
    for (int i = 0; i < 5; ++i)
    {
        targets[i].address = (ZyanU64)i * 0x10;
        targets[i].size = 1;
        targets[i].access = ZYDIS_WATCH_ACCESS_WRITE;
    }
    ZydisWatchPlan plan;
    ZyanStatus status = ZydisWatchPlanCreate(NULL, 0, targets, 5, 4, &plan, NULL);
    CHECK(status == ZYDIS_STATUS_WATCH_INFEASIBLE);

    // Zero allowed slots with pending targets is infeasible as well.
    status = ZydisWatchPlanCreate(NULL, 0, targets, 1, 0, &plan, NULL);
    CHECK(status == ZYDIS_STATUS_WATCH_INFEASIBLE);

    // Read targets need read-write slots; still feasible here.
    targets[0].access = ZYDIS_WATCH_ACCESS_READ;
    status = ZydisWatchPlanCreate(NULL, 0, targets, 1, 1, &plan, NULL);
    CHECK(status == ZYAN_STATUS_SUCCESS);
    CHECK(plan.slots[0].trigger == ZYDIS_WATCH_TRIGGER_READWRITE);
}

static void TestPlanLimitsAndInvalid(void)
{
    ZydisWatchPlan plan;
    ZydisWatchTarget target = { 0x100, 1, ZYDIS_WATCH_ACCESS_WRITE };
    ZydisWatchRecord record = MakeRecord(0x1000, I_MOV_RAX_mRBX, sizeof(I_MOV_RAX_mRBX));
    ZyanStatus status;

    // Too many distinct target bytes.
    target.size = ZYDIS_WATCH_MAX_TARGET_BYTES + 1;
    status = ZydisWatchPlanCreate(NULL, 0, &target, 1, 4, &plan, NULL);
    CHECK(status == ZYAN_STATUS_INVALID_ARGUMENT);
    target.size = 1;

    // Too many records.
    {
        ZydisWatchRecord records[ZYDIS_WATCH_MAX_RECORDS + 1];
        memset(records, 0, sizeof(records));
        status = ZydisWatchPlanCreate(records, ZYDIS_WATCH_MAX_RECORDS + 1, &target, 1,
            4, &plan, NULL);
        CHECK(status == ZYAN_STATUS_INVALID_ARGUMENT);
    }

    // Slot limit above the architectural maximum.
    status = ZydisWatchPlanCreate(NULL, 0, &target, 1, ZYDIS_WATCH_MAX_SLOTS + 1,
        &plan, NULL);
    CHECK(status == ZYAN_STATUS_INVALID_ARGUMENT);

    // Empty target range.
    target.size = 0;
    status = ZydisWatchPlanCreate(NULL, 0, &target, 1, 4, &plan, NULL);
    CHECK(status == ZYAN_STATUS_INVALID_ARGUMENT);
    target.size = 1;

    // Invalid access class.
    target.access = ZYDIS_WATCH_ACCESS_NONE;
    status = ZydisWatchPlanCreate(NULL, 0, &target, 1, 4, &plan, NULL);
    CHECK(status == ZYAN_STATUS_INVALID_ARGUMENT);
    target.access = 0x08;
    status = ZydisWatchPlanCreate(NULL, 0, &target, 1, 4, &plan, NULL);
    CHECK(status == ZYAN_STATUS_INVALID_ARGUMENT);
    target.access = ZYDIS_WATCH_ACCESS_WRITE;

    // NULL arguments.
    status = ZydisWatchPlanCreate(NULL, 0, &target, 1, 4, NULL, NULL);
    CHECK(status == ZYAN_STATUS_INVALID_ARGUMENT);
    status = ZydisWatchPlanCreate(NULL, 1, &target, 1, 4, &plan, NULL);
    CHECK(status == ZYAN_STATUS_INVALID_ARGUMENT);
    status = ZydisWatchPlanCreate(NULL, 0, NULL, 1, 4, &plan, NULL);
    CHECK(status == ZYAN_STATUS_INVALID_ARGUMENT);

    // Record without instruction bytes.
    record.instruction = NULL;
    status = ZydisWatchPlanCreate(&record, 1, &target, 1, 4, &plan, NULL);
    CHECK(status == ZYAN_STATUS_INVALID_ARGUMENT);

    // Zero targets: trivial empty plan.
    status = ZydisWatchPlanCreate(NULL, 0, NULL, 0, 4, &plan, NULL);
    CHECK(status == ZYAN_STATUS_SUCCESS);
    CHECK(plan.slot_count == 0);
    CHECK(plan.noise_count == 0);
    CHECK(plan.feasible);
}

static void TestPlanOverflow(void)
{
    ZydisWatchPlan plan;
    ZydisWatchPlanDiag diag;

    // Target range wraps the address space.
    ZydisWatchTarget target = { 0xFFFFFFFFFFFFFFFEULL, 3, ZYDIS_WATCH_ACCESS_WRITE };
    ZyanStatus status = ZydisWatchPlanCreate(NULL, 0, &target, 1, 4, &plan, &diag);
    CHECK(status == ZYDIS_STATUS_WATCH_OVERFLOW);

    // Accessed range wraps the address space; the failing record is reported.
    ZydisWatchRecord records[2];
    records[0] = MakeRecord(0x1000, I_MOV_RAX_mRBX, sizeof(I_MOV_RAX_mRBX));
    records[0].gpr[ZYDIS_WATCH_GPR_RBX] = 0x100;
    records[1] = MakeRecord(0x1000, I_MOV_RAX_mRBX, sizeof(I_MOV_RAX_mRBX));
    records[1].gpr[ZYDIS_WATCH_GPR_RBX] = 0xFFFFFFFFFFFFFFFCULL;
    target.address = 0x100;
    target.size = 1;
    status = ZydisWatchPlanCreate(records, 2, &target, 1, 4, &plan, &diag);
    CHECK(status == ZYDIS_STATUS_WATCH_OVERFLOW);
    CHECK(diag.record == 1);
}

static void TestPlanUnsupportedPositions(void)
{
    ZydisWatchPlan plan;
    ZydisWatchPlanDiag diag;
    const ZydisWatchTarget target = { 0x100, 1, ZYDIS_WATCH_ACCESS_WRITE };

    // The unsupported record sits in the middle of the record list.
    ZydisWatchRecord records[3];
    records[0] = MakeRecord(0x1000, I_MOV_RAX_mRBX, sizeof(I_MOV_RAX_mRBX));
    records[0].gpr[ZYDIS_WATCH_GPR_RBX] = 0x100;
    records[1] = MakeRecord(0x1000, I_PUSH_RAX, sizeof(I_PUSH_RAX));
    records[2] = MakeRecord(0x1000, I_MOV_mRBX_RAX, sizeof(I_MOV_mRBX_RAX));
    records[2].gpr[ZYDIS_WATCH_GPR_RBX] = 0x100;
    ZyanStatus status = ZydisWatchPlanCreate(records, 3, &target, 1, 4, &plan, &diag);
    CHECK(status == ZYDIS_STATUS_WATCH_UNSUPPORTED);
    CHECK(diag.record == 1);

    // Missing register value in the last record.
    records[1] = MakeRecord(0x1000, I_MOV_RAX_mRBX, sizeof(I_MOV_RAX_mRBX));
    records[1].gpr[ZYDIS_WATCH_GPR_RBX] = 0x100;
    records[2] = MakeRecord(0x1000, I_MOV_RAX_mRBX, sizeof(I_MOV_RAX_mRBX));
    records[2].gpr_valid = GPR_ALL & ~(1u << ZYDIS_WATCH_GPR_RBX);
    status = ZydisWatchPlanCreate(records, 3, &target, 1, 4, &plan, &diag);
    CHECK(status == ZYDIS_STATUS_WATCH_UNSUPPORTED);
    CHECK(diag.record == 2);
    CHECK(diag.operand == 1);
}

static void TestPlanEvaluateConsistency(void)
{
    // Re-applying a created plan to the same records must reproduce the same cost.
    const ZydisWatchTarget targets[] = {
        { 0x100, 1, ZYDIS_WATCH_ACCESS_READ },
        { 0x104, 1, ZYDIS_WATCH_ACCESS_READ },
    };
    ZydisWatchRecord records[2];
    records[0] = MakeRecord(0x1000, I_MOV_mRBX_RCX, sizeof(I_MOV_mRBX_RCX));
    records[0].gpr[ZYDIS_WATCH_GPR_RBX] = 0x0FE;
    records[1] = MakeRecord(0x1000, I_MOV_CL_mRBX, sizeof(I_MOV_CL_mRBX));
    records[1].gpr[ZYDIS_WATCH_GPR_RBX] = 0x102;

    ZydisWatchPlan plan;
    ZyanStatus status = ZydisWatchPlanCreate(records, 2, targets, 2, 4, &plan, NULL);
    CHECK(status == ZYAN_STATUS_SUCCESS);

    ZydisWatchPlan eval;
    status = ZydisWatchPlanEvaluate(records, 2, targets, 2, plan.slots, plan.slot_count,
        &eval, NULL);
    CHECK(status == ZYAN_STATUS_SUCCESS);
    CHECK(eval.feasible == plan.feasible);
    CHECK(eval.noise_count == plan.noise_count);
    CHECK(eval.watched_bytes == plan.watched_bytes);
    CHECK(eval.slot_count == plan.slot_count);
    for (ZyanU32 i = 0; i < plan.target_count; ++i)
    {
        CHECK(eval.target_slots[i] == plan.target_slots[i]);
        CHECK(eval.target_addresses[i] == plan.target_addresses[i]);
        CHECK(eval.target_access[i] == plan.target_access[i]);
    }
    for (ZyanU32 i = 0; i < 2; ++i)
    {
        CHECK(eval.record_flags[i] == plan.record_flags[i]);
        CHECK(eval.record_triggered[i] == plan.record_triggered[i]);
    }

    // Evaluating an incomplete slot assignment reports infeasibility but succeeds.
    const ZydisWatchSlot empty_slots[1] = { { 0x1000, 1, ZYDIS_WATCH_TRIGGER_WRITE } };
    status = ZydisWatchPlanEvaluate(records, 2, targets, 2, empty_slots, 1, &eval, NULL);
    CHECK(status == ZYAN_STATUS_SUCCESS);
    CHECK(!eval.feasible);

    // Invalid slots are rejected.
    const ZydisWatchSlot bad_align[1] = { { 0x1001, 2, ZYDIS_WATCH_TRIGGER_WRITE } };
    status = ZydisWatchPlanEvaluate(records, 2, targets, 2, bad_align, 1, &eval, NULL);
    CHECK(status == ZYAN_STATUS_INVALID_ARGUMENT);
    const ZydisWatchSlot bad_len[1] = { { 0x1000, 3, ZYDIS_WATCH_TRIGGER_WRITE } };
    status = ZydisWatchPlanEvaluate(records, 2, targets, 2, bad_len, 1, &eval, NULL);
    CHECK(status == ZYAN_STATUS_INVALID_ARGUMENT);
}

/* ============================================================================================== */
/* Independent brute-force optimality check                                                       */
/* ============================================================================================== */

#define BF_MAX_TARGETS  8
#define BF_MAX_RECORDS  10
#define BF_MAX_CANDS    (BF_MAX_TARGETS * 4 * 2)

typedef struct BfCandidate_
{
    ZyanU64 address;
    ZyanU8 length;
    ZyanU8 trigger;
} BfCandidate;

typedef struct BfBest_
{
    int found;
    ZyanU32 noise;
    ZyanU8 slot_count;
    ZyanU32 watched_bytes;
    BfCandidate slots[ZYDIS_WATCH_MAX_SLOTS];
} BfBest;

static ZyanU64 g_rng_state = 0x9E3779B97F4A7C15ULL;

static ZyanU64 RngNext(void)
{
    // xorshift64*
    ZyanU64 x = g_rng_state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    g_rng_state = x;
    return x * 0x2545F4914F6CDD1DULL;
}

static ZyanU64 RngRange(ZyanU64 n)
{
    return RngNext() % n;
}

static int BfAccesses(const ZydisWatchRecord* records, ZyanUSize record_count,
    ZydisWatchMemAccess accesses[BF_MAX_RECORDS][ZYDIS_WATCH_MAX_RECORD_ACCESSES],
    ZyanU8 access_counts[BF_MAX_RECORDS])
{
    for (ZyanUSize r = 0; r < record_count; ++r)
    {
        if (ZydisWatchRecordAccesses(&records[r], accesses[r], &access_counts[r],
                NULL) != ZYAN_STATUS_SUCCESS)
        {
            return 0;
        }
    }
    return 1;
}

static int BfRecordIsTrue(const ZydisWatchMemAccess* accesses, ZyanU8 access_count,
    const ZyanU64* taddr, const ZyanU8* treq, ZyanU32 tcount)
{
    for (ZyanU8 a = 0; a < access_count; ++a)
    {
        for (ZyanU32 i = 0; i < tcount; ++i)
        {
            if ((taddr[i] >= accesses[a].address) &&
                (taddr[i] - accesses[a].address < accesses[a].size) &&
                (accesses[a].access & treq[i]))
            {
                return 1;
            }
        }
    }
    return 0;
}

static int BfSlotTriggers(const BfCandidate* slot, const ZydisWatchMemAccess* access)
{
    const ZyanU64 slot_last = slot->address + slot->length - 1;
    const ZyanU64 acc_last = access->address + access->size - 1;
    if ((access->address > slot_last) || (slot->address > acc_last))
    {
        return 0;
    }
    if (slot->trigger == ZYDIS_WATCH_TRIGGER_READWRITE)
    {
        return 1;
    }
    return (access->access & ZYDIS_WATCH_ACCESS_WRITE) != 0;
}

static int BfSlotCovers(const BfCandidate* slot, ZyanU64 taddr, ZyanU8 treq)
{
    if ((taddr < slot->address) || (taddr - slot->address >= slot->length))
    {
        return 0;
    }
    if (treq & ZYDIS_WATCH_ACCESS_READ)
    {
        return slot->trigger == ZYDIS_WATCH_TRIGGER_READWRITE;
    }
    return 1;
}

static int BfCompareSlots(const BfCandidate* a, const BfCandidate* b)
{
    if (a->address != b->address)
    {
        return a->address < b->address ? -1 : 1;
    }
    if (a->length != b->length)
    {
        return a->length < b->length ? -1 : 1;
    }
    if (a->trigger != b->trigger)
    {
        return a->trigger < b->trigger ? -1 : 1;
    }
    return 0;
}

/**
 * Independently computes the optimal plan: enumerates all candidate slots and all
 * combinations, evaluating noise directly from the extracted record accesses.
 */
static void BfSolve(const ZydisWatchMemAccess accesses[][ZYDIS_WATCH_MAX_RECORD_ACCESSES],
    const ZyanU8* access_counts, ZyanUSize record_count, const ZyanU64* taddr,
    const ZyanU8* treq, ZyanU32 tcount, ZyanU8 max_slots, BfBest* best)
{
    memset(best, 0, sizeof(*best));

    // Candidates: all naturally aligned ranges containing at least one target byte.
    BfCandidate cands[BF_MAX_CANDS];
    ZyanU32 cand_count = 0;
    for (ZyanU32 i = 0; i < tcount; ++i)
    {
        for (ZyanU8 li = 0; li < 4; ++li)
        {
            const ZyanU8 length = (ZyanU8)(1u << li);
            const ZyanU64 address = taddr[i] & ~((ZyanU64)length - 1);
            for (ZyanU8 t = ZYDIS_WATCH_TRIGGER_WRITE; t <= ZYDIS_WATCH_TRIGGER_READWRITE;
                 ++t)
            {
                int dup = 0;
                for (ZyanU32 j = 0; j < cand_count; ++j)
                {
                    if (cands[j].address == address && cands[j].length == length &&
                        cands[j].trigger == t)
                    {
                        dup = 1;
                        break;
                    }
                }
                if (!dup)
                {
                    cands[cand_count].address = address;
                    cands[cand_count].length = length;
                    cands[cand_count].trigger = t;
                    ++cand_count;
                }
            }
        }
    }
    // Sort candidates by (address, length, trigger).
    for (ZyanU32 i = 1; i < cand_count; ++i)
    {
        const BfCandidate key = cands[i];
        ZyanU32 j = i;
        while (j > 0 && BfCompareSlots(&cands[j - 1], &key) > 0)
        {
            cands[j] = cands[j - 1];
            --j;
        }
        cands[j] = key;
    }

    // Genuine-target flags.
    int is_true[BF_MAX_RECORDS];
    for (ZyanUSize r = 0; r < record_count; ++r)
    {
        is_true[r] = BfRecordIsTrue(accesses[r], access_counts[r], taddr, treq, tcount);
    }

    // Enumerate all combinations.
    ZyanU8 max_k = max_slots;
    if (max_k > cand_count)
    {
        max_k = (ZyanU8)cand_count;
    }
    ZyanU32 idx[ZYDIS_WATCH_MAX_SLOTS];
    for (ZyanU8 k = 1; k <= max_k; ++k)
    {
        for (ZyanU8 j = 0; j < k; ++j)
        {
            idx[j] = j;
        }
        for (;;)
        {
            // Coverage check.
            int covered[BF_MAX_TARGETS];
            memset(covered, 0, sizeof(covered));
            ZyanU32 watched = 0;
            for (ZyanU8 j = 0; j < k; ++j)
            {
                watched += cands[idx[j]].length;
                for (ZyanU32 i = 0; i < tcount; ++i)
                {
                    if (BfSlotCovers(&cands[idx[j]], taddr[i], treq[i]))
                    {
                        covered[i] = 1;
                    }
                }
            }
            int feasible = 1;
            for (ZyanU32 i = 0; i < tcount; ++i)
            {
                if (!covered[i])
                {
                    feasible = 0;
                    break;
                }
            }
            if (feasible)
            {
                ZyanU32 noise = 0;
                for (ZyanUSize r = 0; r < record_count; ++r)
                {
                    if (is_true[r])
                    {
                        continue;
                    }
                    int hit = 0;
                    for (ZyanU8 j = 0; j < k && !hit; ++j)
                    {
                        for (ZyanU8 a = 0; a < access_counts[r]; ++a)
                        {
                            if (BfSlotTriggers(&cands[idx[j]], &accesses[r][a]))
                            {
                                hit = 1;
                                break;
                            }
                        }
                    }
                    noise += hit;
                }
                int better = 0;
                if (!best->found || noise < best->noise)
                {
                    better = 1;
                }
                else if (noise == best->noise)
                {
                    if (k < best->slot_count)
                    {
                        better = 1;
                    }
                    else if (k == best->slot_count)
                    {
                        if (watched < best->watched_bytes)
                        {
                            better = 1;
                        }
                        else if (watched == best->watched_bytes)
                        {
                            // Lexicographic on the sorted slot list.
                            for (ZyanU8 j = 0; j < k; ++j)
                            {
                                const int cmp =
                                    BfCompareSlots(&cands[idx[j]], &best->slots[j]);
                                if (cmp < 0)
                                {
                                    better = 1;
                                    break;
                                }
                                if (cmp > 0)
                                {
                                    break;
                                }
                            }
                        }
                    }
                }
                if (better)
                {
                    best->found = 1;
                    best->noise = noise;
                    best->slot_count = k;
                    best->watched_bytes = watched;
                    for (ZyanU8 j = 0; j < k; ++j)
                    {
                        best->slots[j] = cands[idx[j]];
                    }
                }
            }
            // Next combination.
            {
                int i = k - 1;
                while (i >= 0 && idx[i] >= cand_count - k + (ZyanU32)i)
                {
                    --i;
                }
                if (i < 0)
                {
                    break;
                }
                ++idx[i];
                for (ZyanU8 j = (ZyanU8)i + 1; j < k; ++j)
                {
                    idx[j] = idx[j - 1] + 1;
                }
            }
        }
    }
}

/**
 * Runs one scenario through the library and the independent brute-force solver and
 * compares the results.
 */
static int g_scenarios = 0;
static int g_scenarios_infeasible = 0;
static int g_scenarios_noisy = 0;
static int g_scenarios_multi_slot = 0;

static void CheckScenario(const ZydisWatchRecord* records, ZyanUSize record_count,
    const ZydisWatchTarget* targets, ZyanUSize target_count, ZyanU8 max_slots)
{
    ++g_scenarios;
    ZydisWatchPlan plan;
    const ZyanStatus status =
        ZydisWatchPlanCreate(records, record_count, targets, target_count, max_slots,
            &plan, NULL);

    // Expand the targets exactly like the public plan reports them.
    ZyanU64 taddr[BF_MAX_TARGETS];
    ZyanU8 treq[BF_MAX_TARGETS];
    ZyanU32 tcount = 0;
    for (ZyanUSize t = 0; t < target_count; ++t)
    {
        for (ZyanU64 i = 0; i < targets[t].size; ++i)
        {
            const ZyanU64 address = targets[t].address + i;
            ZyanU32 pos = 0;
            while (pos < tcount && taddr[pos] < address)
            {
                ++pos;
            }
            if (pos < tcount && taddr[pos] == address)
            {
                treq[pos] |= targets[t].access;
                continue;
            }
            for (ZyanU32 j = tcount; j > pos; --j)
            {
                taddr[j] = taddr[j - 1];
                treq[j] = treq[j - 1];
            }
            taddr[pos] = address;
            treq[pos] = targets[t].access;
            ++tcount;
        }
    }

    ZydisWatchMemAccess accesses[BF_MAX_RECORDS][ZYDIS_WATCH_MAX_RECORD_ACCESSES];
    ZyanU8 access_counts[BF_MAX_RECORDS];
    if (!BfAccesses(records, record_count, accesses, access_counts))
    {
        // Scenarios with unsupported records are not exercised here.
        CHECK(status == ZYDIS_STATUS_WATCH_UNSUPPORTED ||
              status == ZYDIS_STATUS_WATCH_OVERFLOW);
        return;
    }

    BfBest best;
    BfSolve(accesses, access_counts, record_count, taddr, treq, tcount, max_slots,
        &best);

    if (!best.found)
    {
        ++g_scenarios_infeasible;
        CHECK(status == ZYDIS_STATUS_WATCH_INFEASIBLE);
        return;
    }

    if (best.noise > 0)
    {
        ++g_scenarios_noisy;
    }
    if (best.slot_count > 1)
    {
        ++g_scenarios_multi_slot;
    }
    CHECK(status == ZYAN_STATUS_SUCCESS);
    if (status != ZYAN_STATUS_SUCCESS)
    {
        return;
    }
    CHECK(plan.noise_count == best.noise);
    CHECK(plan.slot_count == best.slot_count);
    CHECK(plan.watched_bytes == best.watched_bytes);
    CHECK(plan.target_count == tcount);
    if (plan.slot_count == best.slot_count)
    {
        for (ZyanU8 j = 0; j < best.slot_count; ++j)
        {
            CHECK(plan.slots[j].address == best.slots[j].address);
            CHECK(plan.slots[j].length == best.slots[j].length);
            CHECK(plan.slots[j].trigger == best.slots[j].trigger);
        }
    }

    // The plan must be self-consistent when re-evaluated.
    ZydisWatchPlan eval;
    const ZyanStatus eval_status = ZydisWatchPlanEvaluate(records, record_count,
        targets, target_count, plan.slots, plan.slot_count, &eval, NULL);
    CHECK(eval_status == ZYAN_STATUS_SUCCESS);
    if (eval_status == ZYAN_STATUS_SUCCESS)
    {
        CHECK(eval.noise_count == plan.noise_count);
        CHECK(eval.feasible);
        for (ZyanUSize r = 0; r < record_count; ++r)
        {
            CHECK(eval.record_flags[r] == plan.record_flags[r]);
            CHECK(eval.record_triggered[r] == plan.record_triggered[r]);
        }
    }
}

static void TestExhaustiveDirected(void)
{
    // Re-check the directed scenarios against the independent solver.
    {
        const ZydisWatchTarget targets[] = {
            { 0x100, 1, ZYDIS_WATCH_ACCESS_WRITE },
            { 0x101, 1, ZYDIS_WATCH_ACCESS_WRITE },
        };
        ZydisWatchRecord records[2];
        records[0] = MakeRecord(0x1000, I_MOV_mRBX_RAX, sizeof(I_MOV_mRBX_RAX));
        records[0].gpr[ZYDIS_WATCH_GPR_RBX] = 0x100;
        records[1] = MakeRecord(0x1000, I_MOV_EAX_mRBX, sizeof(I_MOV_EAX_mRBX));
        records[1].gpr[ZYDIS_WATCH_GPR_RBX] = 0x102;
        CheckScenario(records, 2, targets, 2, 4);
    }
    {
        const ZydisWatchTarget targets[] = {
            { 0x100, 1, ZYDIS_WATCH_ACCESS_READ },
            { 0x104, 1, ZYDIS_WATCH_ACCESS_READ },
        };
        ZydisWatchRecord records[2];
        records[0] = MakeRecord(0x1000, I_MOV_mRBX_RCX, sizeof(I_MOV_mRBX_RCX));
        records[0].gpr[ZYDIS_WATCH_GPR_RBX] = 0x0FE;
        records[1] = MakeRecord(0x1000, I_MOV_CL_mRBX, sizeof(I_MOV_CL_mRBX));
        records[1].gpr[ZYDIS_WATCH_GPR_RBX] = 0x102;
        CheckScenario(records, 2, targets, 2, 4);
    }
    {
        const ZydisWatchTarget targets[] = {
            { 0x107, 1, ZYDIS_WATCH_ACCESS_WRITE },
            { 0x108, 1, ZYDIS_WATCH_ACCESS_WRITE },
        };
        CheckScenario(NULL, 0, targets, 2, 4);
    }
    {
        const ZydisWatchTarget targets[] = {
            { 0x1107, 1, ZYDIS_WATCH_ACCESS_WRITE },
        };
        ZydisWatchRecord records[3];
        records[0] = MakeRecord(0x1000, I_MOV_RAX_mRIP, sizeof(I_MOV_RAX_mRIP));
        records[1] = MakeRecord(0x1000, I_MOV_mRIP_RAX, sizeof(I_MOV_mRIP_RAX));
        records[2] = MakeRecord(0x2000, I_MOV_mRIP_RAX, sizeof(I_MOV_mRIP_RAX));
        CheckScenario(records, 3, targets, 1, 4);
    }
    {
        // Infeasible: 5 targets, 4 slots.
        ZydisWatchTarget targets[5];
        for (int i = 0; i < 5; ++i)
        {
            targets[i].address = (ZyanU64)i * 0x10;
            targets[i].size = 1;
            targets[i].access = ZYDIS_WATCH_ACCESS_WRITE;
        }
        CheckScenario(NULL, 0, targets, 5, 4);
    }
}

static void TestExhaustiveRandom(void)
{
    static const ZyanU8* const pool_bytes[] = {
        I_MOV_RAX_mRBX,   // read 8
        I_MOV_mRBX_RAX,   // write 8
        I_MOV_CL_mRBX,    // read 1
        I_MOV_mRBX_CX,    // write 2
        I_MOV_EAX_mRBX,   // read 4
        I_MOV_mRBX_EAX,   // write 4
        I_ADD_mRBX_EAX,   // rmw 4
        I_LEA_RAX_mRBX8,  // no access
        I_MOVZX_EAX_mRBX, // read 1
        I_MOV_RCX_mRBX,   // read 8
        I_MOV_EAX_mEBX,   // read 4 (32-bit address width)
    };
    static const ZyanU8 pool_len[] = { 3, 3, 2, 3, 2, 2, 2, 4, 3, 3, 3 };

    for (int iter = 0; iter < 400; ++iter)
    {
        // Random targets inside a small window.
        ZydisWatchTarget targets[3];
        ZyanUSize target_count = 1 + RngRange(2);
        ZyanU64 base = 0x1000 + RngRange(0x30);
        for (ZyanUSize t = 0; t < target_count; ++t)
        {
            targets[t].address = base + RngRange(0x10);
            targets[t].size = 1 + RngRange(3);
            switch (RngRange(3))
            {
            case 0:  targets[t].access = ZYDIS_WATCH_ACCESS_READ;      break;
            case 1:  targets[t].access = ZYDIS_WATCH_ACCESS_WRITE;     break;
            default: targets[t].access = ZYDIS_WATCH_ACCESS_READWRITE; break;
            }
        }

        // Random records, clustered tightly around the targets to create noise
        // pressure on widened slots.
        ZydisWatchRecord records[BF_MAX_RECORDS];
        const ZyanUSize record_count = 1 + RngRange(BF_MAX_RECORDS - 1);
        for (ZyanUSize r = 0; r < record_count; ++r)
        {
            const ZyanUSize p = RngRange(sizeof(pool_len));
            records[r] = MakeRecord(0x1000, pool_bytes[p], pool_len[p]);
            records[r].gpr[ZYDIS_WATCH_GPR_RBX] = base - 8 + RngRange(0x30);
        }

        const ZyanU8 max_slots = (ZyanU8)(1 + RngRange(ZYDIS_WATCH_MAX_SLOTS));
        CheckScenario(records, record_count, targets, target_count, max_slots);
    }
}

/* ============================================================================================== */
/* Main                                                                                           */
/* ============================================================================================== */

int main(void)
{
    TestExtractBasic();
    TestExtractRipRelative();
    TestExtractAddressWidth32();
    TestExtractUnsupported();

    TestPlanBasicWidening();
    TestPlanNoiseMultiSlotCountsOnce();
    TestPlanReadModifyWrite();
    TestPlanCrossingAlignmentBoundary();
    TestPlanRipRelative();
    TestPlanAddressWidth32();
    TestPlanRepeatedAddresses();
    TestPlanTriggerLexTieBreak();
    TestPlanMixedAccessClasses();
    TestPlanInfeasible();
    TestPlanLimitsAndInvalid();
    TestPlanOverflow();
    TestPlanUnsupportedPositions();
    TestPlanEvaluateConsistency();

    TestExhaustiveDirected();
    TestExhaustiveRandom();

    printf("ZydisTestWatchPlan: %d checks, %d failures\n", g_checks, g_failures);
    printf("  scenarios: %d total, %d infeasible, %d noisy, %d multi-slot\n",
        g_scenarios, g_scenarios_infeasible, g_scenarios_noisy, g_scenarios_multi_slot);
    return g_failures ? 1 : 0;
}
