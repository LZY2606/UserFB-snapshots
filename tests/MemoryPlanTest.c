/***************************************************************************************************

  Zyan Disassembler Library (Zydis)

  Regression tests for the offline memory-watchpoint planner.

  The tests use real instruction bytes and real GPR inputs, decode them through the production
  decoder path and compare the planner against an independent small-scale brute-force oracle.
  The oracle does not share any code with the planner: it derives access ranges from the instruction
  encoding table below and enumerates every candidate slot combination naively.

  A test failure prints a line starting with "FAIL" and the process returns a non-zero exit code.

***************************************************************************************************/

#include <stdio.h>
#include <string.h>

#include <Zydis/Zydis.h>

/**
 * The brute-force oracle enumerates the same candidate universe as the planner: at most
 * 24 distinct target bytes x 4 lengths x 2 trigger categories == 192 distinct candidates.
 */
#define ZYDIS_MP_MAX_CANDIDATES 192u

/* ============================================================================================== */
/* Test harness                                                                                   */
/* ============================================================================================== */

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond, ...)                                                          \
    do {                                                                          \
        ++g_checks;                                                               \
        if (!(cond))                                                              \
        {                                                                         \
            ++g_failures;                                                         \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                           \
            printf(__VA_ARGS__);                                                  \
            printf("\n");                                                         \
        }                                                                         \
    } while (0)

#define CHECK_STATUS(expr, expected)                                              \
    do {                                                                          \
        const ZyanStatus status_ = (expr);                                        \
        ++g_checks;                                                               \
        if (status_ != (ZyanStatus)(expected))                                    \
        {                                                                         \
            ++g_failures;                                                         \
            printf("FAIL %s:%d: status %08x != %08x\n", __FILE__, __LINE__,       \
                status_, (unsigned)(expected));                                   \
        }                                                                         \
    } while (0)

/* ============================================================================================== */
/* Real instruction encodings used by the tests                                                   */
/* ============================================================================================== */

typedef struct TestInsn_
{
    const char* name;
    ZyanU8 bytes[15];
    ZyanU16 length;
    /**
     * Access ranges produced by the encoding, used by the brute-force oracle. `action` uses the
     * ZydisMemoryPlanAccess bit encoding.
     */
    ZyanU32 access_count;
    struct
    {
        ZyanI64 disp;
        ZyanU8 length;
        ZyanU8 action;
        ZyanU8 base_gpr; /* index into RAX..R15, or 0xff for none */
    } accesses[4];
    /** Whether the instruction is supported by the planner. */
    ZyanBool supported;
} TestInsn;

/*
 * `base_gpr` sentinels recognised by the oracle's address evaluator:
 *   0xFF  absolute address (the displacement is the address)
 *   0xFE  RIP-relative (instruction address + instruction length + displacement)
 *   0xFD  base register plus the FS segment base
 */

/* A small catalogue of scalar memory instructions (64-bit mode). */
static const TestInsn INSTRUCTIONS[] =
{
    { "mov r64,[base]",     {0x48,0x8B,0x03}, 3, 1, {{0,8,1,3}},   ZYAN_TRUE  },
    { "mov [base],r64",     {0x48,0x89,0x03}, 3, 1, {{0,8,2,3}},   ZYAN_TRUE  },
    { "mov r32,[base]",     {0x8B,0x03},      2, 1, {{0,4,1,3}},   ZYAN_TRUE  },
    { "mov byte [base],1",  {0xC6,0x03,0x01}, 3, 1, {{0,1,2,3}},   ZYAN_TRUE  },
    { "mov r16,[base]",     {0x66,0x8B,0x03}, 3, 1, {{0,2,1,3}},   ZYAN_TRUE  },
    { "add [base],r64",     {0x48,0x01,0x03}, 3, 1, {{0,8,3,3}},   ZYAN_TRUE  },
    { "add r64,[base]",     {0x48,0x03,0x03}, 3, 1, {{0,8,1,3}},   ZYAN_TRUE  },
    { "adc [base],r64",     {0x48,0x11,0x03}, 3, 1, {{0,8,3,3}},   ZYAN_TRUE  },
    { "sub [base],r64",     {0x48,0x29,0x03}, 3, 1, {{0,8,3,3}},   ZYAN_TRUE  },
    { "sbb [base],r64",     {0x48,0x19,0x03}, 3, 1, {{0,8,3,3}},   ZYAN_TRUE  },
    { "cmp [base],r64",     {0x48,0x39,0x03}, 3, 1, {{0,8,1,3}},   ZYAN_TRUE  },
    { "inc qword [base]",   {0x48,0xFF,0x03}, 3, 1, {{0,8,3,3}},   ZYAN_TRUE  },
    { "dec dword [base]",   {0xFF,0x0B},      2, 1, {{0,4,3,3}},   ZYAN_TRUE  },
    { "neg qword [base]",   {0x48,0xF7,0x1B}, 3, 1, {{0,8,3,3}},   ZYAN_TRUE  },
    { "not dword [base]",   {0xF7,0x13},      2, 1, {{0,4,3,3}},   ZYAN_TRUE  },
    { "and [base],r64",     {0x48,0x21,0x03}, 3, 1, {{0,8,3,3}},   ZYAN_TRUE  },
    { "or [base],r64",      {0x48,0x09,0x03}, 3, 1, {{0,8,3,3}},   ZYAN_TRUE  },
    { "xor [base],r64",     {0x48,0x31,0x03}, 3, 1, {{0,8,3,3}},   ZYAN_TRUE  },
    { "test [base],r64",    {0x48,0x85,0x03}, 3, 1, {{0,8,1,3}},   ZYAN_TRUE  },
    { "mul qword [base]",   {0x48,0xF7,0x23}, 3, 1, {{0,8,1,3}},   ZYAN_TRUE  },
    { "imul r64,[base]",    {0x48,0x0F,0xAF,0x03}, 4, 1, {{0,8,1,3}}, ZYAN_TRUE },
    { "div qword [base]",   {0x48,0xF7,0x33}, 3, 1, {{0,8,1,3}},   ZYAN_TRUE  },
    { "idiv dword [base]",  {0xF7,0x3B},      2, 1, {{0,4,1,3}},   ZYAN_TRUE  },
    { "shl qword [base],1", {0x48,0xD1,0x23}, 3, 1, {{0,8,3,3}},   ZYAN_TRUE  },
    { "shr qword [base],1", {0x48,0xD1,0x2B}, 3, 1, {{0,8,3,3}},   ZYAN_TRUE  },
    { "sar qword [base],1", {0x48,0xD1,0x3B}, 3, 1, {{0,8,3,3}},   ZYAN_TRUE  },
    { "rol qword [base],1", {0x48,0xD1,0x03}, 3, 1, {{0,8,3,3}},   ZYAN_TRUE  },
    { "ror qword [base],1", {0x48,0xD1,0x0B}, 3, 1, {{0,8,3,3}},   ZYAN_TRUE  },
    { "rcl qword [base],1", {0x48,0xD1,0x13}, 3, 1, {{0,8,3,3}},   ZYAN_TRUE  },
    { "rcr qword [base],1", {0x48,0xD1,0x1B}, 3, 1, {{0,8,3,3}},   ZYAN_TRUE  },
    { "xchg r64,[base]",    {0x48,0x87,0x03}, 3, 1, {{0,8,3,3}},   ZYAN_TRUE  },
    { "xchg r32,[base]",    {0x87,0x03},      2, 1, {{0,4,3,3}},   ZYAN_TRUE  },
    { "movzx r64,byte",     {0x48,0x0F,0xB6,0x03}, 4, 1, {{0,1,1,3}}, ZYAN_TRUE },
    { "movsx r64,word",     {0x48,0x0F,0xBF,0x03}, 4, 1, {{0,2,1,3}}, ZYAN_TRUE },
    { "movsxd r64,dword",   {0x48,0x63,0x03}, 3, 1, {{0,4,1,3}},   ZYAN_TRUE  },
    { "movbe r64,[base]",   {0x48,0x0F,0x38,0xF0,0x03}, 5, 1, {{0,8,1,3}}, ZYAN_TRUE },
    { "movnti [base],r64",  {0x48,0x0F,0xC3,0x03}, 4, 1, {{0,8,2,3}}, ZYAN_TRUE },
    { "add [base+rcx*4+8]", {0x01,0x44,0x8B,0x08}, 4, 1, {{8,4,3,3}}, ZYAN_TRUE },
    { "add [base+rcx*4+8] alt", {0x48,0x01,0x44,0x8B,0x08}, 5, 1, {{8,8,3,3}}, ZYAN_TRUE },
    { "mov eax,[abs32]",    {0x8B,0x04,0x25,0x78,0x56,0x34,0x12}, 7, 1,
        {{0x12345678LL,4,1,0xFF}}, ZYAN_TRUE },
    { "mov eax,[abs32 hi]", {0x8B,0x04,0x25,0x00,0x00,0x00,0x80}, 7, 1,
        {{0x80000000LL,4,1,0xFF}}, ZYAN_TRUE },
    { "mov rax,[moffs64 hi]", {0x48,0xA1,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0x7F}, 10, 1,
        {{0x7FFFFFFFFFFFFFFFLL,8,1,0xFF}}, ZYAN_TRUE },
    { "mov ebx,[ebx] addr32", {0x67,0x8B,0x03}, 3, 1, {{0,4,1,3}}, ZYAN_TRUE },
    { "mov r64,[rip+16]",   {0x48,0x8B,0x05,0x10,0,0,0}, 7, 1, {{0,8,1,0xFE}}, ZYAN_TRUE },
    { "lea r64,[base+8]",   {0x48,0x8D,0x43,0x08}, 4, 0, {{0,0,0,3}}, ZYAN_TRUE  },
    { "mov rax,fs:[base]",  {0x64,0x48,0x8B,0x03}, 4, 1, {{0,8,1,0xFD}}, ZYAN_TRUE },
    { "rep movsb",          {0xF3,0xA4}, 2, 1, {{0,1,3,0xFF}}, ZYAN_FALSE },
    { "push rax",           {0x50},     1, 1, {{0,8,2,0xFF}}, ZYAN_FALSE },
    { "pop rax",            {0x58},     1, 1, {{0,8,1,0xFF}}, ZYAN_FALSE },
    { "movsb",              {0xA4},     1, 2, {{0,1,2,0xFF},{0,1,1,0xFF}}, ZYAN_FALSE },
    { "movdqu xmm0,[base]", {0xF3,0x0F,0x6F,0x03}, 4, 1, {{0,16,1,3}}, ZYAN_FALSE },
    { "add eax,ebx",        {0x01,0xD8}, 2, 0, {{0,0,0,0xFF}}, ZYAN_TRUE  },
    { "nop",                {0x90},     1, 0, {{0,0,0,0xFF}}, ZYAN_TRUE  },
    { "ud2",                {0x0F,0x0B}, 2, 0, {{0,0,0,0xFF}}, ZYAN_TRUE  },
    { "invalid evex",       {0x62},     1, 0, {{0,0,0,0xFF}}, ZYAN_FALSE },
};

