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
 * Regression tests for the offline hardware-watchpoint planner.
 *
 * Contains directed regression cases (duplicate addresses, read-modify-write,
 * alignment-boundary crossing, multi-slot hits of a single record,
 * RIP-relative addressing, 32-bit address wrap-around, unrepresentable
 * inputs) and a small-scale exhaustive brute-force cross-check of the
 * planner's optimality.
 */

#include <stdio.h>
#include <string.h>

#include <Zydis/Zydis.h>

/* ============================================================================================== */
/* Test framework                                                                                 */
/* ============================================================================================== */

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond) \
    do { \
        ++g_checks; \
        if (!(cond)) { \
            ++g_failures; \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

/* ============================================================================================== */
/* Instruction encodings (64-bit mode)                                                            */
/* ============================================================================================== */

static const ZyanU8 I_MOV_EBX_EAX[]      = { 0x89, 0x03 };                   /* mov [rbx], eax */
static const ZyanU8 I_MOV_EAX_EBX[]      = { 0x8B, 0x03 };                   /* mov eax, [rbx] */
static const ZyanU8 I_MOV_EBX8_EAX[]     = { 0x89, 0x43, 0x08 };             /* mov [rbx+8], eax */
static const ZyanU8 I_MOV_EBX_RCX4[]     = { 0x89, 0x44, 0x8B, 0x10 };       /* mov [rbx+rcx*4+0x10], eax */
static const ZyanU8 I_MOVB_EBX_AL[]      = { 0x88, 0x03 };                   /* mov [rbx], al */
static const ZyanU8 I_MOVW_EBX_AX[]      = { 0x66, 0x89, 0x03 };             /* mov [rbx], ax */
static const ZyanU8 I_MOVQ_EBX_RAX[]     = { 0x48, 0x89, 0x03 };             /* mov [rbx], rax */
static const ZyanU8 I_MOVQ_RAX_EBX[]     = { 0x48, 0x8B, 0x03 };             /* mov rax, [rbx] */
static const ZyanU8 I_ADD_EBX_EAX[]      = { 0x01, 0x03 };                   /* add [rbx], eax */
static const ZyanU8 I_XCHG_EBX_EAX[]     = { 0x87, 0x03 };                   /* xchg [rbx], eax */
static const ZyanU8 I_CMP_EBX_EAX[]      = { 0x39, 0x03 };                   /* cmp [rbx], eax */
static const ZyanU8 I_LEA_RAX_EBX8[]     = { 0x48, 0x8D, 0x43, 0x08 };       /* lea rax, [rbx+8] */
static const ZyanU8 I_NOP[]              = { 0x90 };                         /* nop */
static const ZyanU8 I_MOV_RIP_RAX[]      = { 0x48, 0x8B, 0x05, 0x10, 0, 0, 0 }; /* mov rax, [rip+0x10] */
static const ZyanU8 I_MOV32_EAX_ECX[]    = { 0x67, 0x89, 0x08 };             /* mov [eax], ecx (a32) */
static const ZyanU8 I_MOV32_EAX4_ECX[]   = { 0x67, 0x89, 0x48, 0x04 };       /* mov [eax+4], ecx (a32) */
static const ZyanU8 I_MOV_EBXD_EAX[]     = { 0x89, 0x83, 0x78, 0x56, 0x34, 0x12 }; /* mov [rbx+0x12345678], eax */
static const ZyanU8 I_STOSB[]            = { 0xAA };                         /* stosb */
static const ZyanU8 I_REP_MOVSB[]        = { 0xF3, 0xA4 };                   /* rep movsb */
static const ZyanU8 I_PUSH_RAX[]         = { 0x50 };                         /* push rax */
static const ZyanU8 I_MOV_FS_EBX_EAX[]   = { 0x64, 0x89, 0x03 };             /* mov fs:[rbx], eax */

#define REC(code_) { (code_), sizeof(code_), 0, { 0 } }

static ZydisWatchRecord make_record(const ZyanU8* code, ZyanUSize length,
    ZyanU64 runtime_address, ZyanU64 rbx)
{
    ZydisWatchRecord record;
    memset(&record, 0, sizeof(record));
    record.code = code;
    record.code_length = length;
    record.runtime_address = runtime_address;
    record.gpr[ZYDIS_WATCHPLAN_GPR_RBX] = rbx;
    return record;
}

/* Checks that re-evaluating the plan reproduces its stored cost. */
static void check_eval_consistency(const ZydisWatchPlan* plan,
    const ZydisWatchRecord* records, ZyanUSize record_count,
    const ZydisWatchTarget* targets, ZyanUSize target_count)
{
    ZydisWatchRecordEval evals[ZYDIS_WATCHPLAN_MAX_RECORDS];
    ZyanU32 noise = 0xFFFFFFFFu;
    const ZyanStatus status = ZydisWatchPlanEvaluate(plan, records, record_count,
        targets, target_count, evals, &noise);
    CHECK(ZYAN_SUCCESS(status));
    CHECK(noise == plan->noise_count);
    for (ZyanUSize r = 0; r < record_count; ++r)
    {
        const ZyanBool mask_bit =
            (plan->noise_mask[r >> 6] & ((ZyanU64)1u << (r & 63))) != 0;
        CHECK(evals[r].is_noise == mask_bit);
        CHECK(!evals[r].is_noise || evals[r].triggered);
        CHECK(!evals[r].triggered || (evals[r].slot_mask != 0));
    }
}

/* ============================================================================================== */
/* Directed regression cases                                                                      */
/* ============================================================================================== */

static void test_basic_write(void)
{
    const ZydisWatchRecord records[] = {
        make_record(I_MOV_EBX_EAX, sizeof(I_MOV_EBX_EAX), 0, 0x1000), /* genuine */
        make_record(I_MOV_EAX_EBX, sizeof(I_MOV_EAX_EBX), 0, 0x2000), /* read: no fire */
    };
    const ZydisWatchTarget targets[] = { { 0x1000, 4, ZYDIS_WATCH_ACCESS_WRITE } };
    ZydisWatchPlan plan;
    CHECK(ZYAN_SUCCESS(ZydisWatchPlanCompute(records, 2, targets, 1, 4, &plan,
        ZYAN_NULL)));
    CHECK(plan.slot_count == 1);
    CHECK(plan.slots[0].address == 0x1000);
    CHECK(plan.slots[0].length == 4);
    CHECK(plan.slots[0].trigger == ZYDIS_WATCH_TRIGGER_WRITE);
    CHECK(plan.noise_count == 0);
    CHECK(plan.total_bytes == 4);
    CHECK(plan.coverage[0] == 1 && plan.coverage[3] == 1);
    check_eval_consistency(&plan, records, 2, targets, 1);
}

static void test_read_needs_readwrite_trigger(void)
{
    const ZydisWatchRecord records[] = {
        make_record(I_MOV_EAX_EBX, sizeof(I_MOV_EAX_EBX), 0, 0x1000),
    };
    const ZydisWatchTarget targets[] = { { 0x1000, 4, ZYDIS_WATCH_ACCESS_READ } };
    ZydisWatchPlan plan;
    CHECK(ZYAN_SUCCESS(ZydisWatchPlanCompute(records, 1, targets, 1, 4, &plan,
        ZYAN_NULL)));
    CHECK(plan.slot_count == 1);
    CHECK(plan.slots[0].trigger == ZYDIS_WATCH_TRIGGER_READWRITE);
    CHECK(plan.noise_count == 0);
    check_eval_consistency(&plan, records, 1, targets, 1);
}

static void test_adjacent_fields_merge(void)
{
    const ZydisWatchTarget targets[] = {
        { 0x1000, 4, ZYDIS_WATCH_ACCESS_WRITE },
        { 0x1004, 4, ZYDIS_WATCH_ACCESS_WRITE },
    };
    ZydisWatchPlan plan;
    CHECK(ZYAN_SUCCESS(ZydisWatchPlanCompute(ZYAN_NULL, 0, targets, 2, 4, &plan,
        ZYAN_NULL)));
    /* One 8-byte slot beats two 4-byte slots (same noise, fewer slots). */
    CHECK(plan.slot_count == 1);
    CHECK(plan.slots[0].address == 0x1000);
    CHECK(plan.slots[0].length == 8);
    CHECK(plan.total_bytes == 8);
    CHECK(plan.coverage[0] == 1 && plan.coverage[7] == 1);
    check_eval_consistency(&plan, ZYAN_NULL, 0, targets, 2);
}

static void test_noise_tradeoff(void)
{
    /* Two 2-byte targets 4 bytes apart; a record writes the bytes in between.
     * One 8-byte slot would falsely trigger on that record, two 2-byte slots
     * do not. */
    const ZydisWatchRecord records[] = {
        make_record(I_MOV_EBX_EAX, sizeof(I_MOV_EBX_EAX), 0, 0x1002),
    };
    const ZydisWatchTarget targets[] = {
        { 0x1000, 2, ZYDIS_WATCH_ACCESS_WRITE },
        { 0x1006, 2, ZYDIS_WATCH_ACCESS_WRITE },
    };
    ZydisWatchPlan plan;
    CHECK(ZYAN_SUCCESS(ZydisWatchPlanCompute(records, 1, targets, 2, 4, &plan,
        ZYAN_NULL)));
    CHECK(plan.slot_count == 2);
    CHECK(plan.noise_count == 0);
    CHECK(plan.slots[0].address == 0x1000 && plan.slots[0].length == 2);
    CHECK(plan.slots[1].address == 0x1006 && plan.slots[1].length == 2);
    check_eval_consistency(&plan, records, 1, targets, 2);
}

static void test_duplicate_records_count_distinctly(void)
{
    /* max_slots = 1 forces a 4-byte slot that also covers the byte written by
     * the (duplicated) noise records. */
    const ZydisWatchRecord records[] = {
        make_record(I_MOVB_EBX_AL, sizeof(I_MOVB_EBX_AL), 0, 0x1001),
        make_record(I_MOVB_EBX_AL, sizeof(I_MOVB_EBX_AL), 0, 0x1001),
    };
    const ZydisWatchTarget targets[] = {
        { 0x1000, 1, ZYDIS_WATCH_ACCESS_WRITE },
        { 0x1002, 1, ZYDIS_WATCH_ACCESS_WRITE },
    };
    ZydisWatchPlan plan;
    CHECK(ZYAN_SUCCESS(ZydisWatchPlanCompute(records, 2, targets, 2, 1, &plan,
        ZYAN_NULL)));
    CHECK(plan.slot_count == 1);
    CHECK(plan.slots[0].address == 0x1000 && plan.slots[0].length == 4);
    CHECK(plan.noise_count == 2); /* both records counted */
    CHECK(plan.noise_mask[0] == 0x3);
    check_eval_consistency(&plan, records, 2, targets, 2);
}

static void test_read_modify_write(void)
{
    /* A read-modify-write access genuinely satisfies a read target and fires
     * write-only slots. */
    const ZydisWatchRecord records[] = {
        make_record(I_ADD_EBX_EAX, sizeof(I_ADD_EBX_EAX), 0, 0x1000), /* rmw */
        make_record(I_XCHG_EBX_EAX, sizeof(I_XCHG_EBX_EAX), 0, 0x2000),
    };
    const ZydisWatchTarget targets[] = { { 0x1000, 4, ZYDIS_WATCH_ACCESS_READ } };
    ZydisWatchPlan plan;
    CHECK(ZYAN_SUCCESS(ZydisWatchPlanCompute(records, 2, targets, 1, 4, &plan,
        ZYAN_NULL)));
    CHECK(plan.slot_count == 1);
    CHECK(plan.slots[0].trigger == ZYDIS_WATCH_TRIGGER_READWRITE);
    CHECK(plan.noise_count == 0); /* record 0 is genuine, record 1 is elsewhere */
    ZydisWatchRecordEval evals[2];
    ZyanU32 noise = 0;
    CHECK(ZYAN_SUCCESS(ZydisWatchPlanEvaluate(&plan, records, 2, targets, 1,
        evals, &noise)));
    CHECK(evals[0].triggered && !evals[0].is_noise);
    CHECK(evals[0].access_class == ZYDIS_WATCH_ACCESS_READWRITE);
    CHECK(!evals[1].triggered);
    check_eval_consistency(&plan, records, 2, targets, 1);
}

static void test_crossing_alignment_boundary(void)
{
    /* A 2-byte target crossing an 8-byte boundary cannot be covered by a
     * single slot. */
    const ZydisWatchTarget targets[] = { { 0x1007, 2, ZYDIS_WATCH_ACCESS_WRITE } };
    ZydisWatchPlan plan;
    CHECK(ZYAN_SUCCESS(ZydisWatchPlanCompute(ZYAN_NULL, 0, targets, 1, 4, &plan,
        ZYAN_NULL)));
    CHECK(plan.slot_count == 2);
    CHECK(plan.slots[0].address == 0x1007 && plan.slots[0].length == 1);
    CHECK(plan.slots[1].address == 0x1008 && plan.slots[1].length == 1);
    CHECK(plan.coverage[0] == 1 && plan.coverage[1] == 2);
    check_eval_consistency(&plan, ZYAN_NULL, 0, targets, 1);
}

static void test_single_record_hitting_two_slots_counts_once(void)
{
    /* Read targets at 0x1000 and 0x1007. Record 0 writes 8 bytes at 0x1000:
     * it hits both slots but is not genuine (write vs. read class) and must be
     * counted only once. Record 1 writes the byte in between and only fires a
     * wide slot, forcing the two-slot plan. */
    const ZydisWatchRecord records[] = {
        make_record(I_MOVQ_EBX_RAX, sizeof(I_MOVQ_EBX_RAX), 0, 0x1000),
        make_record(I_MOVB_EBX_AL, sizeof(I_MOVB_EBX_AL), 0, 0x1003),
    };
    const ZydisWatchTarget targets[] = {
        { 0x1000, 1, ZYDIS_WATCH_ACCESS_READ },
        { 0x1007, 1, ZYDIS_WATCH_ACCESS_READ },
    };
    ZydisWatchPlan plan;
    CHECK(ZYAN_SUCCESS(ZydisWatchPlanCompute(records, 2, targets, 2, 4, &plan,
        ZYAN_NULL)));
    CHECK(plan.slot_count == 2);
    CHECK(plan.slots[0].address == 0x1000 && plan.slots[0].length == 1);
    CHECK(plan.slots[1].address == 0x1007 && plan.slots[1].length == 1);
    CHECK(plan.slots[0].trigger == ZYDIS_WATCH_TRIGGER_READWRITE);
    CHECK(plan.noise_count == 1); /* record 0 only, counted once */
    ZydisWatchRecordEval evals[2];
    CHECK(ZYAN_SUCCESS(ZydisWatchPlanEvaluate(&plan, records, 2, targets, 2,
        evals, ZYAN_NULL)));
    CHECK(evals[0].is_noise && evals[0].slot_mask == 0x3);
    CHECK(!evals[1].triggered);
    check_eval_consistency(&plan, records, 2, targets, 2);
}

static void test_rip_relative(void)
{
    /* mov rax, [rip+0x10] at 0x2000 accesses 0x2000 + 7 + 0x10 = 0x2017. */
    const ZydisWatchRecord records[] = {
        make_record(I_MOV_RIP_RAX, sizeof(I_MOV_RIP_RAX), 0x2000, 0),
    };
    const ZydisWatchTarget targets[] = { { 0x2017, 1, ZYDIS_WATCH_ACCESS_READ } };
    ZydisWatchPlan plan;
    CHECK(ZYAN_SUCCESS(ZydisWatchPlanCompute(records, 1, targets, 1, 4, &plan,
        ZYAN_NULL)));
    CHECK(plan.slot_count == 1);
    CHECK(plan.slots[0].address == 0x2017);
    CHECK(plan.slots[0].length == 1);
    CHECK(plan.noise_count == 0);
    check_eval_consistency(&plan, records, 1, targets, 1);
}

static void test_address_width_32_wrap(void)
{
    /* mov [eax+4], ecx with EAX = 0xFFFFFFFF wraps to address 3. */
    ZydisWatchRecord record =
        make_record(I_MOV32_EAX4_ECX, sizeof(I_MOV32_EAX4_ECX), 0, 0);
    record.gpr[ZYDIS_WATCHPLAN_GPR_RAX] = 0xFFFFFFFFFFFFFFFFull;
    const ZydisWatchRecord records[] = { record };
    const ZydisWatchTarget targets[] = { { 0x3, 1, ZYDIS_WATCH_ACCESS_WRITE } };
    ZydisWatchPlan plan;
    CHECK(ZYAN_SUCCESS(ZydisWatchPlanCompute(records, 1, targets, 1, 4, &plan,
        ZYAN_NULL)));
    CHECK(plan.slot_count == 1);
    CHECK(plan.slots[0].address == 0x3);
    CHECK(plan.slots[0].length == 1);
    CHECK(plan.noise_count == 0);
    check_eval_consistency(&plan, records, 1, targets, 1);
}

static void test_unsupported_records(void)
{
    const struct
    {
        const ZyanU8* code;
        ZyanUSize length;
    } cases[] = {
        { I_STOSB, sizeof(I_STOSB) },               /* string op */
        { I_REP_MOVSB, sizeof(I_REP_MOVSB) },       /* string repeat */
        { I_PUSH_RAX, sizeof(I_PUSH_RAX) },         /* unsupported mnemonic */
        { I_MOV_FS_EBX_EAX, sizeof(I_MOV_FS_EBX_EAX) }, /* segment override */
    };
    const ZydisWatchTarget targets[] = { { 0x1000, 1, ZYDIS_WATCH_ACCESS_WRITE } };
    for (ZyanUSize i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i)
    {
        const ZydisWatchRecord records[] = {
            make_record(I_NOP, sizeof(I_NOP), 0, 0),
            make_record(cases[i].code, cases[i].length, 0, 0x1000),
        };
        ZydisWatchPlan plan;
        ZyanUSize error_record = 0xFFFFFFFFu;
        const ZyanStatus status =
            ZydisWatchPlanCompute(records, 2, targets, 1, 4, &plan, &error_record);
        CHECK(status == ZYDIS_STATUS_WATCHPLAN_UNSUPPORTED);
        CHECK(error_record == 1);
    }
}

static void test_overflow(void)
{
    const ZydisWatchTarget targets[] = { { 0x1000, 1, ZYDIS_WATCH_ACCESS_WRITE } };
    ZydisWatchPlan plan;
    ZyanUSize error_record = 0xFFFFFFFFu;

    /* Base + displacement overflows 64 bits. */
    ZydisWatchRecord r1 =
        make_record(I_MOV_EBXD_EAX, sizeof(I_MOV_EBXD_EAX), 0, 0);
    r1.gpr[ZYDIS_WATCHPLAN_GPR_RBX] = 0xFFFFFFFFF0000000ull;
    CHECK(ZydisWatchPlanCompute(&r1, 1, targets, 1, 4, &plan, &error_record) ==
        ZYDIS_STATUS_WATCHPLAN_OVERFLOW);
    CHECK(error_record == 0);

    /* Access end address overflows. */
    ZydisWatchRecord r2 =
        make_record(I_MOVQ_EBX_RAX, sizeof(I_MOVQ_EBX_RAX), 0, 0);
    r2.gpr[ZYDIS_WATCHPLAN_GPR_RBX] = 0xFFFFFFFFFFFFFFFCull;
    CHECK(ZydisWatchPlanCompute(&r2, 1, targets, 1, 4, &plan, &error_record) ==
        ZYDIS_STATUS_WATCHPLAN_OVERFLOW);

    /* RIP-relative next-instruction address overflows. */
    ZydisWatchRecord r3 =
        make_record(I_MOV_RIP_RAX, sizeof(I_MOV_RIP_RAX), 0xFFFFFFFFFFFFFFFCull, 0);
    CHECK(ZydisWatchPlanCompute(&r3, 1, targets, 1, 4, &plan, &error_record) ==
        ZYDIS_STATUS_WATCHPLAN_OVERFLOW);

    /* Target range overflows. */
    const ZydisWatchTarget bad_target[] = {
        { 0xFFFFFFFFFFFFFFFFull, 2, ZYDIS_WATCH_ACCESS_READ }
    };
    CHECK(ZydisWatchPlanCompute(ZYAN_NULL, 0, bad_target, 1, 4, &plan,
        ZYAN_NULL) == ZYDIS_STATUS_WATCHPLAN_OVERFLOW);
}

static void test_infeasible(void)
{
    /* Five scattered bytes cannot be covered by four slots. */
    const ZydisWatchTarget targets[] = {
        { 0x1000, 1, ZYDIS_WATCH_ACCESS_WRITE },
        { 0x1010, 1, ZYDIS_WATCH_ACCESS_WRITE },
        { 0x1020, 1, ZYDIS_WATCH_ACCESS_WRITE },
        { 0x1030, 1, ZYDIS_WATCH_ACCESS_WRITE },
        { 0x1040, 1, ZYDIS_WATCH_ACCESS_WRITE },
    };
    ZydisWatchPlan plan;
    CHECK(ZydisWatchPlanCompute(ZYAN_NULL, 0, targets, 5, 4, &plan, ZYAN_NULL) ==
        ZYDIS_STATUS_WATCHPLAN_INFEASIBLE);
    /* ... but four of them can. */
    CHECK(ZYAN_SUCCESS(ZydisWatchPlanCompute(ZYAN_NULL, 0, targets, 4, 4, &plan,
        ZYAN_NULL)));
    CHECK(plan.slot_count == 4);
}

static void test_invalid_arguments(void)
{
    ZydisWatchPlan plan;
    const ZydisWatchTarget targets[] = { { 0x1000, 1, ZYDIS_WATCH_ACCESS_WRITE } };
    const ZydisWatchTarget bad_access[] = { { 0x1000, 1, 0 } };
    const ZydisWatchTarget bad_access2[] = { { 0x1000, 1, 0x40 } };
    ZydisWatchTarget many[5];
    for (ZyanUSize i = 0; i < 5; ++i)
    {
        many[i].address = 0x1000 + i * 8;
        many[i].length = 8;
        many[i].access = ZYDIS_WATCH_ACCESS_READ;
    }
    CHECK(ZydisWatchPlanCompute(ZYAN_NULL, 0, targets, 1, 4, ZYAN_NULL,
        ZYAN_NULL) == ZYAN_STATUS_INVALID_ARGUMENT);
    CHECK(ZydisWatchPlanCompute(ZYAN_NULL, 0, targets, 1, 0, &plan,
        ZYAN_NULL) == ZYAN_STATUS_INVALID_ARGUMENT);
    CHECK(ZydisWatchPlanCompute(ZYAN_NULL, 0, targets, 1, 5, &plan,
        ZYAN_NULL) == ZYAN_STATUS_INVALID_ARGUMENT);
    CHECK(ZydisWatchPlanCompute(ZYAN_NULL, 0, bad_access, 1, 4, &plan,
        ZYAN_NULL) == ZYAN_STATUS_INVALID_ARGUMENT);
    CHECK(ZydisWatchPlanCompute(ZYAN_NULL, 0, bad_access2, 1, 4, &plan,
        ZYAN_NULL) == ZYAN_STATUS_INVALID_ARGUMENT);
    CHECK(ZydisWatchPlanCompute(ZYAN_NULL, 0, many, 5, 4, &plan, ZYAN_NULL) ==
        ZYAN_STATUS_INVALID_ARGUMENT); /* 40 > 24 distinct bytes */
}

static void test_lea_and_nop_have_no_access(void)
{
    const ZydisWatchRecord records[] = {
        make_record(I_LEA_RAX_EBX8, sizeof(I_LEA_RAX_EBX8), 0, 0x0FF8),
        make_record(I_NOP, sizeof(I_NOP), 0, 0),
    };
    const ZydisWatchTarget targets[] = { { 0x1000, 1, ZYDIS_WATCH_ACCESS_WRITE } };
    ZydisWatchPlan plan;
    CHECK(ZYAN_SUCCESS(ZydisWatchPlanCompute(records, 2, targets, 1, 4, &plan,
        ZYAN_NULL)));
    CHECK(plan.noise_count == 0);
    ZydisWatchRecordEval evals[2];
    CHECK(ZYAN_SUCCESS(ZydisWatchPlanEvaluate(&plan, records, 2, targets, 1,
        evals, ZYAN_NULL)));
    CHECK(!evals[0].triggered && !evals[1].triggered);
    check_eval_consistency(&plan, records, 2, targets, 1);
}

static void test_sib_and_indexed_addressing(void)
{
    /* mov [rbx+rcx*4+0x10], eax with RBX=0x1000, RCX=2 -> 0x1018. */
    ZydisWatchRecord record =
        make_record(I_MOV_EBX_RCX4, sizeof(I_MOV_EBX_RCX4), 0, 0x1000);
    record.gpr[ZYDIS_WATCHPLAN_GPR_RCX] = 2;
    const ZydisWatchRecord records[] = { record };
    const ZydisWatchTarget targets[] = { { 0x1018, 4, ZYDIS_WATCH_ACCESS_WRITE } };
    ZydisWatchPlan plan;
    CHECK(ZYAN_SUCCESS(ZydisWatchPlanCompute(records, 1, targets, 1, 4, &plan,
        ZYAN_NULL)));
    CHECK(plan.slot_count == 1);
    CHECK(plan.slots[0].address == 0x1018);
    CHECK(plan.noise_count == 0);
    check_eval_consistency(&plan, records, 1, targets, 1);
}

static void test_overlapping_targets_merge_classes(void)
{
    /* Overlapping targets merge their access classes per byte. */
    const ZydisWatchTarget targets[] = {
        { 0x1000, 2, ZYDIS_WATCH_ACCESS_READ },
        { 0x1001, 2, ZYDIS_WATCH_ACCESS_WRITE },
    };
    ZydisWatchPlan plan;
    CHECK(ZYAN_SUCCESS(ZydisWatchPlanCompute(ZYAN_NULL, 0, targets, 2, 4, &plan,
        ZYAN_NULL)));
    /* Byte 0x1000: read. Byte 0x1001: read+write. Byte 0x1002: write.
     * One 4-byte read-write slot covers everything. */
    CHECK(plan.slot_count == 1);
    CHECK(plan.slots[0].address == 0x1000);
    CHECK(plan.slots[0].length == 4);
    CHECK(plan.slots[0].trigger == ZYDIS_WATCH_TRIGGER_READWRITE);
    CHECK(plan.coverage[0] == 1 && plan.coverage[1] == 1 && plan.coverage[2] == 1);
    check_eval_consistency(&plan, ZYAN_NULL, 0, targets, 2);
}

/* ============================================================================================== */
/* Brute-force optimality cross-check                                                             */
/* ============================================================================================== */

typedef struct BfAccess_
{
    ZyanU64 address;
    ZyanU8 length;
    ZyanU8 access;
} BfAccess;

typedef struct BfRecord_
{
    ZyanU8 count;
    BfAccess entries[4];
} BfRecord;

/*
 * Independent re-implementation of the access extraction: decodes each record
 * with the production decoder and evaluates addresses directly.
 */
static ZyanU64 bf_gpr(const ZydisWatchRecord* record, ZydisRegister reg)
{
    if ((reg >= ZYDIS_REGISTER_RAX) && (reg <= ZYDIS_REGISTER_R15))
    {
        return record->gpr[reg - ZYDIS_REGISTER_RAX];
    }
    if ((reg >= ZYDIS_REGISTER_EAX) && (reg <= ZYDIS_REGISTER_R15D))
    {
        return record->gpr[reg - ZYDIS_REGISTER_EAX] & 0xFFFFFFFFu;
    }
    return 0;
}

static ZyanStatus bf_extract(const ZydisWatchRecord* record, BfRecord* out)
{
    ZydisDecoder decoder;
    ZYAN_CHECK(ZydisDecoderInit(&decoder, ZYDIS_MACHINE_MODE_LONG_64,
        ZYDIS_STACK_WIDTH_64));
    ZydisDecodedInstruction insn;
    ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
    ZYAN_CHECK(ZydisDecoderDecodeFull(&decoder, record->code, record->code_length,
        &insn, ops));
    out->count = 0;
    for (ZyanU8 i = 0; i < insn.operand_count; ++i)
    {
        if ((ops[i].type != ZYDIS_OPERAND_TYPE_MEMORY) ||
            (ops[i].mem.type != ZYDIS_MEMOP_TYPE_MEM))
        {
            continue;
        }
        ZyanU64 base = 0;
        if (ops[i].mem.base == ZYDIS_REGISTER_RIP)
        {
            base = record->runtime_address + insn.length;
        } else if (ops[i].mem.base != ZYDIS_REGISTER_NONE)
        {
            base = bf_gpr(record, ops[i].mem.base);
        }
        ZyanU64 index = 0;
        if (ops[i].mem.index != ZYDIS_REGISTER_NONE)
        {
            index = bf_gpr(record, ops[i].mem.index);
        }
        ZyanU64 addr;
        if (insn.address_width == 32)
        {
            addr = (ZyanU32)((ZyanU32)base +
                (ZyanU32)index * (ZyanU32)ops[i].mem.scale +
                (ZyanU32)ops[i].mem.disp.value);
        } else
        {
            addr = base + index * ops[i].mem.scale + (ZyanU64)ops[i].mem.disp.value;
        }
        ZyanU8 access = 0;
        if (ops[i].actions & ZYDIS_OPERAND_ACTION_READ)
        {
            access |= ZYDIS_WATCH_ACCESS_READ;
        }
        if (ops[i].actions & ZYDIS_OPERAND_ACTION_WRITE)
        {
            access |= ZYDIS_WATCH_ACCESS_WRITE;
        }
        out->entries[out->count].address = addr;
        out->entries[out->count].length = (ZyanU8)(ops[i].size / 8);
        out->entries[out->count].access = access;
        ++out->count;
    }
    return ZYAN_STATUS_SUCCESS;
}

typedef struct BfSlot_
{
    ZyanU64 address;
    ZyanU8 length;
    ZyanU8 trigger;
} BfSlot;

static ZyanBool bf_slot_fires(const BfSlot* slot, const BfAccess* access)
{
    if ((slot->trigger != ZYDIS_WATCH_TRIGGER_READWRITE) &&
        !(access->access & ZYDIS_WATCH_ACCESS_WRITE))
    {
        return ZYAN_FALSE;
    }
    return (access->address <= slot->address + slot->length - 1) &&
        (slot->address <= access->address + access->length - 1);
}

static int bf_slot_cmp(const BfSlot* a, const BfSlot* b)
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

/* Exhaustive optimality check for one small case. */
static void bf_cross_check(const ZydisWatchRecord* records, ZyanUSize record_count,
    const ZydisWatchTarget* targets, ZyanUSize target_count, ZyanU8 max_slots)
{
    ZydisWatchPlan plan;
    const ZyanStatus status = ZydisWatchPlanCompute(records, record_count,
        targets, target_count, max_slots, &plan, ZYAN_NULL);
    CHECK((status == ZYAN_STATUS_SUCCESS) ||
        (status == ZYDIS_STATUS_WATCHPLAN_INFEASIBLE));
    if ((status != ZYAN_STATUS_SUCCESS) &&
        (status != ZYDIS_STATUS_WATCHPLAN_INFEASIBLE))
    {
        return;
    }

    /* Expand target bytes. */
    ZyanU64 taddr[ZYDIS_WATCHPLAN_MAX_TARGET_BYTES];
    ZyanU8 treq[ZYDIS_WATCHPLAN_MAX_TARGET_BYTES];
    ZyanU32 tcount = 0;
    for (ZyanUSize t = 0; t < target_count; ++t)
    {
        for (ZyanU64 j = 0; j < targets[t].length; ++j)
        {
            const ZyanU64 a = targets[t].address + j;
            ZyanU32 slot = tcount;
            for (ZyanU32 i = 0; i < tcount; ++i)
            {
                if (taddr[i] == a)
                {
                    slot = i;
                    break;
                }
            }
            if (slot == tcount)
            {
                taddr[tcount] = a;
                treq[tcount] = 0;
                ++tcount;
            }
            treq[slot] |= targets[t].access;
        }
    }

    /* Extract accesses independently. */
    BfRecord bf_records[ZYDIS_WATCHPLAN_MAX_RECORDS];
    for (ZyanUSize r = 0; r < record_count; ++r)
    {
        CHECK(ZYAN_SUCCESS(bf_extract(&records[r], &bf_records[r])));
    }

    /* Enumerate all candidate slots. */
    BfSlot slots[ZYDIS_WATCHPLAN_MAX_TARGET_BYTES * 4 * 2];
    ZyanU32 slot_count = 0;
    static const ZyanU8 lens[4] = { 1, 2, 4, 8 };
    for (ZyanU32 i = 0; i < tcount; ++i)
    {
        for (ZyanU8 l = 0; l < 4; ++l)
        {
            const ZyanU64 base = taddr[i] & ~((ZyanU64)lens[l] - 1);
            for (ZyanU8 trig = 0; trig < 2; ++trig)
            {
                ZyanBool dup = ZYAN_FALSE;
                for (ZyanU32 s = 0; s < slot_count; ++s)
                {
                    if ((slots[s].address == base) && (slots[s].length == lens[l]) &&
                        (slots[s].trigger == trig))
                    {
                        dup = ZYAN_TRUE;
                        break;
                    }
                }
                if (!dup)
                {
                    slots[slot_count].address = base;
                    slots[slot_count].length = lens[l];
                    slots[slot_count].trigger = trig;
                    ++slot_count;
                }
            }
        }
    }

    /* Exhaustive subset search. */
    ZyanBool found = ZYAN_FALSE;
    ZyanU32 best_noise = 0, best_bytes = 0;
    ZyanU8 best_count = 0;
    BfSlot best[ZYDIS_WATCHPLAN_MAX_SLOTS];
    const ZyanU8 max_count =
        (ZyanU8)(max_slots < slot_count ? max_slots : slot_count);
    for (ZyanU8 count = 1; count <= max_count; ++count)
    {
        ZyanU8 idx[ZYDIS_WATCHPLAN_MAX_SLOTS];
        for (ZyanU8 i = 0; i < count; ++i)
        {
            idx[i] = i;
        }
        for (;;)
        {
            /* Coverage check. */
            ZyanBool feasible = ZYAN_TRUE;
            for (ZyanU32 i = 0; i < tcount && feasible; ++i)
            {
                ZyanBool read_ok = !(treq[i] & ZYDIS_WATCH_ACCESS_READ);
                ZyanBool write_ok = !(treq[i] & ZYDIS_WATCH_ACCESS_WRITE);
                for (ZyanU8 s = 0; s < count; ++s)
                {
                    const BfSlot* slot = &slots[idx[s]];
                    if ((taddr[i] >= slot->address) &&
                        (taddr[i] <= slot->address + slot->length - 1))
                    {
                        if (slot->trigger == ZYDIS_WATCH_TRIGGER_READWRITE)
                        {
                            read_ok = ZYAN_TRUE;
                        }
                        write_ok = ZYAN_TRUE;
                    }
                }
                feasible = read_ok && write_ok;
            }
            if (feasible)
            {
                /* Noise: distinct records falsely triggered. */
                ZyanU32 noise = 0;
                for (ZyanUSize r = 0; r < record_count; ++r)
                {
                    ZyanBool genuine = ZYAN_FALSE;
                    for (ZyanU8 a = 0; a < bf_records[r].count && !genuine; ++a)
                    {
                        for (ZyanU32 i = 0; i < tcount; ++i)
                        {
                            const BfAccess* e = &bf_records[r].entries[a];
                            if ((taddr[i] >= e->address) &&
                                (taddr[i] <= e->address + e->length - 1) &&
                                (treq[i] & e->access))
                            {
                                genuine = ZYAN_TRUE;
                                break;
                            }
                        }
                    }
                    if (genuine)
                    {
                        continue;
                    }
                    for (ZyanU8 a = 0; a < bf_records[r].count; ++a)
                    {
                        ZyanBool fired = ZYAN_FALSE;
                        for (ZyanU8 s = 0; s < count; ++s)
                        {
                            if (bf_slot_fires(&slots[idx[s]],
                                &bf_records[r].entries[a]))
                            {
                                fired = ZYAN_TRUE;
                                break;
                            }
                        }
                        if (fired)
                        {
                            ++noise;
                            break;
                        }
                    }
                }
                ZyanU32 total = 0;
                BfSlot current[ZYDIS_WATCHPLAN_MAX_SLOTS];
                for (ZyanU8 s = 0; s < count; ++s)
                {
                    current[s] = slots[idx[s]];
                    total += slots[idx[s]].length;
                }
                /* Sort by (address, length, trigger). */
                for (ZyanU8 a = 1; a < count; ++a)
                {
                    const BfSlot key = current[a];
                    ZyanI8 b = (ZyanI8)a - 1;
                    while ((b >= 0) && (bf_slot_cmp(&current[b], &key) > 0))
                    {
                        current[b + 1] = current[b];
                        --b;
                    }
                    current[b + 1] = key;
                }
                ZyanBool better = ZYAN_FALSE;
                if (!found || (noise < best_noise) ||
                    ((noise == best_noise) && (count < best_count)) ||
                    ((noise == best_noise) && (count == best_count) &&
                        (total < best_bytes)))
                {
                    better = ZYAN_TRUE;
                } else if ((noise == best_noise) && (count == best_count) &&
                    (total == best_bytes))
                {
                    for (ZyanU8 s = 0; s < count; ++s)
                    {
                        const int cmp = bf_slot_cmp(&current[s], &best[s]);
                        if (cmp != 0)
                        {
                            better = (cmp < 0);
                            break;
                        }
                    }
                }
                if (better)
                {
                    found = ZYAN_TRUE;
                    best_noise = noise;
                    best_count = count;
                    best_bytes = total;
                    for (ZyanU8 s = 0; s < count; ++s)
                    {
                        best[s] = current[s];
                    }
                }
            }
            ZyanI8 p = (ZyanI8)count - 1;
            while ((p >= 0) && (idx[p] == slot_count - count + p))
            {
                --p;
            }
            if (p < 0)
            {
                break;
            }
            ++idx[p];
            for (ZyanU8 i = (ZyanU8)(p + 1); i < count; ++i)
            {
                idx[i] = (ZyanU8)(idx[i - 1] + 1);
            }
        }
    }

    if (status == ZYDIS_STATUS_WATCHPLAN_INFEASIBLE)
    {
        CHECK(!found);
        return;
    }
    CHECK(found);
    if (!found)
    {
        return;
    }
    CHECK(plan.noise_count == best_noise);
    CHECK(plan.slot_count == best_count);
    CHECK(plan.total_bytes == best_bytes);
    for (ZyanU8 s = 0; s < best_count && s < plan.slot_count; ++s)
    {
        CHECK(plan.slots[s].address == best[s].address);
        CHECK(plan.slots[s].length == best[s].length);
        CHECK(plan.slots[s].trigger == best[s].trigger);
    }
    if (ZYAN_SUCCESS(status))
    {
        check_eval_consistency(&plan, records, record_count, targets, target_count);
    }
}

/* ============================================================================================== */
/* Randomized small-scale cross-check                                                             */
/* ============================================================================================== */

static ZyanU64 g_rng_state;

static ZyanU32 rng_next(void)
{
    g_rng_state = g_rng_state * 6364136223846793005ull + 1442695040888963407ull;
    return (ZyanU32)(g_rng_state >> 33);
}

static void test_brute_force_random(void)
{
    static const struct
    {
        const ZyanU8* code;
        ZyanUSize length;
    } pool[] = {
        { I_MOV_EBX_EAX, sizeof(I_MOV_EBX_EAX) },
        { I_MOV_EAX_EBX, sizeof(I_MOV_EAX_EBX) },
        { I_MOVB_EBX_AL, sizeof(I_MOVB_EBX_AL) },
        { I_MOVW_EBX_AX, sizeof(I_MOVW_EBX_AX) },
        { I_MOVQ_EBX_RAX, sizeof(I_MOVQ_EBX_RAX) },
        { I_MOVQ_RAX_EBX, sizeof(I_MOVQ_RAX_EBX) },
        { I_ADD_EBX_EAX, sizeof(I_ADD_EBX_EAX) },
        { I_XCHG_EBX_EAX, sizeof(I_XCHG_EBX_EAX) },
        { I_CMP_EBX_EAX, sizeof(I_CMP_EBX_EAX) },
        { I_LEA_RAX_EBX8, sizeof(I_LEA_RAX_EBX8) },
        { I_NOP, sizeof(I_NOP) },
        { I_MOV_EBX8_EAX, sizeof(I_MOV_EBX8_EAX) },
    };

    g_rng_state = 0x5DEECE66Dull;
    for (ZyanU32 iter = 0; iter < 400; ++iter)
    {
        ZydisWatchRecord records[8];
        const ZyanUSize record_count = rng_next() % 7;
        for (ZyanUSize r = 0; r < record_count; ++r)
        {
            const ZyanU32 p = rng_next() % (sizeof(pool) / sizeof(pool[0]));
            records[r] = make_record(pool[p].code, pool[p].length, 0,
                0x1000 + rng_next() % 0x18);
        }
        ZydisWatchTarget targets[3];
        const ZyanUSize target_count = 1 + rng_next() % 3;
        for (ZyanUSize t = 0; t < target_count; ++t)
        {
            targets[t].address = 0x1000 + rng_next() % 0x18;
            targets[t].length = 1 + rng_next() % 3;
            targets[t].access = (ZydisWatchAccess)(1 + rng_next() % 3);
        }
        const ZyanU8 max_slots = (ZyanU8)(1 + rng_next() % 4);
        bf_cross_check(records, record_count, targets, target_count, max_slots);
    }
}

/* Directed brute-force cases that specifically stress the tricky semantics. */
static void test_brute_force_directed(void)
{
    /* Duplicate addresses and read-modify-write. */
    {
        const ZydisWatchRecord records[] = {
            make_record(I_ADD_EBX_EAX, sizeof(I_ADD_EBX_EAX), 0, 0x1004),
            make_record(I_ADD_EBX_EAX, sizeof(I_ADD_EBX_EAX), 0, 0x1004),
            make_record(I_MOVB_EBX_AL, sizeof(I_MOVB_EBX_AL), 0, 0x1006),
            make_record(I_MOV_EAX_EBX, sizeof(I_MOV_EAX_EBX), 0, 0x1000),
        };
        const ZydisWatchTarget targets[] = {
            { 0x1004, 2, ZYDIS_WATCH_ACCESS_READWRITE },
            { 0x1008, 1, ZYDIS_WATCH_ACCESS_WRITE },
        };
        bf_cross_check(records, 4, targets, 2, 2);
        bf_cross_check(records, 4, targets, 2, 4);
    }
    /* Boundary crossing plus multi-slot hit. */
    {
        const ZydisWatchRecord records[] = {
            make_record(I_MOVQ_EBX_RAX, sizeof(I_MOVQ_EBX_RAX), 0, 0x0FFC),
            make_record(I_MOV_EBX_EAX, sizeof(I_MOV_EBX_EAX), 0, 0x1002),
        };
        const ZydisWatchTarget targets[] = {
            { 0x1007, 2, ZYDIS_WATCH_ACCESS_READ },
        };
        bf_cross_check(records, 2, targets, 1, 4);
    }
    /* RIP-relative and 32-bit wrap. */
    {
        ZydisWatchRecord wrap =
            make_record(I_MOV32_EAX_ECX, sizeof(I_MOV32_EAX_ECX), 0, 0);
        wrap.gpr[ZYDIS_WATCHPLAN_GPR_RAX] = 0xFFFFFFFFull;
        const ZydisWatchRecord records[] = {
            make_record(I_MOV_RIP_RAX, sizeof(I_MOV_RIP_RAX), 0x3000, 0),
            wrap,
        };
        const ZydisWatchTarget targets[] = {
            { 0x3017, 4, ZYDIS_WATCH_ACCESS_READ },
            { 0xFFFFFFFFull, 1, ZYDIS_WATCH_ACCESS_WRITE },
        };
        bf_cross_check(records, 2, targets, 2, 4);
    }
}

/* ============================================================================================== */

int main(void)
{
    test_basic_write();
    test_read_needs_readwrite_trigger();
    test_adjacent_fields_merge();
    test_noise_tradeoff();
    test_duplicate_records_count_distinctly();
    test_read_modify_write();
    test_crossing_alignment_boundary();
    test_single_record_hitting_two_slots_counts_once();
    test_rip_relative();
    test_address_width_32_wrap();
    test_unsupported_records();
    test_overflow();
    test_infeasible();
    test_invalid_arguments();
    test_lea_and_nop_have_no_access();
    test_sib_and_indexed_addressing();
    test_overlapping_targets_merge_classes();
    test_brute_force_directed();
    test_brute_force_random();

    printf("WatchPlanTest: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
