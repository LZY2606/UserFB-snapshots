/*
 * Managed secure-memory buffer checks.
 *
 * Registered groups: normal, boundary, compatibility.
 * Only self-made tags are used as content; no real keys are involved.
 */
#include <stdio.h>
#include <string.h>

#include <sodium.h>

#if defined(__has_include)
# if __has_include("task_review/check.h")
#  include "task_review/check.h"
# else
#  include "../task_review/check.h"
# endif
#else
# include "../task_review/check.h"
#endif

#if defined(__GNUC__) || defined(__clang__)
/* Standalone fallbacks, so that `bash task_checks/run.sh target` also links
 * and runs without the review driver attached. When the review driver is
 * linked in, its strong definitions of task_check() and main() win. */
__attribute__((weak)) int
task_check(int value, const char *expr, const char *file, int line)
{
    if (!value) {
        fprintf(stderr, "FAIL %s:%d %s\n", file, line, expr);
    }
    return value;
}

__attribute__((weak)) int
main(void)
{
    size_t i;
    int    rc = 0;

    for (i = 0U; i < task_case_count; i++) {
        if (task_cases[i].run() != 0) {
            fprintf(stderr, "case failed: %s %s\n",
                    task_cases[i].group, task_cases[i].name);
            rc = 1;
        } else {
            printf("CASE %s %s OK\n", task_cases[i].group, task_cases[i].name);
        }
    }
    if (rc == 0) {
        puts("TASK_TARGET_OK");
    }
    return rc;
}
#endif

/* Deterministic stand-ins for the protection/erase/release primitives.
 * They record the order of successes ('S','U','E','R') and refusals
 * ('s','u') so tests can assert the exact sequence of operations. */
static char   ev_log[64];
static size_t ev_len;
static int    ev_fail_seal;
static int    ev_fail_unseal;

static void
ev_reset(void)
{
    ev_len        = 0U;
    ev_log[0]     = 0;
    ev_fail_seal   = 0;
    ev_fail_unseal = 0;
}

static void
ev_rec(char c)
{
    if (ev_len + 1U < sizeof ev_log) {
        ev_log[ev_len++] = c;
        ev_log[ev_len]   = 0;
    }
}

static int
fake_seal(void *ptr, size_t len)
{
    (void) ptr;
    (void) len;
    if (ev_fail_seal) {
        ev_rec('s');
        return -1;
    }
    ev_rec('S');
    return 0;
}

static int
fake_unseal(void *ptr, size_t len)
{
    (void) ptr;
    (void) len;
    if (ev_fail_unseal) {
        ev_rec('u');
        return -1;
    }
    ev_rec('U');
    return 0;
}

static void
fake_erase(void *ptr, size_t len)
{
    ev_rec('E');
    sodium_memzero(ptr, len);
}

static void
fake_release(void *ptr)
{
    ev_rec('R');
    sodium_free(ptr);
}

static const struct sodium_managed_ops fake_ops = {
    fake_seal, fake_unseal, fake_erase, fake_release
};