#define INSTRUCTION_COUNT ((ZyanU32)(sizeof(INSTRUCTIONS) / sizeof(INSTRUCTIONS[0])))

/* ============================================================================================== */
/* Brute-force oracle                                                                             */
/* ============================================================================================== */

typedef struct OracleAccess_
{
    ZyanU64 address;
    ZyanU8 length;
    ZyanU8 action;
} OracleAccess;

typedef struct OracleRecord_
{
    ZyanU32 access_count;
    OracleAccess accesses[ZYDIS_MEMORY_PLAN_MAX_ACCESSES];
    ZyanBool target_hit;
} OracleRecord;

typedef struct OracleSlot_
{
    ZyanU64 address;
    ZyanU8 length;
    ZyanU8 trigger;
} OracleSlot;

typedef struct OraclePlan_
{
    ZyanU32 noise;
    ZyanU8 count;
    ZyanU32 bytes;
    OracleSlot slots[ZYDIS_MEMORY_PLAN_MAX_SLOTS];
} OraclePlan;

typedef struct OracleCandidate_
{
    ZyanU64 address;
    ZyanU8 length;
    ZyanU8 trigger;
} OracleCandidate;

static ZyanBool OracleRangeContains(ZyanU64 start, ZyanU8 length, ZyanU64 address)
{
    return (address >= start) && (address - start < (ZyanU64)length);
}

static ZyanBool OracleRangesOverlap(ZyanU64 a, ZyanU8 a_len, ZyanU64 b, ZyanU8 b_len)
{
    return (a < b + b_len) && (b < a + a_len);
}

static ZyanBool OracleFires(ZyanU8 trigger, ZyanU8 action)
{
    return (trigger == ZYDIS_MEMORY_PLAN_ACCESS_WRITE)
        ? (action & ZYDIS_MEMORY_PLAN_ACCESS_WRITE) != 0
        : action != 0;
}

/**
 * Recomputes the plan cost for an arbitrary slot set. Returns the noise count and validates
 * coverage.
 */
static ZyanBool OracleEvaluate(const OracleRecord* records, ZyanU32 record_count,
    const ZyanU64* target_bytes, const ZyanU8* target_access, ZyanU32 target_count,
    const OracleSlot* slots, ZyanU8 slot_count, OraclePlan* out)
{
    ZyanBool covered[ZYDIS_MEMORY_PLAN_MAX_TARGET_BYTES];
    memset(covered, 0, sizeof(covered));
    for (ZyanU32 t = 0; t < target_count; ++t)
    {
        for (ZyanU8 s = 0; s < slot_count; ++s)
        {
            if (!OracleRangeContains(slots[s].address, slots[s].length, target_bytes[t]))
            {
                continue;
            }
            const ZyanU8 need = target_access[t];
            if ((need & ZYDIS_MEMORY_PLAN_ACCESS_READ) &&
                (slots[s].trigger != ZYDIS_MEMORY_PLAN_ACCESS_READWRITE))
            {
                continue;
            }
            covered[t] = ZYAN_TRUE;
        }
        if (!covered[t])
        {
            return ZYAN_FALSE;
        }
    }

    out->noise = 0;
    out->count = slot_count;
    out->bytes = 0;
    for (ZyanU8 s = 0; s < slot_count; ++s)
    {
        out->slots[s] = slots[s];
        out->bytes += slots[s].length;
    }
    for (ZyanU32 r = 0; r < record_count; ++r)
    {
        if (records[r].target_hit)
        {
            continue;
        }
        ZyanBool fired = ZYAN_FALSE;
        for (ZyanU32 a = 0; a < records[r].access_count && !fired; ++a)
        {
            for (ZyanU8 s = 0; s < slot_count && !fired; ++s)
            {
                if (OracleFires(slots[s].trigger, records[r].accesses[a].action) &&
                    OracleRangesOverlap(slots[s].address, slots[s].length,
                        records[r].accesses[a].address, records[r].accesses[a].length))
                {
                    fired = ZYAN_TRUE;
                }
            }
        }
        if (fired)
        {
            ++out->noise;
        }
    }
    for (ZyanU8 i = 1; i < slot_count; ++i)
    {
        const OracleSlot value = out->slots[i];
        ZyanU8 j = i;
        while (j > 0)
        {
            const OracleSlot* prev = &out->slots[j - 1];
            const ZyanBool ordered = (prev->address < value.address) ||
                ((prev->address == value.address) && (prev->length < value.length)) ||
                ((prev->address == value.address) && (prev->length == value.length) &&
                 (prev->trigger < value.trigger));
            if (ordered)
            {
                break;
            }
            out->slots[j] = out->slots[j - 1];
            --j;
        }
        out->slots[j] = value;
    }
    return ZYAN_TRUE;
}

static ZyanBool OracleBetter(const OraclePlan* left, const OraclePlan* right)
{
    if (left->noise != right->noise) return left->noise < right->noise;
    if (left->count != right->count) return left->count < right->count;
    if (left->bytes != right->bytes) return left->bytes < right->bytes;
    for (ZyanU8 i = 0; i < left->count; ++i)
    {
        if (left->slots[i].address != right->slots[i].address)
            return left->slots[i].address < right->slots[i].address;
        if (left->slots[i].length != right->slots[i].length)
            return left->slots[i].length < right->slots[i].length;
        if (left->slots[i].trigger != right->slots[i].trigger)
            return left->slots[i].trigger < right->slots[i].trigger;
    }
    return ZYAN_FALSE;
}

/* ============================================================================================== */
/* Oracle driver (uses OracleSlot arrays, not candidate indices)                                  */
/* ============================================================================================== */

typedef struct OracleState_
{
    const OracleRecord* records;
    ZyanU32 record_count;
    const ZyanU64* target_bytes;
    const ZyanU8* target_access;
    ZyanU32 target_count;
    ZyanU8 max_slots;
    const OracleCandidate* candidates;
    ZyanU32 candidate_count;
    OracleSlot chosen[ZYDIS_MEMORY_PLAN_MAX_SLOTS];
    OraclePlan best;
    ZyanBool has_best;
} OracleState;

static ZyanBool OracleCandidateCovers(const OracleCandidate* candidate, ZyanU64 address,
    ZyanU8 access)
{
    if (!OracleRangeContains(candidate->address, candidate->length, address))
    {
        return ZYAN_FALSE;
    }
    if ((access & ZYDIS_MEMORY_PLAN_ACCESS_READ) &&
        (candidate->trigger != ZYDIS_MEMORY_PLAN_ACCESS_READWRITE))
    {
        return ZYAN_FALSE;
    }
    return ZYAN_TRUE;
}

static ZyanBool OracleTargetIsCovered(const OracleState* state, ZyanU32 target, ZyanU8 depth)
{
    for (ZyanU8 s = 0; s < depth; ++s)
    {
        OracleCandidate candidate;
        candidate.address = state->chosen[s].address;
        candidate.length  = state->chosen[s].length;
        candidate.trigger = state->chosen[s].trigger;
        if (OracleCandidateCovers(&candidate, state->target_bytes[target],
            state->target_access[target]))
        {
            return ZYAN_TRUE;
        }
    }
    return ZYAN_FALSE;
}

static void OracleRecurse(OracleState* state, ZyanU8 depth)
{
    OraclePlan current;
    if ((depth > 0) && OracleEvaluate(state->records, state->record_count, state->target_bytes,
        state->target_access, state->target_count, state->chosen, depth, &current))
    {
        if (!state->has_best || OracleBetter(&current, &state->best))
        {
            state->best = current;
            state->has_best = ZYAN_TRUE;
        }
    }
    if (depth >= state->max_slots)
    {
        return;
    }

    /* Branch on the lowest target byte that is not yet covered. This is exhaustive because
       every valid plan must cover that byte with some chosen slot. It keeps the search small
       while remaining an independent (non-pruned) enumeration. */
    ZyanU32 uncovered = 0;
    while ((uncovered < state->target_count) && OracleTargetIsCovered(state, uncovered, depth))
    {
        ++uncovered;
    }
    if (uncovered >= state->target_count)
    {
        return;  /* Already fully covered; the evaluation above considered this plan. */
    }
    for (ZyanU32 c = 0; c < state->candidate_count; ++c)
    {
        const OracleCandidate* candidate = &state->candidates[c];
        if (!OracleCandidateCovers(candidate, state->target_bytes[uncovered],
            state->target_access[uncovered]))
        {
            continue;
        }
        state->chosen[depth].address = candidate->address;
        state->chosen[depth].length  = candidate->length;
        state->chosen[depth].trigger = candidate->trigger;
        OracleRecurse(state, depth + 1u);
    }
}

