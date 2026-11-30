#include "check.h"
#include "hydrogen.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define REC hydro_pwhash_STOREDBYTES
#define KEY hydro_pwhash_MASTERKEYBYTES

static const char password[] = "task_support fixed local password";
#define PW (sizeof password - 1)

static const uint8_t old_key[KEY] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,
                                     0x99, 0xaa, 0xbb, 0xcc, 0xdd, 0xee, 0xff, 0x01,
                                     0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09,
                                     0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10, 0x12};
static const uint8_t new_key[KEY] = {0xa1, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8,
                                     0xa9, 0xaa, 0xab, 0xac, 0xad, 0xae, 0xaf, 0xb0,
                                     0xb1, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8,
                                     0xb9, 0xba, 0xbb, 0xbc, 0xbd, 0xbe, 0xbf, 0xc0};

static int is_cleared(const uint8_t *buf, size_t len)
{
    size_t i;
    for (i = 0; i < len; i++) {
        if (buf[i] != 0) {
            return 0;
        }
    }
    return 1;
}

static int is_filled(const uint8_t *buf, size_t len, uint8_t value)
{
    size_t i;
    for (i = 0; i < len; i++) {
        if (buf[i] != value) {
            return 0;
        }
    }
    return 1;
}

static int create_at(uint8_t *rec, uint64_t opslimit, size_t memlimit, uint8_t threads)
{
    return hydro_pwhash_create(rec, password, PW, old_key, opslimit, memlimit, threads);
}

/* Verify a stored record using the public interface at the given cost ceiling. */
static int verifies_with(const uint8_t *rec, const uint8_t *key, uint64_t opslimit_max)
{
    return hydro_pwhash_verify(rec, password, PW, key, opslimit_max, 0, 1);
}

/* ---- normal ---- */

static int normal_batch_success(void)
{
    enum { N = 3 };
    uint8_t records[N * REC], before[N * REC], scratch[N * REC];
    uint64_t ops[N];
    size_t   i;

    ops[0] = 2;
    ops[1] = 3;
    ops[2] = 4;
    for (i = 0; i < N; i++) {
        TASK_CHECK(create_at(&records[i * REC], ops[i], 0, 1) == 0);
    }
    memcpy(before, records, sizeof records);
    memset(scratch, 0xa5, sizeof scratch);

    /* deltas: (6-2)+(6-3)+(6-4) == 9, given exactly. */
    TASK_CHECK(hydro_pwhash_migrate_batch(records, N, old_key, new_key, 6, 0, 1, 9, scratch,
                                          sizeof scratch) == 0);
    TASK_CHECK(memcmp(before, records, sizeof records) != 0);
    TASK_CHECK(is_cleared(scratch, sizeof scratch));

    for (i = 0; i < N; i++) {
        /* Usable through the unchanged verify interface under the new key. */
        TASK_CHECK(verifies_with(&records[i * REC], new_key, 6) == 0);
        /* The raised cost is real: a lower ceiling now rejects the record. */
        TASK_CHECK(verifies_with(&records[i * REC], new_key, 5) != 0);
        /* The old key no longer opens the record. */
        TASK_CHECK(verifies_with(&records[i * REC], old_key, 6) != 0);
    }
    return 0;
}

static int normal_zero_delta_and_old_compatibility(void)
{
    enum { N = 2 };
    uint8_t records[N * REC], untouched[REC], scratch[N * REC];
    size_t   i;

    for (i = 0; i < N; i++) {
        TASK_CHECK(create_at(&records[i * REC], 4, 0, 1) == 0);
    }
    /* A record outside the batch keeps its original bytes and stays old-key compatible. */
    TASK_CHECK(create_at(untouched, 2, 0, 1) == 0);

    memset(scratch, 0xa5, sizeof scratch);
    /* Records already at target cost: no steps are charged. */
    TASK_CHECK(hydro_pwhash_migrate_batch(records, N, old_key, new_key, 4, 0, 1, 0, scratch,
                                          sizeof scratch) == 0);
    TASK_CHECK(is_cleared(scratch, sizeof scratch));
    for (i = 0; i < N; i++) {
        TASK_CHECK(verifies_with(&records[i * REC], new_key, 4) == 0);
        TASK_CHECK(verifies_with(&records[i * REC], old_key, 4) != 0);
    }
    TASK_CHECK(verifies_with(untouched, old_key, 2) == 0);
    TASK_CHECK(verifies_with(untouched, new_key, 2) != 0);
    return 0;
}