/* normal: real sodium_malloc/mprotect/sodium_memzero underneath. */
static int
case_normal_lifecycle(void)
{
    sodium_managed_buf *b;
    const unsigned char *v;
    const unsigned char *v2;
    const char *tag1 = "plugin-tag/alpha:01"; /* self-made tag, not a key */
    const char *tag2 = ":beta:02";
    const char *tag3 = "plugin-tag/recovered";
    char        expect[64];
    size_t      expect_len;
    size_t      vlen = 0U;

    TASK_CHECK(sodium_init() >= 0);
    b = sodium_managed_alloc(64);
    TASK_CHECK(b != NULL);
    TASK_CHECK(sodium_managed_capacity(b) == 64U);
    TASK_CHECK(sodium_managed_length(b) == 0U);
    TASK_CHECK(sodium_managed_state(b) == SODIUM_MANAGED_STATE_WRITABLE);

    /* writable state: appends and a zero-length commit are allowed */
    TASK_CHECK(sodium_managed_append(b, tag1, strlen(tag1)) == 0);
    TASK_CHECK(sodium_managed_append(b, NULL, 0U) == 0);
    TASK_CHECK(sodium_managed_append(b, tag2, strlen(tag2)) == 0);
    expect_len = strlen(tag1) + strlen(tag2);
    TASK_CHECK(sodium_managed_length(b) == expect_len);

    /* no view is handed out before an actual read-only switch succeeds */
    TASK_CHECK(sodium_managed_view(b, NULL) == NULL);
    TASK_CHECK(sodium_managed_seal(b) == 0);
    TASK_CHECK(sodium_managed_state(b) == SODIUM_MANAGED_STATE_SEALED);
    TASK_CHECK(sodium_managed_append(b, "x", 1U) == -1);
    TASK_CHECK(sodium_managed_length(b) == expect_len);

    /* the sealed range holds exactly the committed bytes */
    memcpy(expect, tag1, strlen(tag1));
    memcpy(expect + strlen(tag1), tag2, strlen(tag2));
    v = sodium_managed_view(b, &vlen);
    TASK_CHECK(v != NULL);
    TASK_CHECK(vlen == expect_len);
    TASK_CHECK(memcmp(v, expect, expect_len) == 0);
    TASK_CHECK(sodium_managed_outstanding(b) == 1U);

    /* reset/destroy are explicitly refused while the borrow is outstanding */
    TASK_CHECK(sodium_managed_reset(b) == -1);
    TASK_CHECK(sodium_managed_free(b) == -1);
    TASK_CHECK(sodium_managed_state(b) == SODIUM_MANAGED_STATE_SEALED);
    TASK_CHECK(sodium_managed_view_release(b, v) == 0);
    TASK_CHECK(sodium_managed_outstanding(b) == 0U);

    /* explicit unseal, then reset erases and recovers the buffer for reuse */
    TASK_CHECK(sodium_managed_unseal(b) == 0);
    TASK_CHECK(sodium_managed_state(b) == SODIUM_MANAGED_STATE_WRITABLE);
    TASK_CHECK(sodium_managed_reset(b) == 0);
    TASK_CHECK(sodium_managed_length(b) == 0U);
    TASK_CHECK(sodium_managed_capacity(b) == 64U);

    TASK_CHECK(sodium_managed_append(b, tag3, strlen(tag3)) == 0);
    TASK_CHECK(sodium_managed_seal(b) == 0);
    v2 = sodium_managed_view(b, &vlen);
    TASK_CHECK(v2 != NULL);
    TASK_CHECK(vlen == strlen(tag3));
    TASK_CHECK(memcmp(v2, tag3, vlen) == 0);
    TASK_CHECK(sodium_managed_view_release(b, v2) == 0);
    TASK_CHECK(sodium_managed_free(b) == 0);

    return 0;
}