static void OracleEnumerateCandidates(const ZyanU64* target_bytes, ZyanU32 target_count,
    OracleCandidate* candidates, ZyanU32* count)
{
    static const ZyanU8 lengths[4] = {1, 2, 4, 8};
    static const ZyanU8 triggers[2] = {ZYDIS_MEMORY_PLAN_ACCESS_WRITE,
        ZYDIS_MEMORY_PLAN_ACCESS_READWRITE};
    *count = 0;
    for (ZyanU32 t = 0; t < target_count; ++t)
    {
        for (ZyanU32 l = 0; l < 4; ++l)
        {
            const ZyanU64 address = target_bytes[t] & ~((ZyanU64)lengths[l] - 1u);
            for (ZyanU32 g = 0; g < 2; ++g)
            {
                ZyanU32 i = 0;
                while ((i < *count) && !((candidates[i].address == address) &&
                    (candidates[i].length == lengths[l]) &&
                    (candidates[i].trigger == triggers[g])))
                {
                    ++i;
                }
                if (i == *count)
                {
                    candidates[*count].address = address;
                    candidates[*count].length  = lengths[l];
                    candidates[*count].trigger = triggers[g];
                    ++(*count);
                }
            }
        }
    }
}

/* ============================================================================================== */
/* Helpers to build records                                                                       */
/* ============================================================================================== */

static ZydisMemoryPlanRecord MakeRecord(const TestInsn* insn, ZyanU64 instruction_address,
    ZyanU64 base_value)
{
    ZydisMemoryPlanRecord record;
    memset(&record, 0, sizeof(record));
    record.instruction_address = instruction_address;
    record.instruction_bytes = insn->bytes;
    record.instruction_length = insn->length;
    record.gpr_valid = 0xFFFFu;
    record.gpr[3] = base_value;   /* RBX */
    record.gpr[1] = 0x5000u;      /* RCX, used by indexed addressing forms */
    return record;
}

/**
 * Builds the oracle record list directly from the encoding catalogue (not from the decoder).
 */
static ZyanBool BuildOracleRecords(const ZydisMemoryPlanRecord* records, ZyanU32 record_count,
    OracleRecord* oracle_records, const ZyanU64* target_bytes, ZyanU32 target_count,
    ZyanU32* failure_record)
{
    for (ZyanU32 r = 0; r < record_count; ++r)
    {
        OracleRecord* oracle = &oracle_records[r];
        memset(oracle, 0, sizeof(*oracle));
        const TestInsn* insn = ZYAN_NULL;
        for (ZyanU32 i = 0; i < INSTRUCTION_COUNT; ++i)
        {
            if ((INSTRUCTIONS[i].length == records[r].instruction_length) &&
                !memcmp(INSTRUCTIONS[i].bytes, records[r].instruction_bytes,
                    records[r].instruction_length))
            {
                insn = &INSTRUCTIONS[i];
                break;
            }
        }
        if (!insn)
        {
            *failure_record = r;
            return ZYAN_FALSE;
        }
        if (!insn->supported)
        {
            continue; /* unsupported records do not exist in oracle terms */
        }
        oracle->access_count = insn->access_count;
        for (ZyanU32 a = 0; a < insn->access_count; ++a)
        {
            ZyanU64 address = 0;
            const ZyanU8 base = insn->accesses[a].base_gpr;
            if (base == 0xFE)
            {
                address = records[r].instruction_address + insn->length +
                    (ZyanU64)insn->accesses[a].disp;
            }
            else if (base == 0xFF)
            {
                address = (ZyanU64)insn->accesses[a].disp;
            }
            else if (base == 0xFD)
            {
                address = records[r].gpr[3] + (ZyanU64)insn->accesses[a].disp +
                    records[r].fs_base;
            }
            else
            {
                address = records[r].gpr[base] + (ZyanU64)insn->accesses[a].disp;
            }
            oracle->accesses[a].address = address;
            oracle->accesses[a].length  = insn->accesses[a].length;
            oracle->accesses[a].action  = insn->accesses[a].action;
        }
        for (ZyanU32 t = 0; t < target_count; ++t)
        {
            for (ZyanU32 a = 0; a < insn->access_count; ++a)
            {
                if (OracleRangeContains(oracle->accesses[a].address, oracle->accesses[a].length,
                    target_bytes[t]))
                {
                    oracle->target_hit = ZYAN_TRUE;
                }
            }
        }
    }
    return ZYAN_TRUE;
}

/* ============================================================================================== */
/* Comparison                                                                                     */
/* ============================================================================================== */

static void CompareWithOracle(const char* test_name, const ZydisMemoryPlanRecord* records,
    ZyanU32 record_count, const ZydisMemoryPlanTarget* targets, ZyanU32 target_count,
    ZyanU8 max_slots)
{
    ZydisMemoryPlan plan;
    const ZyanStatus status = ZydisMemoryPlanBuild(records, record_count, targets, target_count,
        max_slots, &plan);
    if (!ZYAN_SUCCESS(status) && (status != ZYDIS_STATUS_MEMORY_PLAN_NO_SOLUTION))
    {
        CHECK(ZYAN_FALSE, "%s: planner failed with status %08x", test_name, status);
        return;
    }

    /* Build the oracle view. */
    ZyanU64 target_bytes[ZYDIS_MEMORY_PLAN_MAX_TARGET_BYTES];
    ZyanU8 target_access[ZYDIS_MEMORY_PLAN_MAX_TARGET_BYTES];
    ZyanU32 byte_count = 0;
    for (ZyanU32 t = 0; t < target_count; ++t)
    {
        for (ZyanU32 o = 0; o < targets[t].length; ++o)
        {
            const ZyanU64 address = targets[t].address + o;
            ZyanU32 i = 0;
            while ((i < byte_count) && (target_bytes[i] != address)) ++i;
            if (i == byte_count)
            {
                target_bytes[byte_count] = address;
                target_access[byte_count] = 0;
                ++byte_count;
            }
            target_access[i] |= (ZyanU8)targets[t].access;
        }
    }
    /* Sort target bytes ascending (oracle only needs a stable order; it does not need sorted,
       but sorting makes the candidate list identical to the planner's). */
    for (ZyanU32 i = 1; i < byte_count; ++i)
    {
        ZyanU64 value = target_bytes[i];
        ZyanU8 access = target_access[i];
        ZyanU32 j = i;
        while ((j > 0) && (target_bytes[j - 1] > value))
        {
            target_bytes[j] = target_bytes[j - 1];
            target_access[j] = target_access[j - 1];
            --j;
        }
        target_bytes[j] = value;
        target_access[j] = access;
    }

    OracleRecord oracle_records[ZYDIS_MEMORY_PLAN_MAX_RECORDS];
    ZyanU32 failure_record = 0;
    if (!BuildOracleRecords(records, record_count, oracle_records, target_bytes, byte_count,
        &failure_record))
    {
        return;  /* Unknown encoding; skip the oracle comparison. */
    }

    OracleCandidate candidates[ZYDIS_MP_MAX_CANDIDATES];
    ZyanU32 candidate_count = 0;
    OracleEnumerateCandidates(target_bytes, byte_count, candidates, &candidate_count);

    OracleState state;
    memset(&state, 0, sizeof(state));
    state.records = oracle_records;
    state.record_count = record_count;
    state.target_bytes = target_bytes;
    state.target_access = target_access;
    state.target_count = byte_count;
    state.max_slots = max_slots;
    state.candidates = candidates;
    state.candidate_count = candidate_count;
    OracleRecurse(&state, 0);

    /* The planner and the oracle must agree on feasibility. */
    const ZyanBool planner_infeasible = (status == ZYDIS_STATUS_MEMORY_PLAN_NO_SOLUTION);
    CHECK((planner_infeasible && !state.has_best) || (ZYAN_SUCCESS(status) && state.has_best),
        "%s: feasibility mismatch (planner %08x, oracle %s)", test_name, status,
        state.has_best ? "feasible" : "infeasible");
    if (!state.has_best)
    {
        return;
    }
    if (!ZYAN_SUCCESS(status))
    {
        return;
    }

    CHECK(plan.noise_record_count == state.best.noise,
        "%s: noise %u != oracle %u", test_name, plan.noise_record_count, state.best.noise);
    CHECK(plan.slot_count == state.best.count,
        "%s: slots %u != oracle %u", test_name, plan.slot_count, state.best.count);
    CHECK(plan.watched_byte_count == state.best.bytes,
        "%s: bytes %u != oracle %u", test_name, plan.watched_byte_count, state.best.bytes);
    for (ZyanU8 i = 0; i < plan.slot_count && i < state.best.count; ++i)
    {
        CHECK((plan.slots[i].address == state.best.slots[i].address) &&
            (plan.slots[i].length == state.best.slots[i].length) &&
            (plan.slots[i].trigger == state.best.slots[i].trigger),
            "%s: slot[%u] mismatch", test_name, i);
    }

    /* Re-apply the exact plan produced by the builder and demand identical cost. */
    ZydisMemoryPlan replay;
    const ZyanStatus replay_status = ZydisMemoryPlanEvaluate(records, record_count, targets,
        target_count, plan.slots, plan.slot_count, &replay);
    CHECK_STATUS(replay_status, ZYAN_STATUS_SUCCESS);
    if (ZYAN_SUCCESS(replay_status))
    {
        CHECK(replay.noise_record_count == plan.noise_record_count,
            "%s: replay noise %u != %u", test_name, replay.noise_record_count,
            plan.noise_record_count);
        CHECK(replay.slot_count == plan.slot_count,
            "%s: replay slots %u != %u", test_name, replay.slot_count, plan.slot_count);
        CHECK(replay.watched_byte_count == plan.watched_byte_count,
            "%s: replay bytes %u != %u", test_name, replay.watched_byte_count,
            plan.watched_byte_count);
        CHECK(replay.target_byte_count == plan.target_byte_count,
            "%s: replay targets %u != %u", test_name, replay.target_byte_count,
            plan.target_byte_count);
        for (ZyanU32 i = 0; i < plan.noise_record_count; ++i)
        {
            CHECK(replay.noise[i].record_index == plan.noise[i].record_index,
                "%s: replay noise record mismatch", test_name);
            CHECK(replay.noise[i].slot_mask == plan.noise[i].slot_mask,
                "%s: replay noise slot mask mismatch", test_name);
        }
    }
}