static int normal_static_key_preserved(void)
{
    uint8_t record[REC], scratch[REC];
    uint8_t before_key[32], after_key[32];
    char    ctx[hydro_pwhash_CONTEXTBYTES] = "testkey";

    /* At unchanged cost the migration is a pure re-encryption, so the derived secret used
       by callers must survive the master-key rotation. */
    TASK_CHECK(create_at(record, 4, 0, 1) == 0);
    TASK_CHECK(hydro_pwhash_derive_static_key(before_key, sizeof before_key, record, password,
                                              PW, ctx, old_key, 4, 0, 1) == 0);

    memset(scratch, 0xa5, sizeof scratch);
    TASK_CHECK(hydro_pwhash_migrate_batch(record, 1, old_key, new_key, 4, 0, 1, 0, scratch,
                                          sizeof scratch) == 0);
    TASK_CHECK(is_cleared(scratch, sizeof scratch));

    TASK_CHECK(hydro_pwhash_derive_static_key(after_key, sizeof after_key, record, password, PW,
                                              ctx, new_key, 4, 0, 1) == 0);
    TASK_CHECK(memcmp(before_key, after_key, sizeof before_key) == 0);
    TASK_CHECK(hydro_pwhash_derive_static_key(after_key, sizeof after_key, record, password, PW,
                                              ctx, old_key, 4, 0, 1) != 0);
    return 0;
}

/* ---- boundary ---- */

static int boundary_budget_one_short(void)
{
    enum { N = 2 };
    uint8_t records[N * REC], before[N * REC], scratch[N * REC];

    TASK_CHECK(create_at(&records[0], 2, 0, 1) == 0);
    TASK_CHECK(create_at(&records[REC], 4, 0, 1) == 0);
    memcpy(before, records, sizeof records);
    memset(scratch, 0xa5, sizeof scratch);

    /* Total delta is 6; one step less must be rejected before anything changes. */
    TASK_CHECK(hydro_pwhash_migrate_batch(records, N, old_key, new_key, 6, 0, 1, 5, scratch,
                                          sizeof scratch) == HYDRO_PWHASH_MIGRATE_BUDGET);
    TASK_CHECK(memcmp(before, records, sizeof records) == 0);
    TASK_CHECK(is_cleared(scratch, sizeof scratch));

    /* The same batch at the exact budget goes through. */
    TASK_CHECK(hydro_pwhash_migrate_batch(records, N, old_key, new_key, 6, 0, 1, 6, scratch,
                                          sizeof scratch) == 0);
    TASK_CHECK(verifies_with(&records[REC], new_key, 6) == 0);
    return 0;
}

static int boundary_last_record_tampered(void)
{
    enum { N = 3 };
    uint8_t records[N * REC], before[N * REC], scratch[N * REC];
    int     rc_budget;

    TASK_CHECK(create_at(&records[0], 2, 0, 1) == 0);
    TASK_CHECK(create_at(&records[REC], 3, 0, 1) == 0);
    TASK_CHECK(create_at(&records[2 * REC], 4, 0, 1) == 0);

    /* A stray step is charged against the budget, yielding a distinct error. */
    rc_budget = hydro_pwhash_migrate_batch(records, N, old_key, new_key, 6, 0, 1, 0, scratch,
                                           sizeof scratch);
    TASK_CHECK(rc_budget == HYDRO_PWHASH_MIGRATE_BUDGET);

    /* Corrupt the authenticated payload of the very last record. */
    records[2 * REC + 1 + 5] ^= 0x80;
    memcpy(before, records, sizeof records);

    TASK_CHECK(hydro_pwhash_migrate_batch(records, N, old_key, new_key, 6, 0, 1, 9, scratch,
                                          sizeof scratch) == HYDRO_PWHASH_MIGRATE_RECORD);
    TASK_CHECK(memcmp(before, records, sizeof records) == 0);
    TASK_CHECK(is_cleared(scratch, sizeof scratch));
    TASK_CHECK(HYDRO_PWHASH_MIGRATE_RECORD != HYDRO_PWHASH_MIGRATE_BUDGET);
    return 0;
}