/* boundary: capacity edges and state-machine refusals (real primitives). */
static int
case_boundary_edges(void)
{
    sodium_managed_buf *z;
    sodium_managed_buf *b;
    const unsigned char *v;
    const unsigned char *v2;
    size_t      l = 99U;

    TASK_CHECK(sodium_init() >= 0);

    /* zero-capacity buffer: only zero-length commits fit */
    z = sodium_managed_alloc(0);
    TASK_CHECK(z != NULL);
    TASK_CHECK(sodium_managed_append(z, NULL, 0U) == 0);
    TASK_CHECK(sodium_managed_append(z, "x", 1U) == -1);
    TASK_CHECK(sodium_managed_length(z) == 0U);
    TASK_CHECK(sodium_managed_seal(z) == 0);
    v = sodium_managed_view(z, &l);
    TASK_CHECK(v != NULL);
    TASK_CHECK(l == 0U);
    TASK_CHECK(sodium_managed_view_release(z, v) == 0);
    TASK_CHECK(sodium_managed_free(z) == 0);

    /* exact fill, overflow attempts and zero-length commit at full capacity */
    b = sodium_managed_alloc(8);
    TASK_CHECK(b != NULL);
    TASK_CHECK(sodium_managed_append(b, "TAG-", 4U) == 0);
    TASK_CHECK(sodium_managed_append(b, NULL, 3U) == -1);
    TASK_CHECK(sodium_managed_length(b) == 4U);
    TASK_CHECK(sodium_managed_append(b, "12345", 5U) == -1);
    TASK_CHECK(sodium_managed_length(b) == 4U); /* failed append did not grow */
    TASK_CHECK(sodium_managed_append(b, "1234", 4U) == 0);
    TASK_CHECK(sodium_managed_length(b) == 8U);
    TASK_CHECK(sodium_managed_append(b, "z", 1U) == -1);
    TASK_CHECK(sodium_managed_append(b, NULL, 0U) == 0);
    TASK_CHECK(sodium_managed_length(b) == 8U);

    TASK_CHECK(sodium_managed_seal(b) == 0);
    TASK_CHECK(sodium_managed_seal(b) == -1); /* already sealed */
    TASK_CHECK(sodium_managed_state(b) == SODIUM_MANAGED_STATE_SEALED);
    l = 0U;
    v = sodium_managed_view(b, &l);
    TASK_CHECK(v != NULL);
    TASK_CHECK(l == 8U);
    TASK_CHECK(memcmp(v, "TAG-1234", 8U) == 0);

    /* borrow accounting: two outstanding borrows block reset and unseal */
    v2 = sodium_managed_view(b, NULL);
    TASK_CHECK(v2 == v);
    TASK_CHECK(sodium_managed_outstanding(b) == 2U);
    TASK_CHECK(sodium_managed_reset(b) == -1);
    TASK_CHECK(sodium_managed_unseal(b) == -1);
    TASK_CHECK(sodium_managed_view_release(b, v) == 0);
    TASK_CHECK(sodium_managed_reset(b) == -1); /* one borrow still out */
    TASK_CHECK(sodium_managed_view_release(b, v2) == 0);
    TASK_CHECK(sodium_managed_view_release(b, v2) == -1); /* nothing left */

    /* reset straight from the sealed state: unseal confirmed, then erased */
    TASK_CHECK(sodium_managed_reset(b) == 0);
    TASK_CHECK(sodium_managed_state(b) == SODIUM_MANAGED_STATE_WRITABLE);
    TASK_CHECK(sodium_managed_length(b) == 0U);
    TASK_CHECK(sodium_managed_free(b) == 0);

    return 0;
}

/* compatibility: the original sodium_malloc/free ABI and behavior stay. */
static int
case_compat_baseline(void)
{
    sodium_managed_buf *b;
    const unsigned char *v;
    unsigned char *p;
    unsigned char *q;
    size_t         l = 0U;

    TASK_CHECK(sodium_init() >= 0);

    /* original secure memory API behavior is unchanged */
    p = sodium_allocarray(3, 7);
    TASK_CHECK(p != NULL);
    memset(p, 0x75, 21);
    TASK_CHECK(sodium_mprotect_readonly(p) == 0);
    TASK_CHECK(p[20] == 0x75);
    TASK_CHECK(sodium_mprotect_readwrite(p) == 0);
    sodium_memzero(p, 21);
    TASK_CHECK(sodium_is_zero(p, 21) == 1);
    sodium_free(p);
    sodium_free(NULL); /* NULL free stays a no-op */

    /* a managed buffer coexists with raw guarded allocations */
    b = sodium_managed_alloc(32);
    TASK_CHECK(b != NULL);
    q = sodium_malloc(16);
    TASK_CHECK(q != NULL);
    TASK_CHECK(sodium_managed_append(b, "tag:coexist", 11U) == 0);
    TASK_CHECK(sodium_managed_seal(b) == 0);
    memset(q, 0x41, 16);
    TASK_CHECK(sodium_mprotect_noaccess(q) == 0);
    TASK_CHECK(sodium_mprotect_readwrite(q) == 0);
    sodium_memzero(q, 16);
    sodium_free(q);
    v = sodium_managed_view(b, &l);
    TASK_CHECK(v != NULL);
    TASK_CHECK(l == 11U);
    TASK_CHECK(memcmp(v, "tag:coexist", 11U) == 0);
    TASK_CHECK(sodium_managed_view_release(b, v) == 0);
    TASK_CHECK(sodium_managed_free(b) == 0);
    TASK_CHECK(sodium_managed_free(NULL) == 0);

    return 0;
}