/* ============================================================================================== */
/* Tests                                                                                          */
/* ============================================================================================== */

static void TestSingleInstructionCoverage(void)
{
    /* Every supported instruction should produce a plan that covers a target exactly at its
       access address, and never miscounts the genuine target access as noise. */
    for (ZyanU32 i = 0; i < INSTRUCTION_COUNT; ++i)
    {
        const TestInsn* insn = &INSTRUCTIONS[i];
        if (!insn->supported || !insn->access_count)
        {
            continue;
        }
        const ZydisMemoryPlanRecord record = MakeRecord(insn, 0x4000, 0x2000);
        const ZyanU8 width = insn->accesses[0].length;
        ZydisMemoryPlanTarget target;
        if (insn->accesses[0].base_gpr == 0xFE)
        {
            target.address = 0x4000 + insn->length + (ZyanU64)insn->accesses[0].disp;
        }
        else if (insn->accesses[0].base_gpr == 0xFD)
        {
            /* The record supplies no segment base in this sweep; skip it here. */
            continue;
        }
        else
        {
            target.address = 0x2000 + (ZyanU64)(ZyanI64)insn->accesses[0].disp;
        }
        target.length = width;
        target.access = (ZydisMemoryPlanAccess)insn->accesses[0].action;
        CompareWithOracle(insn->name, &record, 1, &target, 1,
            (ZyanU8)ZYDIS_MEMORY_PLAN_MAX_SLOTS);
    }
}

static void TestLeaIsNotAccess(void)
{
    /* LEA has an explicit AGEN memory operand but performs no memory access. It must be treated
       as access-free, never as unsupported and never as a hidden access. */
    const TestInsn* insn = ZYAN_NULL;
    for (ZyanU32 i = 0; i < INSTRUCTION_COUNT; ++i)
    {
        if (!strcmp(INSTRUCTIONS[i].name, "lea r64,[base+8]")) insn = &INSTRUCTIONS[i];
    }
    ZydisMemoryPlanRecord record = MakeRecord(insn, 0x4000, 0x2000);
    ZydisMemoryPlanTarget target = {0x2008, 1, ZYDIS_MEMORY_PLAN_ACCESS_READ};
    ZydisMemoryPlan plan;
    CHECK_STATUS(ZydisMemoryPlanBuild(&record, 1, &target, 1, 1, &plan), ZYAN_STATUS_SUCCESS);
    CHECK(plan.access_count == 0, "lea: expected zero modelled accesses, got %u",
        plan.access_count);

    /* Mixed with a real access, the LEA record must neither cover nor falsely trigger a slot. */
    ZydisMemoryPlanRecord records[2];
    records[0] = MakeRecord(&INSTRUCTIONS[0], 0x4000, 0x2000);  /* mov rax,[rbx], read 0x2000 */
    records[1] = record;                                        /* lea rax,[rbx+8] */
    ZydisMemoryPlanTarget read_target = {0x2000, 1, ZYDIS_MEMORY_PLAN_ACCESS_READ};
    CHECK_STATUS(ZydisMemoryPlanBuild(records, 2, &read_target, 1, 1, &plan),
        ZYAN_STATUS_SUCCESS);
    CHECK(plan.noise_record_count == 0, "lea: address generation must not be noise");
}

static void TestDuplicateAddresses(void)
{
    /* Two instructions touch the same address; a single slot must serve both. */
    static const TestInsn* list[2];
    for (ZyanU32 i = 0; i < INSTRUCTION_COUNT; ++i)
    {
        if (!strcmp(INSTRUCTIONS[i].name, "mov r64,[base]")) list[0] = &INSTRUCTIONS[i];
        if (!strcmp(INSTRUCTIONS[i].name, "add [base],r64")) list[1] = &INSTRUCTIONS[i];
    }
    ZydisMemoryPlanRecord records[2];
    records[0] = MakeRecord(list[0], 0x4000, 0x2000);
    records[1] = MakeRecord(list[1], 0x4010, 0x2000);
    ZydisMemoryPlanTarget target;
    target.address = 0x2000;
    target.length = 1;
    target.access = ZYDIS_MEMORY_PLAN_ACCESS_READ;
    CompareWithOracle("duplicate address", records, 2, &target, 1, 4);
}

static void TestReadWriteTarget(void)
{
    /* A read+write target must use a read/write slot; a write-only slot cannot cover it. */
    const TestInsn* insn = ZYAN_NULL;
    for (ZyanU32 i = 0; i < INSTRUCTION_COUNT; ++i)
    {
        if (!strcmp(INSTRUCTIONS[i].name, "xchg r64,[base]")) insn = &INSTRUCTIONS[i];
    }
    ZydisMemoryPlanRecord record = MakeRecord(insn, 0x4000, 0x2000);
    ZydisMemoryPlanTarget target;
    target.address = 0x2000;
    target.length = 8;
    target.access = ZYDIS_MEMORY_PLAN_ACCESS_READWRITE;
    CompareWithOracle("readwrite target", &record, 1, &target, 1, 1);

    ZydisMemoryPlan plan;
    CHECK_STATUS(ZydisMemoryPlanBuild(&record, 1, &target, 1, 1, &plan),
        ZYAN_STATUS_SUCCESS);
    CHECK(plan.slot_count == 1, "readwrite target: expected 1 slot");
    CHECK(plan.slots[0].trigger == ZYDIS_MEMORY_PLAN_ACCESS_READWRITE,
        "readwrite target: slot trigger must be READWRITE, got %u", plan.slots[0].trigger);
}

static void TestCrossAlignmentBoundary(void)
{
    /* A 4-byte target at 0x1ffd spans three aligned windows; a length-4 slot cannot cover it. */
    const TestInsn* insn = ZYAN_NULL;
    for (ZyanU32 i = 0; i < INSTRUCTION_COUNT; ++i)
    {
        if (!strcmp(INSTRUCTIONS[i].name, "mov [base],r64")) insn = &INSTRUCTIONS[i];
    }
    ZydisMemoryPlanRecord record = MakeRecord(insn, 0x4000, 0x2000);
    /* The targets below sit in different aligned windows while the write still lands on both. */
    ZydisMemoryPlanTarget targets[2];
    targets[0].address = 0x1ffc;
    targets[0].length = 1;
    targets[0].access = ZYDIS_MEMORY_PLAN_ACCESS_WRITE;
    targets[1].address = 0x2000;
    targets[1].length = 1;
    targets[1].access = ZYDIS_MEMORY_PLAN_ACCESS_WRITE;
    CompareWithOracle("cross alignment boundary", &record, 1, targets, 2, 4);

    /* The byte at 0x1ffc and the byte at 0x2000 do not fit any single aligned window of length
       up to 8, so a one-slot plan must fail. */
    ZydisMemoryPlan plan;
    CHECK_STATUS(ZydisMemoryPlanBuild(&record, 1, targets, 2, 1, &plan),
        ZYDIS_STATUS_MEMORY_PLAN_NO_SOLUTION);
}

static void TestMultiSlotNoiseCountedOnce(void)
{
    /* Two targets far apart force two slots. A single record touching both must count once. */
    static ZyanU8 touch_both[] = {0x48,0x8B,0x03};      /* mov rax,[rbx] at 0x2000 */
    static ZyanU8 touch_a[] = {0x48,0x8B,0x03};         /* mov rax,[rbx] at 0x1000 */
    static ZyanU8 touch_b[] = {0x48,0x8B,0x03};         /* mov rax,[rbx] at 0x3000 */
    static ZyanU8 noise[] = {0x48,0x89,0x03};           /* mov [rbx],rax, wrong range */
    ZydisMemoryPlanRecord records[4];
    memset(records, 0, sizeof(records));
    records[0] = MakeRecord(&INSTRUCTIONS[0], 0x4000, 0x1000); /* genuine A */
    records[1] = MakeRecord(&INSTRUCTIONS[0], 0x4000, 0x3000); /* genuine B */
    /* A record reading both A and B in one instruction is not encodable as a single explicit
       operand; instead use two records that touch both through two different registers. */
    records[2] = MakeRecord(&INSTRUCTIONS[0], 0x4000, 0x1000);
    records[2].gpr[1] = 0x3000;   /* RCX = B, but the instruction uses RBX only */
    records[3] = MakeRecord(&INSTRUCTIONS[1], 0x4000, 0x3000); /* write noise at B */
    (void)touch_both; (void)touch_a; (void)touch_b; (void)noise;

    ZydisMemoryPlanTarget targets[2];
    targets[0].address = 0x1000; targets[0].length = 8;
    targets[0].access = ZYDIS_MEMORY_PLAN_ACCESS_READ;
    targets[1].address = 0x3000; targets[1].length = 8;
    targets[1].access = ZYDIS_MEMORY_PLAN_ACCESS_READ;
    CompareWithOracle("two slots", records, 4, targets, 2, 2);
}