static int boundary_last_record_above_target(void)
{
    enum { N = 2 };
    uint8_t records[N * REC], before[N * REC], scratch[N * REC];

    TASK_CHECK(create_at(&records[0], 2, 0, 1) == 0);
    TASK_CHECK(create_at(&records[REC], 5, 0, 1) == 0);
    memcpy(before, records, sizeof records);
    memset(scratch, 0xa5, sizeof scratch);

    /* Target cost below a record's existing cost is unsupported, not a budget issue. */
    TASK_CHECK(hydro_pwhash_migrate_batch(records, N, old_key, new_key, 4, 0, 1, 100, scratch,
                                          sizeof scratch) == HYDRO_PWHASH_MIGRATE_PARAMS);
    TASK_CHECK(memcmp(before, records, sizeof records) == 0);
    TASK_CHECK(is_cleared(scratch, sizeof scratch));
    TASK_CHECK(HYDRO_PWHASH_MIGRATE_PARAMS != HYDRO_PWHASH_MIGRATE_BUDGET);
    return 0;
}

static int boundary_last_record_limits_above_target(void)
{
    uint8_t record[REC], before[REC], scratch[REC];

    /* Stored memory/thread parameters above the target are likewise unsupported. */
    TASK_CHECK(create_at(record, 2, 4096, 2) == 0);
    memcpy(before, record, sizeof record);
    memset(scratch, 0xa5, sizeof scratch);
    TASK_CHECK(hydro_pwhash_migrate_batch(record, 1, old_key, new_key, 3, 64, 1, 1, scratch,
                                          sizeof scratch) == HYDRO_PWHASH_MIGRATE_PARAMS);
    TASK_CHECK(memcmp(before, record, sizeof record) == 0);
    TASK_CHECK(is_cleared(scratch, sizeof scratch));
    return 0;
}

static int boundary_scratch_too_small(void)
{
    enum { N = 2 };
    uint8_t records[N * REC], before[N * REC], scratch[N * REC];

    TASK_CHECK(create_at(&records[0], 2, 0, 1) == 0);
    TASK_CHECK(create_at(&records[REC], 3, 0, 1) == 0);
    memcpy(before, records, sizeof records);
    memset(scratch, 0xa5, sizeof scratch);

    TASK_CHECK(hydro_pwhash_migrate_batch(records, N, old_key, new_key, 5, 0, 1, 5, scratch,
                                          sizeof scratch - 1) == HYDRO_PWHASH_MIGRATE_SCRATCH);
    TASK_CHECK(memcmp(before, records, sizeof records) == 0);
    /* Rejected up front, before any staging area was touched. */
    TASK_CHECK(is_filled(scratch, sizeof scratch, 0xa5));
    return 0;
}

static int boundary_scratch_exact_and_zero_count(void)
{
    uint8_t record[REC], scratch[REC];

    TASK_CHECK(create_at(record, 2, 0, 1) == 0);
    memset(scratch, 0xa5, sizeof scratch);

    /* Exactly one record worth of staging area is enough, and it is wiped afterwards. */
    TASK_CHECK(hydro_pwhash_migrate_batch(record, 1, old_key, new_key, 3, 0, 1, 1, scratch,
                                          sizeof scratch) == 0);
    TASK_CHECK(is_cleared(scratch, sizeof scratch));
    TASK_CHECK(verifies_with(record, new_key, 3) == 0);

    /* An empty batch is a successful no-op that touches neither records nor scratch. */
    TASK_CHECK(hydro_pwhash_migrate_batch(record, 0, old_key, new_key, 3, 0, 1, 0, NULL, 0) == 0);
    return 0;
}

static int boundary_size_overflow_guard(void)
{
    uint8_t dummy[REC] = {0};

    /* count * STOREDBYTES would overflow size_t; must be rejected without dereferencing. */
    TASK_CHECK(hydro_pwhash_migrate_batch(dummy, (size_t) -1 / REC + 1, old_key, new_key, 3, 0,
                                          1, 1, dummy, sizeof dummy) ==
               HYDRO_PWHASH_MIGRATE_SCRATCH);
    return 0;
}

const struct task_case task_cases[] = {
    {"normal", "batch_success_new_key", normal_batch_success},
    {"normal", "zero_delta_and_old_compatibility", normal_zero_delta_and_old_compatibility},
    {"normal", "static_key_preserved", normal_static_key_preserved},
    {"boundary", "budget_one_short", boundary_budget_one_short},
    {"boundary", "last_record_tampered", boundary_last_record_tampered},
    {"boundary", "last_record_above_target", boundary_last_record_above_target},
    {"boundary", "last_record_limits_above_target", boundary_last_record_limits_above_target},
    {"boundary", "scratch_too_small", boundary_scratch_too_small},
    {"boundary", "scratch_exact_and_zero_count", boundary_scratch_exact_and_zero_count},
    {"boundary", "size_overflow_guard", boundary_size_overflow_guard},
};

const size_t task_case_count = sizeof task_cases / sizeof task_cases[0];