/* compatibility: deterministic stand-ins record success/refusal/retry
 * ordering; a failed protection switch must not erase or release. */
static int
case_compat_failure_ordering(void)
{
    sodium_managed_buf *b;
    const unsigned char *v;
    const char *tag = "plugin-tag/gamma";
    size_t      l = 0U;

    TASK_CHECK(sodium_init() >= 0);
    ev_reset();
    b = sodium_managed_alloc(32);
    TASK_CHECK(b != NULL);
    sodium_managed_set_ops(b, &fake_ops);
    TASK_CHECK(sodium_managed_append(b, tag, strlen(tag)) == 0);

    /* simulated platform without page protection: sealing never succeeds */
    ev_fail_seal = 1;
    TASK_CHECK(sodium_managed_seal(b) == -1);
    TASK_CHECK(sodium_managed_state(b) == SODIUM_MANAGED_STATE_SEAL_FAILED);
    TASK_CHECK(sodium_managed_view(b, NULL) == NULL); /* no false sealed view */
    TASK_CHECK(sodium_managed_append(b, "x", 1U) == -1); /* appends disabled */
    TASK_CHECK(sodium_managed_length(b) == strlen(tag)); /* caller still owns */
    TASK_CHECK(strcmp(ev_log, "s") == 0); /* no erase, no release attempted */

    /* the host retries into an erasable state via the explicit interface */
    TASK_CHECK(sodium_managed_unseal(b) == 0);
    TASK_CHECK(strcmp(ev_log, "sU") == 0);
    TASK_CHECK(sodium_managed_state(b) == SODIUM_MANAGED_STATE_WRITABLE);
    TASK_CHECK(sodium_managed_reset(b) == 0);
    TASK_CHECK(strcmp(ev_log, "sUE") == 0); /* unseal confirmed before erase */
    TASK_CHECK(sodium_managed_length(b) == 0U);

    /* successful seal, then a refused destroy while a borrow is outstanding */
    ev_fail_seal = 0;
    TASK_CHECK(sodium_managed_append(b, "tag:delta", 9U) == 0);
    TASK_CHECK(sodium_managed_seal(b) == 0);
    TASK_CHECK(strcmp(ev_log, "sUES") == 0);
    v = sodium_managed_view(b, &l);
    TASK_CHECK(v != NULL);
    TASK_CHECK(l == 9U);
    TASK_CHECK(sodium_managed_free(b) == -1); /* refused: borrow outstanding */
    TASK_CHECK(strcmp(ev_log, "sUES") == 0);  /* nothing attempted at all */
    TASK_CHECK(sodium_managed_view_release(b, v) == 0);

    /* failed unprotect during destroy: no erase, no release, still owned */
    ev_fail_unseal = 1;
    TASK_CHECK(sodium_managed_free(b) == -1);
    TASK_CHECK(strcmp(ev_log, "sUESu") == 0);
    TASK_CHECK(sodium_managed_state(b) == SODIUM_MANAGED_STATE_SEAL_FAILED);
    TASK_CHECK(sodium_managed_length(b) == 9U);

    /* retry succeeds: unseal, erase and release happen in that order */
    ev_fail_unseal = 0;
    TASK_CHECK(sodium_managed_free(b) == 0);
    TASK_CHECK(strcmp(ev_log, "sUESuUER") == 0);

    return 0;
}

const struct task_case task_cases[] = {
    { "normal", "sealed_view_lifecycle", case_normal_lifecycle },
    { "boundary", "capacity_and_state_edges", case_boundary_edges },
    { "compatibility", "baseline_secure_memory_abi", case_compat_baseline },
    { "compatibility", "managed_failure_ordering", case_compat_failure_ordering },
};

const size_t task_case_count = sizeof task_cases / sizeof task_cases[0];