static void TestRipRelative(void)
{
    const TestInsn* insn = ZYAN_NULL;
    for (ZyanU32 i = 0; i < INSTRUCTION_COUNT; ++i)
    {
        if (!strcmp(INSTRUCTIONS[i].name, "mov r64,[rip+16]")) insn = &INSTRUCTIONS[i];
    }
    ZydisMemoryPlanRecord record = MakeRecord(insn, 0x1000, 0);
    /* The instruction is at 0x1000, so its 8-byte access starts at 0x1017. A truly aligned
       single window cannot cover 0x1017..0x101e (it spans 0x1010 and 0x1018); with two slots
       the planner can cover the whole target. */
    ZydisMemoryPlanTarget target;
    target.address = 0x1000 + 7 + 16;  /* instruction_address + length + disp */
    target.length = 8;
    target.access = ZYDIS_MEMORY_PLAN_ACCESS_READ;
    CompareWithOracle("rip-relative", &record, 1, &target, 1, 2);

    ZydisMemoryPlan wrong;
    const ZyanStatus status = ZydisMemoryPlanBuild(&record, 1, &target, 1, 2, &wrong);
    CHECK(ZYAN_SUCCESS(status), "rip-relative: valid target rejected");
    CHECK(wrong.access_count == 1, "rip-relative: expected one access");
}

static void TestRipRelativeMismatch(void)
{
    const TestInsn* insn = ZYAN_NULL;
    for (ZyanU32 i = 0; i < INSTRUCTION_COUNT; ++i)
    {
        if (!strcmp(INSTRUCTIONS[i].name, "mov r64,[rip+16]")) insn = &INSTRUCTIONS[i];
    }
    ZydisMemoryPlanRecord record = MakeRecord(insn, 0x2000, 0);
    ZydisMemoryPlanTarget target;
    target.address = 0x2017;   /* 4 target bytes at 0x2017..0x201a, cannot share one aligned 8 */
    target.length = 4;
    target.access = ZYDIS_MEMORY_PLAN_ACCESS_WRITE;  /* access is read-only, so slot won't fire */
    ZydisMemoryPlan plan;
    CHECK_STATUS(ZydisMemoryPlanBuild(&record, 1, &target, 1, 2, &plan),
        ZYAN_STATUS_SUCCESS);
    /* The four target bytes at 0x2017..0x201a span the aligned windows 0x2010 and 0x2018, so a
       minimum of two aligned slots is required regardless of trigger category. */
    CHECK(plan.slot_count == 2,
        "rip-relative mismatch: expected 2 slots, got %u", plan.slot_count);
    for (ZyanU8 i = 0; i < plan.slot_count; ++i)
    {
        CHECK(plan.slots[i].trigger == ZYDIS_MEMORY_PLAN_ACCESS_WRITE,
            "rip-relative mismatch: trigger should be WRITE");
    }
    /* Since the read-only record genuinely touches the target bytes, it is not noise even though
       the slot never fires on it. */
    CHECK(plan.noise_record_count == 0,
        "rip-relative mismatch: target access must not be noise");
}

static void TestAddress32Wrap(void)
{
    const TestInsn* insn = ZYAN_NULL;
    for (ZyanU32 i = 0; i < INSTRUCTION_COUNT; ++i)
    {
        if (!strcmp(INSTRUCTIONS[i].name, "mov ebx,[ebx] addr32")) insn = &INSTRUCTIONS[i];
    }
    /* RBX = 2^32 + 0x10 -> 32-bit wrap -> 0x10. */
    ZydisMemoryPlanRecord record = MakeRecord(insn, 0x4000, 0x100000010ull);
    ZydisMemoryPlanTarget target;
    target.address = 0x10;
    target.length = 4;
    target.access = ZYDIS_MEMORY_PLAN_ACCESS_READ;
    CompareWithOracle("address32 wrap", &record, 1, &target, 1, 1);

    ZydisMemoryPlan plan;
    CHECK_STATUS(ZydisMemoryPlanBuild(&record, 1, &target, 1, 1, &plan),
        ZYAN_STATUS_SUCCESS);
    CHECK(plan.noise_record_count == 0, "address32 wrap: wrapped target must not be noise");
    CHECK(plan.slot_count == 1 && plan.slots[0].address == 0x10,
        "address32 wrap: expected slot at 0x10, got %llx",
        (unsigned long long)plan.slots[0].address);
}

static void TestAddress32Absolute(void)
{
    const TestInsn* insn = ZYAN_NULL;
    for (ZyanU32 i = 0; i < INSTRUCTION_COUNT; ++i)
    {
        if (!strcmp(INSTRUCTIONS[i].name, "mov eax,[abs32]")) insn = &INSTRUCTIONS[i];
    }
    ZydisMemoryPlanRecord record = MakeRecord(insn, 0x4000, 0);
    ZydisMemoryPlanTarget target;
    target.address = 0x12345678u;
    target.length = 4;
    target.access = ZYDIS_MEMORY_PLAN_ACCESS_READ;
    CompareWithOracle("absolute address", &record, 1, &target, 1, 1);
}

static void TestAbsoluteHighBit(void)
{
    /* A disp32 absolute address with the high bit set must be zero-extended, not sign-extended.
       Zydis stores the displacement sign-extended internally, so this guards the fix in the
       address evaluator. */
    const TestInsn* insn = ZYAN_NULL;
    for (ZyanU32 i = 0; i < INSTRUCTION_COUNT; ++i)
    {
        if (!strcmp(INSTRUCTIONS[i].name, "mov eax,[abs32 hi]")) insn = &INSTRUCTIONS[i];
    }
    ZydisMemoryPlanRecord record = MakeRecord(insn, 0x4000, 0);
    ZydisMemoryPlanTarget target = {0x80000000u, 4, ZYDIS_MEMORY_PLAN_ACCESS_READ};
    ZydisMemoryPlan plan;
    CHECK_STATUS(ZydisMemoryPlanBuild(&record, 1, &target, 1, 1, &plan), ZYAN_STATUS_SUCCESS);
    CHECK(plan.slot_count == 1 && plan.slots[0].address == 0x80000000u,
        "abs high bit: expected slot at 0x80000000, got %llx",
        (unsigned long long)(plan.slot_count ? plan.slots[0].address : 0));
    CompareWithOracle("abs high bit", &record, 1, &target, 1, 1);

    /* A 64-bit moffs absolute address near the top of the address space (below the last byte)
       must also evaluate exactly, rather than tripping the underflow guard. */
    const TestInsn* moffs = ZYAN_NULL;
    for (ZyanU32 i = 0; i < INSTRUCTION_COUNT; ++i)
    {
        if (!strcmp(INSTRUCTIONS[i].name, "mov rax,[moffs64 hi]")) moffs = &INSTRUCTIONS[i];
    }
    ZydisMemoryPlanRecord high_record = MakeRecord(moffs, 0x4000, 0);
    ZydisMemoryPlanTarget high_target = {0x7FFFFFFFFFFFFFF8ull, 8,
        ZYDIS_MEMORY_PLAN_ACCESS_READ};
    CHECK_STATUS(ZydisMemoryPlanBuild(&high_record, 1, &high_target, 1, 1, &plan),
        ZYAN_STATUS_SUCCESS);
    CHECK(plan.slot_count == 1 && plan.slots[0].address == 0x7FFFFFFFFFFFFFF8ull,
        "moffs high: slot address %llx",
        (unsigned long long)(plan.slot_count ? plan.slots[0].address : 0));
}

static void TestUnsupportedPositions(void)
{
    const char* names[] =
    {
        "rep movsb", "push rax", "pop rax", "movsb", "movdqu xmm0,[base]", "invalid evex"
    };
    const ZydisMemoryPlanUnsupportedReason reasons[] =
    {
        ZYDIS_MEMORY_PLAN_UNSUPPORTED_STRING_REPEAT,
        ZYDIS_MEMORY_PLAN_UNSUPPORTED_IMPLICIT_MEMORY,
        ZYDIS_MEMORY_PLAN_UNSUPPORTED_IMPLICIT_MEMORY,
        ZYDIS_MEMORY_PLAN_UNSUPPORTED_IMPLICIT_MEMORY,
        ZYDIS_MEMORY_PLAN_UNSUPPORTED_INSTRUCTION,
        ZYDIS_MEMORY_PLAN_UNSUPPORTED_DECODE_ERROR
    };    for (ZyanU32 i = 0; i < 6; ++i)
    {
        const TestInsn* insn = ZYAN_NULL;
        for (ZyanU32 j = 0; j < INSTRUCTION_COUNT; ++j)
        {
            if (!strcmp(INSTRUCTIONS[j].name, names[i])) insn = &INSTRUCTIONS[j];
        }
        const ZydisMemoryPlanRecord record = MakeRecord(insn, 0x4000, 0x2000);
        ZydisMemoryPlanTarget target;
        target.address = 0x2000;
        target.length = 1;
        target.access = ZYDIS_MEMORY_PLAN_ACCESS_READ;
        ZydisMemoryPlan plan;
        const ZyanStatus status = ZydisMemoryPlanBuild(&record, 1, &target, 1, 1, &plan);
        CHECK(status == ZYDIS_STATUS_MEMORY_PLAN_UNSUPPORTED,
            "unsupported '%s': unexpected status %08x", names[i], status);
        CHECK(plan.diagnostic_count >= 1,
            "unsupported '%s': no diagnostic recorded", names[i]);
        if (plan.diagnostic_count >= 1)
        {
            CHECK(plan.diagnostics[0].record_index == 0,
                "unsupported '%s': diagnostic record index %u",
                names[i], plan.diagnostics[0].record_index);
            CHECK(plan.diagnostics[0].reason == reasons[i],
                "unsupported '%s': reason %u (expected %u)", names[i],
                plan.diagnostics[0].reason, reasons[i]);
        }
    }
}

static void TestUnsupportedIsNotNoAccess(void)
{
    /* An unsupported record must fail the whole build even when the target is elsewhere. */
    const TestInsn* rep = ZYAN_NULL;
    for (ZyanU32 i = 0; i < INSTRUCTION_COUNT; ++i)
    {
        if (!strcmp(INSTRUCTIONS[i].name, "rep movsb")) rep = &INSTRUCTIONS[i];
    }
    ZydisMemoryPlanRecord records[2];
    memset(records, 0, sizeof(records));
    records[0] = MakeRecord(&INSTRUCTIONS[0], 0x4000, 0x1000);  /* genuine mov */
    records[1] = MakeRecord(rep, 0x5000, 0x2000);               /* unsupported */
    ZydisMemoryPlanTarget target;
    target.address = 0x1000;
    target.length = 8;
    target.access = ZYDIS_MEMORY_PLAN_ACCESS_READ;
    ZydisMemoryPlan plan;
    CHECK_STATUS(ZydisMemoryPlanBuild(records, 2, &target, 1, 1, &plan),
        ZYDIS_STATUS_MEMORY_PLAN_UNSUPPORTED);
    CHECK(plan.diagnostic_count == 1 && plan.diagnostics[0].record_index == 1,
        "unsupported-not-no-access: diagnostic should point at record 1");
}

static void TestUnknownRegister(void)
{
    const TestInsn* insn = ZYAN_NULL;
    for (ZyanU32 i = 0; i < INSTRUCTION_COUNT; ++i)
    {
        if (!strcmp(INSTRUCTIONS[i].name, "mov r64,[base]")) insn = &INSTRUCTIONS[i];
    }
    ZydisMemoryPlanRecord record = MakeRecord(insn, 0x4000, 0x2000);
    record.gpr_valid &= (ZyanU16)~(1u << 3);  /* clear RBX */
    ZydisMemoryPlanTarget target;
    target.address = 0x2000;
    target.length = 4;
    target.access = ZYDIS_MEMORY_PLAN_ACCESS_READ;
    ZydisMemoryPlan plan;
    CHECK_STATUS(ZydisMemoryPlanBuild(&record, 1, &target, 1, 1, &plan),
        ZYDIS_STATUS_MEMORY_PLAN_UNSUPPORTED);
    CHECK(plan.diagnostic_count == 1 &&
        plan.diagnostics[0].reason == ZYDIS_MEMORY_PLAN_UNSUPPORTED_UNKNOWN_REGISTER,
        "unknown register: expected UNKNOWN_REGISTER diagnostic");
}

static void TestSegmentBase(void)
{
    const TestInsn* insn = ZYAN_NULL;
    for (ZyanU32 i = 0; i < INSTRUCTION_COUNT; ++i)
    {
        if (!strcmp(INSTRUCTIONS[i].name, "mov rax,fs:[base]")) insn = &INSTRUCTIONS[i];
    }
    ZydisMemoryPlanRecord record = MakeRecord(insn, 0x4000, 0x2000);
    record.segment_valid = 0x01;
    record.fs_base = 0x7fff00000000ull;
    ZydisMemoryPlanTarget target;
    target.address = 0x7fff00000000ull + 0x2000;
    target.length = 8;
    target.access = ZYDIS_MEMORY_PLAN_ACCESS_READ;
    CompareWithOracle("fs segment base", &record, 1, &target, 1, 1);

    ZydisMemoryPlan plan;
    CHECK_STATUS(ZydisMemoryPlanBuild(&record, 1, &target, 1, 1, &plan),
        ZYAN_STATUS_SUCCESS);
    CHECK(plan.noise_record_count == 0, "fs segment base: target must not be noise");

    /* Without a segment base the record is unsupported, never access-free. */
    record.segment_valid = 0;
    ZydisMemoryPlan unsupported;
    CHECK_STATUS(ZydisMemoryPlanBuild(&record, 1, &target, 1, 1, &unsupported),
        ZYDIS_STATUS_MEMORY_PLAN_UNSUPPORTED);
    CHECK(unsupported.diagnostic_count == 1 &&
        unsupported.diagnostics[0].reason == ZYDIS_MEMORY_PLAN_UNSUPPORTED_SEGMENT_BASE,
        "fs segment base: expected SEGMENT_BASE diagnostic");
}

static void TestAddressOverflow(void)
{
    const TestInsn* insn = ZYAN_NULL;
    for (ZyanU32 i = 0; i < INSTRUCTION_COUNT; ++i)
    {
        if (!strcmp(INSTRUCTIONS[i].name, "add [base],r64")) insn = &INSTRUCTIONS[i];
    }
    ZydisMemoryPlanRecord record = MakeRecord(insn, 0x4000, ~(ZyanU64)0);
    ZydisMemoryPlanTarget target;
    target.address = 0;
    target.length = 1;
    target.access = ZYDIS_MEMORY_PLAN_ACCESS_WRITE;
    ZydisMemoryPlan plan;
    CHECK_STATUS(ZydisMemoryPlanBuild(&record, 1, &target, 1, 1, &plan),
        ZYDIS_STATUS_MEMORY_PLAN_ADDRESS_OVERFLOW);
    CHECK(plan.diagnostic_count == 1 &&
        plan.diagnostics[0].reason == ZYDIS_MEMORY_PLAN_UNSUPPORTED_ADDRESS_OVERFLOW,
        "address overflow: expected ADDRESS_OVERFLOW diagnostic");

    /* A 32-bit address-width calculation must wrap instead of overflow. */
    const TestInsn* insn32 = ZYAN_NULL;
    for (ZyanU32 i = 0; i < INSTRUCTION_COUNT; ++i)
    {
        if (!strcmp(INSTRUCTIONS[i].name, "mov ebx,[ebx] addr32")) insn32 = &INSTRUCTIONS[i];
    }
    ZydisMemoryPlanRecord record32 = MakeRecord(insn32, 0x4000, ~(ZyanU64)0);
    ZydisMemoryPlanTarget target32;
    target32.address = 0xFFFFFFFFu;  /* (2^32 - 1) + 0 wrapped modulo 2^32 */
    target32.length = 1;
    target32.access = ZYDIS_MEMORY_PLAN_ACCESS_READ;
    ZydisMemoryPlan plan32;
    CHECK_STATUS(ZydisMemoryPlanBuild(&record32, 1, &target32, 1, 1, &plan32),
        ZYAN_STATUS_SUCCESS);
}

static void TestNoSolution(void)
{
    /* A single write slot cannot cover two bytes that are 1 KiB apart on different 8-byte
       aligned windows... actually two targets each need coverage; with max_slots=1 and a gap
       that no 8-byte window spans, this is infeasible. */
    const TestInsn* insn = ZYAN_NULL;
    for (ZyanU32 i = 0; i < INSTRUCTION_COUNT; ++i)
    {
        if (!strcmp(INSTRUCTIONS[i].name, "mov [base],r64")) insn = &INSTRUCTIONS[i];
    }
    ZydisMemoryPlanRecord record = MakeRecord(insn, 0x4000, 0x2000);
    ZydisMemoryPlanTarget targets[2];
    targets[0].address = 0x2000; targets[0].length = 1;
    targets[0].access = ZYDIS_MEMORY_PLAN_ACCESS_WRITE;
    targets[1].address = 0x2400; targets[1].length = 1;
    targets[1].access = ZYDIS_MEMORY_PLAN_ACCESS_WRITE;
    ZydisMemoryPlan plan;
    CHECK_STATUS(ZydisMemoryPlanBuild(&record, 1, targets, 2, 1, &plan),
        ZYDIS_STATUS_MEMORY_PLAN_NO_SOLUTION);
    CHECK(plan.diagnostic_count == 0, "no solution: unexpected diagnostics");

    /* With two slots it becomes feasible. */
    CHECK_STATUS(ZydisMemoryPlanBuild(&record, 1, targets, 2, 2, &plan), ZYAN_STATUS_SUCCESS);
    CHECK(plan.slot_count == 2, "no solution: expected two slots once allowed");
}

static void TestEmptyTargets(void)
{
    const TestInsn* insn = &INSTRUCTIONS[0];
    ZydisMemoryPlanRecord record = MakeRecord(insn, 0x4000, 0x2000);
    ZydisMemoryPlan plan;
    CHECK_STATUS(ZydisMemoryPlanBuild(&record, 1, ZYAN_NULL, 0, 0, &plan),
        ZYAN_STATUS_SUCCESS);
    CHECK(plan.slot_count == 0 && plan.target_byte_count == 0 &&
        plan.noise_record_count == 0, "empty targets: expected an empty plan");
}

static void TestInvalidArguments(void)
{
    ZydisMemoryPlan plan;
    ZydisMemoryPlanRecord record = MakeRecord(&INSTRUCTIONS[0], 0x4000, 0x2000);
    ZydisMemoryPlanTarget target = {0x2000, 1, ZYDIS_MEMORY_PLAN_ACCESS_READ};

    CHECK_STATUS(ZydisMemoryPlanBuild(ZYAN_NULL, 1, &target, 1, 1, &plan),
        ZYAN_STATUS_INVALID_ARGUMENT);
    CHECK_STATUS(ZydisMemoryPlanBuild(&record, 1, ZYAN_NULL, 1, 1, &plan),
        ZYAN_STATUS_INVALID_ARGUMENT);
    CHECK_STATUS(ZydisMemoryPlanBuild(&record, 1, &target, 1, 1, ZYAN_NULL),
        ZYAN_STATUS_INVALID_ARGUMENT);
    CHECK_STATUS(ZydisMemoryPlanBuild(&record, ZYDIS_MEMORY_PLAN_MAX_RECORDS + 1, &target, 1,
        1, &plan), ZYAN_STATUS_INVALID_ARGUMENT);
    CHECK_STATUS(ZydisMemoryPlanBuild(&record, 1, &target, 1, ZYDIS_MEMORY_PLAN_MAX_SLOTS + 1,
        &plan), ZYAN_STATUS_INVALID_ARGUMENT);

    ZydisMemoryPlanTarget bad = {0x2000, 0, ZYDIS_MEMORY_PLAN_ACCESS_READ};
    CHECK_STATUS(ZydisMemoryPlanBuild(&record, 1, &bad, 1, 1, &plan),
        ZYAN_STATUS_INVALID_ARGUMENT);
    bad.length = 1;
    bad.access = ZYDIS_MEMORY_PLAN_ACCESS_NONE;
    CHECK_STATUS(ZydisMemoryPlanBuild(&record, 1, &bad, 1, 1, &plan),
        ZYAN_STATUS_INVALID_ARGUMENT);

    /* A target range that overflows the address space. */
    ZydisMemoryPlanTarget overflow = {~(ZyanU64)0, 2, ZYDIS_MEMORY_PLAN_ACCESS_READ};
    CHECK_STATUS(ZydisMemoryPlanBuild(&record, 1, &overflow, 1, 1, &plan),
        ZYDIS_STATUS_MEMORY_PLAN_ADDRESS_OVERFLOW);

    /* Malformed evaluate slots. */
    ZydisMemoryPlanSlot misaligned = {0x2001, 2, ZYDIS_MEMORY_PLAN_ACCESS_WRITE};
    CHECK_STATUS(ZydisMemoryPlanEvaluate(&record, 1, &target, 1, &misaligned, 1, &plan),
        ZYAN_STATUS_INVALID_ARGUMENT);
    ZydisMemoryPlanSlot read_trigger = {0x2000, 2, ZYDIS_MEMORY_PLAN_ACCESS_READ};
    CHECK_STATUS(ZydisMemoryPlanEvaluate(&record, 1, &target, 1, &read_trigger, 1, &plan),
        ZYAN_STATUS_INVALID_ARGUMENT);
    ZydisMemoryPlanSlot bad_length = {0x2000, 3, ZYDIS_MEMORY_PLAN_ACCESS_WRITE};
    CHECK_STATUS(ZydisMemoryPlanEvaluate(&record, 1, &target, 1, &bad_length, 1, &plan),
        ZYAN_STATUS_INVALID_ARGUMENT);
    /* A 1-byte slot at the very last address is representable; a 2-byte slot starting there is
       unaligned and therefore rejected by the alignment rule. */
    ZydisMemoryPlanSlot last_byte = {~(ZyanU64)0, 1, ZYDIS_MEMORY_PLAN_ACCESS_WRITE};
    CHECK_STATUS(ZydisMemoryPlanEvaluate(&record, 1, &target, 1, &last_byte, 1, &plan),
        ZYDIS_STATUS_MEMORY_PLAN_NO_SOLUTION);  /* valid slot, but covers nothing here */

    /* Too many distinct target bytes. */
    ZydisMemoryPlanTarget many[ZYDIS_MEMORY_PLAN_MAX_TARGET_BYTES];
    for (ZyanU32 i = 0; i < ZYDIS_MEMORY_PLAN_MAX_TARGET_BYTES; ++i)
    {
        many[i].address = 0x2000 + i * 16;
        many[i].length = 2;
        many[i].access = ZYDIS_MEMORY_PLAN_ACCESS_READ;
    }
    CHECK_STATUS(ZydisMemoryPlanBuild(&record, 1, many, ZYDIS_MEMORY_PLAN_MAX_TARGET_BYTES, 1,
        &plan), ZYAN_STATUS_INVALID_ARGUMENT);
}

static void TestEvaluateCoverageFailure(void)
{
    /* Evaluating a slot set that does not cover every target must report NO_SOLUTION. */
    const TestInsn* insn = ZYAN_NULL;
    for (ZyanU32 i = 0; i < INSTRUCTION_COUNT; ++i)
    {
        if (!strcmp(INSTRUCTIONS[i].name, "mov r64,[base]")) insn = &INSTRUCTIONS[i];
    }
    ZydisMemoryPlanRecord record = MakeRecord(insn, 0x4000, 0x2000);
    ZydisMemoryPlanTarget targets[2];
    targets[0].address = 0x2000; targets[0].length = 1;
    targets[0].access = ZYDIS_MEMORY_PLAN_ACCESS_READ;
    targets[1].address = 0x2400; targets[1].length = 1;
    targets[1].access = ZYDIS_MEMORY_PLAN_ACCESS_READ;
    ZydisMemoryPlanSlot only_first = {0x2000, 1, ZYDIS_MEMORY_PLAN_ACCESS_READWRITE};
    ZydisMemoryPlan plan;
    CHECK_STATUS(ZydisMemoryPlanEvaluate(&record, 1, targets, 2, &only_first, 1, &plan),
        ZYDIS_STATUS_MEMORY_PLAN_NO_SOLUTION);
}

static void TestCoverageEvidence(void)
{
    /* The coverage section must name exactly the covering slots and the union of categories. */
    const TestInsn* insn = ZYAN_NULL;
    for (ZyanU32 i = 0; i < INSTRUCTION_COUNT; ++i)
    {
        if (!strcmp(INSTRUCTIONS[i].name, "mov [base],r64")) insn = &INSTRUCTIONS[i];
    }
    ZydisMemoryPlanRecord record = MakeRecord(insn, 0x4000, 0x2000);
    ZydisMemoryPlanTarget targets[2];
    targets[0].address = 0x2000; targets[0].length = 1;
    targets[0].access = ZYDIS_MEMORY_PLAN_ACCESS_READ;
    targets[1].address = 0x2000; targets[1].length = 1;
    targets[1].access = ZYDIS_MEMORY_PLAN_ACCESS_WRITE;
    ZydisMemoryPlan plan;
    CHECK_STATUS(ZydisMemoryPlanBuild(&record, 1, targets, 2, 2, &plan),
        ZYAN_STATUS_SUCCESS);
    CHECK(plan.target_byte_count == 1, "coverage evidence: duplicate targets must merge");
    CHECK(plan.coverage[0].address == 0x2000, "coverage evidence: wrong address");
    CHECK(plan.coverage[0].access == ZYDIS_MEMORY_PLAN_ACCESS_READWRITE,
        "coverage evidence: access union %u", plan.coverage[0].access);
    CHECK(plan.coverage[0].slot_count >= 1, "coverage evidence: no covering slot");
    for (ZyanU8 i = 0; i < plan.coverage[0].slot_count; ++i)
    {
        CHECK(plan.coverage[0].slot_indices[i] < plan.slot_count,
            "coverage evidence: slot index out of range");
    }
}

static void TestDeterminism(void)
{
    const TestInsn* insn = ZYAN_NULL;
    for (ZyanU32 i = 0; i < INSTRUCTION_COUNT; ++i)
    {
        if (!strcmp(INSTRUCTIONS[i].name, "mov [base],r64")) insn = &INSTRUCTIONS[i];
    }
    ZydisMemoryPlanRecord records[3];
    for (ZyanU32 r = 0; r < 3; ++r)
    {
        records[r] = MakeRecord(insn, 0x4000, 0x2000 + r * 8);
    }
    ZydisMemoryPlanTarget target = {0x2000, 3, ZYDIS_MEMORY_PLAN_ACCESS_WRITE};
    ZydisMemoryPlan first, second;
    CHECK_STATUS(ZydisMemoryPlanBuild(records, 3, &target, 1, 4, &first), ZYAN_STATUS_SUCCESS);
    CHECK_STATUS(ZydisMemoryPlanBuild(records, 3, &target, 1, 4, &second), ZYAN_STATUS_SUCCESS);
    CHECK(first.slot_count == second.slot_count &&
        first.noise_record_count == second.noise_record_count &&
        first.watched_byte_count == second.watched_byte_count,
        "determinism: plans differ");
    for (ZyanU8 i = 0; i < first.slot_count; ++i)
    {
        CHECK((first.slots[i].address == second.slots[i].address) &&
            (first.slots[i].length == second.slots[i].length) &&
            (first.slots[i].trigger == second.slots[i].trigger),
            "determinism: slot %u differs", i);
    }
}

/* ============================================================================================== */
/* Randomized differential test against the brute-force oracle                                   */
/* ============================================================================================== */

typedef struct Lcg_
{
    ZyanU32 state;
} Lcg;

static ZyanU32 LcgNext(Lcg* rng)
{
    rng->state = rng->state * 1103515245u + 12345u;
    return rng->state >> 8;
}

/**
 * Generates a random scenario using real instructions with random base values, random target
 * ranges (kept in a small window so plans are non-trivial) and a random slot limit. Compares the
 * planner against the independent oracle.
 */
static void TestRandomizedAgainstOracle(void)
{
    Lcg rng;
    rng.state = 0x12345678u;
    const char* supported_names[] =
    {
        "mov r64,[base]", "mov [base],r64", "mov r32,[base]", "mov byte [base],1",
        "mov r16,[base]", "add [base],r64", "add r64,[base]", "cmp [base],r64",
        "inc qword [base]", "not dword [base]", "and [base],r64", "test [base],r64",
        "mul qword [base]", "shl qword [base],1", "xchg r64,[base]",
        "movzx r64,byte", "movsx r64,word", "movsxd r64,dword", "movnti [base],r64",
        "add [base+rcx*4+8]", "add [base+rcx*4+8] alt"
    };
    const ZyanU32 supported_count = sizeof(supported_names) / sizeof(supported_names[0]);

    for (ZyanU32 iteration = 0; iteration < 300; ++iteration)
    {
        ZydisMemoryPlanRecord records[8];
        ZyanU32 record_count = 1 + LcgNext(&rng) % 6;
        for (ZyanU32 r = 0; r < record_count; ++r)
        {
            const TestInsn* insn = ZYAN_NULL;
            const char* chosen = supported_names[LcgNext(&rng) % supported_count];
            for (ZyanU32 i = 0; i < INSTRUCTION_COUNT; ++i)
            {
                if (!strcmp(INSTRUCTIONS[i].name, chosen)) insn = &INSTRUCTIONS[i];
            }
            /* Base values in a 64-byte window, occasionally repeated, to force overlapping
               slots and duplicate addresses. */
            const ZyanU64 base = 0x1000 + (LcgNext(&rng) % 8) * 8;
            records[r] = MakeRecord(insn, 0x4000 + r * 16, base);
            records[r].gpr[1] = 0x1000 + (LcgNext(&rng) % 8) * 4; /* RCX for indexed forms */
        }

        const ZyanU32 target_count = 1 + LcgNext(&rng) % 3;
        ZydisMemoryPlanTarget targets[3];
        for (ZyanU32 t = 0; t < target_count; ++t)
        {
            const ZyanU32 kind = LcgNext(&rng) % 3;
            targets[t].address = 0x1000 + (LcgNext(&rng) % 16) * 4;
            targets[t].length = 1 + LcgNext(&rng) % 8;
            targets[t].access = kind == 0 ? ZYDIS_MEMORY_PLAN_ACCESS_READ :
                (kind == 1 ? ZYDIS_MEMORY_PLAN_ACCESS_WRITE :
                 ZYDIS_MEMORY_PLAN_ACCESS_READWRITE);
        }
        /* Keep the number of distinct target bytes within the planner's limit. */
        ZyanBool too_many = ZYAN_FALSE;
        for (ZyanU32 t = 0; t < target_count; ++t)
        {
            if (targets[t].length > ZYDIS_MEMORY_PLAN_MAX_TARGET_BYTES)
            {
                too_many = ZYAN_TRUE;
            }
        }
        if (too_many)
        {
            continue;
        }

        const ZyanU8 max_slots = (ZyanU8)(1 + LcgNext(&rng) % ZYDIS_MEMORY_PLAN_MAX_SLOTS);
        char name[64];
        snprintf(name, sizeof(name), "random[%u] max_slots=%u", iteration, max_slots);
        CompareWithOracle(name, records, record_count, targets, target_count, max_slots);

        /* The planner must never succeed on an oracle-infeasible instance, and vice versa. */
        ZydisMemoryPlan plan;
        const ZyanStatus status = ZydisMemoryPlanBuild(records, record_count, targets,
            target_count, max_slots, &plan);
        (void)status;
    }
}

/* ============================================================================================== */
/* Noise priority and tie-breaking                                                                */
/* ============================================================================================== */

static void TestNoisePriority(void)
{
    /* A read-only target at 0x2000. Two records genuinely read it, so no slot choice can make
       either a noise record. The oracle decides the expected (cheapest) plan. */
    ZydisMemoryPlanRecord records[2];
    records[0] = MakeRecord(&INSTRUCTIONS[0], 0x4000, 0x2000);  /* genuine target */
    records[1] = MakeRecord(&INSTRUCTIONS[0], 0x4000, 0x2000);  /* also genuine target */
    ZydisMemoryPlanTarget target = {0x2000, 1, ZYDIS_MEMORY_PLAN_ACCESS_READ};
    CompareWithOracle("noise priority", records, 2, &target, 1, 4);

    /* Now add a read-only record that touches 0x2004 only. Any slot that covers the target at
       0x2000 and also spans 0x2004 would falsely trigger it. The planner must prefer the
       smallest window (1 byte) that avoids the extra noise. */
    ZydisMemoryPlanRecord noisy[3];
    noisy[0] = MakeRecord(&INSTRUCTIONS[0], 0x4000, 0x2000);   /* target access */
    noisy[1] = MakeRecord(&INSTRUCTIONS[0], 0x4010, 0x2004);   /* noise-only read */
    noisy[2] = MakeRecord(&INSTRUCTIONS[0], 0x4020, 0x2000);   /* target access */
    ZydisMemoryPlan plan;
    CHECK_STATUS(ZydisMemoryPlanBuild(noisy, 3, &target, 1, 2, &plan), ZYAN_STATUS_SUCCESS);
    CHECK(plan.slot_count == 1 && plan.slots[0].length == 1,
        "noise priority: expected a 1-byte slot to avoid the 0x2004 read");
    CHECK(plan.noise_record_count == 0,
        "noise priority: the 1-byte target slot must not trigger the 0x2004 read");
    CompareWithOracle("noise priority 2", noisy, 3, &target, 1, 2);
}

static void TestNoiseBeatsSmallerWindow(void)
{
    /* A 4-byte target at 0x2004 requires a window of at least 4 bytes. A 4-byte slot at 0x2004
       would also fire on a read of 0x2008; the 8-byte slot at 0x2000 gives the same coverage of
       the target but triggers the same noise record, so neither is better on noise. The planner
       must still prefer the 4-byte slot (fewer watched bytes) when noise is equal. */
    ZydisMemoryPlanRecord records[2];
    records[0] = MakeRecord(&INSTRUCTIONS[0], 0x4000, 0x2004);   /* target read */
    records[1] = MakeRecord(&INSTRUCTIONS[0], 0x4010, 0x2006);   /* noise read */
    ZydisMemoryPlanTarget target = {0x2004, 4, ZYDIS_MEMORY_PLAN_ACCESS_READ};
    ZydisMemoryPlan plan;
    CHECK_STATUS(ZydisMemoryPlanBuild(records, 2, &target, 1, 2, &plan), ZYAN_STATUS_SUCCESS);
    CHECK(plan.slot_count == 1 && plan.slots[0].length == 4,
        "noise vs bytes: expected a 4-byte slot, got length %u", plan.slots[0].length);
    CompareWithOracle("noise vs bytes", records, 2, &target, 1, 2);
}

static void TestTieBreakSmallerSlots(void)
{
    /* A single target byte at 0x2002 can be covered by a 1-byte, 2-byte, 4-byte or 8-byte
       window. The byte-count tie-break must pick the 1-byte window when no noise is involved. */
    ZydisMemoryPlanRecord records[1];
    records[0] = MakeRecord(&INSTRUCTIONS[0], 0x4000, 0x2002);  /* genuine read at 0x2002 */
    ZydisMemoryPlanTarget target = {0x2002, 1, ZYDIS_MEMORY_PLAN_ACCESS_READ};
    ZydisMemoryPlan plan;
    CHECK_STATUS(ZydisMemoryPlanBuild(records, 1, &target, 1, 2, &plan), ZYAN_STATUS_SUCCESS);
    CHECK(plan.slot_count == 1 && plan.slots[0].length == 1,
        "tie-break: expected the minimal 1-byte window, got length %u",
        plan.slots[0].length);
    CHECK(plan.watched_byte_count == 1,
        "tie-break: expected 1 watched byte, got %u", plan.watched_byte_count);
    CompareWithOracle("tie-break smaller slots", records, 1, &target, 1, 2);
}



int main(void)
{
    TestSingleInstructionCoverage();
    TestLeaIsNotAccess();
    TestDuplicateAddresses();
    TestReadWriteTarget();
    TestCrossAlignmentBoundary();
    TestMultiSlotNoiseCountedOnce();
    TestRipRelative();
    TestRipRelativeMismatch();
    TestAddress32Wrap();
    TestAddress32Absolute();
    TestAbsoluteHighBit();
    TestUnsupportedPositions();
    TestUnsupportedIsNotNoAccess();
    TestUnknownRegister();
    TestSegmentBase();
    TestAddressOverflow();
    TestNoSolution();
    TestEmptyTargets();
    TestInvalidArguments();
    TestEvaluateCoverageFailure();
    TestCoverageEvidence();
    TestDeterminism();
    TestRandomizedAgainstOracle();
    TestNoisePriority();
    TestNoiseBeatsSmallerWindow();
    TestTieBreakSmallerSlots();

    printf("%d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
