/*
 * Managed secure buffer test fixture.
 *
 * Registered through task_review/check.h; the review driver supplies
 * main() and walks the normal, boundary and compatibility groups. Every
 * assertion lives inside TASK_CHECK so the driver can prove that each
 * case in each group actually executed checks.
 *
 * All material written into the buffers is synthetic, self-made tag
 * data; no real keys are used anywhere.
 */

#include <stdio.h>
#include <string.h>

#include <sodium.h>

#include "../task_review/check.h"

/* ------------------------------------------------------------------ */
/* Deterministic protection/erasure doubles for the boundary group.   */
/*                                                                     */
/* The doubles replace the protection and erasure policy while the     */
/* buffer itself is still backed by a real sodium_malloc() region.     */
/* zero/release delegate to the real primitives so nothing leaks and   */
/* the recorded call order is fully deterministic.                     */
/* ------------------------------------------------------------------ */

#define STUB_EV_RO      1
#define STUB_EV_RW      2
#define STUB_EV_ZERO    3
#define STUB_EV_RELEASE 4
#define STUB_LOG_MAX    64

struct stub {
    int          ro_always_fail;
    int          ro_fail_left;
    int          rw_fail_left;
    int          ro_calls;
    int          rw_calls;
    int          zero_calls;
    int          release_calls;
    size_t       last_zero_len;
    int          log[STUB_LOG_MAX];
    int          log_count;
};

static struct stub g_stub;

static void
stub_reset(void)
{
    memset(&g_stub, 0, sizeof g_stub);
}

static void
stub_log(int event)
{
    if (g_stub.log_count < STUB_LOG_MAX) {
        g_stub.log[g_stub.log_count++] = event;
    }
}

static int
stub_protect_readonly(void *ptr, size_t size)
{
    (void) ptr;
    (void) size;
    stub_log(STUB_EV_RO);
    g_stub.ro_calls++;
    if (g_stub.ro_always_fail || g_stub.ro_fail_left > 0) {
        if (g_stub.ro_fail_left > 0) {
            g_stub.ro_fail_left--;
        }
        return -1;
    }
    return 0;
}

static int
stub_protect_readwrite(void *ptr, size_t size)
{
    (void) ptr;
    (void) size;
    stub_log(STUB_EV_RW);
    g_stub.rw_calls++;
    if (g_stub.rw_fail_left > 0) {
        g_stub.rw_fail_left--;
        return -1;
    }
    return 0;
}

static void
stub_zero(void *ptr, size_t size)
{
    stub_log(STUB_EV_ZERO);
    g_stub.zero_calls++;
    g_stub.last_zero_len = size;
    sodium_memzero(ptr, size);
}

static void
stub_release(void *ptr)
{
    stub_log(STUB_EV_RELEASE);
    g_stub.release_calls++;
    sodium_free(ptr);
}

static const sodium_secure_buffer_ops stub_ops = {
    stub_protect_readonly,
    stub_protect_readwrite,
    stub_zero,
    stub_release
};

/* ------------------------------------------------------------------ */
/* Recording wrappers around the real mprotect/memzero primitives for  */
/* the normal group: sodium_mprotect_*(), sodium_memzero() and         */
/* sodium_free() really run, and the calls are observable.             */
/* ------------------------------------------------------------------ */

struct real_rec {
    int    ro_calls;
    int    rw_calls;
    int    zero_calls;
    int    release_calls;
    int    last_ro_rc;
    int    last_rw_rc;
    size_t last_zero_len;
};

static struct real_rec g_real;

static int
real_protect_readonly(void *ptr, size_t size)
{
    (void) size;
    g_real.ro_calls++;
    g_real.last_ro_rc = sodium_mprotect_readonly(ptr);
    return g_real.last_ro_rc;
}

static int
real_protect_readwrite(void *ptr, size_t size)
{
    (void) size;
    g_real.rw_calls++;
    g_real.last_rw_rc = sodium_mprotect_readwrite(ptr);
    return g_real.last_rw_rc;
}

static void
real_zero(void *ptr, size_t size)
{
    g_real.zero_calls++;
    g_real.last_zero_len = size;
    sodium_memzero(ptr, size);
}

static void
real_release(void *ptr)
{
    g_real.release_calls++;
    sodium_free(ptr);
}

static const sodium_secure_buffer_ops real_ops = {
    real_protect_readonly,
    real_protect_readwrite,
    real_zero,
    real_release
};

/* Synthetic, self-made labels. No real keys. */
static const unsigned char tag_a[10] = {
    'T', 'A', 'S', 'K', '-', 'L', 'A', 'B', 'E', 'L'
};
static const unsigned char tag_b[6] = {
    'S', 'E', 'A', 'L', '-', 'B'
};
static const unsigned char tag_c[7] = {
    'R', 'E', 'U', 'S', 'E', '-', 'C'
};

/* ============================ normal ============================== */

static int
case_real_writable_sealed_view(void)
{
    sodium_secure_buffer      *buf;
    const unsigned char       *view;
    unsigned char              expected[16];
    size_t                     vlen = 999U;

    TASK_CHECK(sodium_init() >= 0);

    memset(&g_real, 0, sizeof g_real);
    memcpy(expected, tag_a, sizeof tag_a);
    memcpy(expected + sizeof tag_a, tag_b, sizeof tag_b);

    TASK_CHECK(sodium_secure_buffer_page_protection_available() == 1);

    buf = sodium_secure_buffer_alloc_with_ops(32U, &real_ops);
    TASK_CHECK(buf != NULL);
    TASK_CHECK(sodium_secure_buffer_capacity(buf) == 32U);
    TASK_CHECK(sodium_secure_buffer_length(buf) == 0U);
    TASK_CHECK(sodium_secure_buffer_is_sealed(buf) == 0);
    TASK_CHECK(sodium_secure_buffer_view(buf, NULL) == NULL);

    /* Allowed writes in the writable state, including zero-length. */
    TASK_CHECK(sodium_secure_buffer_append(buf, tag_a, sizeof tag_a) == 0);
    TASK_CHECK(sodium_secure_buffer_append(buf, NULL, 0U) == 0);
    TASK_CHECK(sodium_secure_buffer_append(buf, tag_b, sizeof tag_b) == 0);
    TASK_CHECK(sodium_secure_buffer_length(buf) == 16U);

    /* Only a successful read-only switch produces a view. */
    TASK_CHECK(sodium_secure_buffer_seal(buf) == 0);
    TASK_CHECK(g_real.ro_calls == 1 && g_real.last_ro_rc == 0);
    TASK_CHECK(sodium_secure_buffer_is_sealed(buf) == 1);

    view = sodium_secure_buffer_view(buf, &vlen);
    TASK_CHECK(view != NULL);
    TASK_CHECK(vlen == 16U);
    TASK_CHECK(sodium_secure_buffer_length(buf) == 16U);
    TASK_CHECK(sodium_secure_buffer_capacity(buf) == 32U);
    /* Logical read-only view covers exactly the sealed content. */
    TASK_CHECK(memcmp(view, expected, sizeof expected) == 0);

    /*
     * Appending while sealed is rejected before any write, so the
     * read-only memory is never actually touched.
     */
    TASK_CHECK(sodium_secure_buffer_append(buf, tag_c, 1U) ==
               SODIUM_SECURE_BUFFER_ERROR_STATE);
    TASK_CHECK(sodium_secure_buffer_length(buf) == 16U);

    /* Borrowed views block reset and destruction. */
    (void) sodium_secure_buffer_view(buf, NULL);
    TASK_CHECK(sodium_secure_buffer_reset(buf) ==
               SODIUM_SECURE_BUFFER_ERROR_BORROWED);
    TASK_CHECK(sodium_secure_buffer_free(buf) ==
               SODIUM_SECURE_BUFFER_ERROR_BORROWED);
    TASK_CHECK(g_real.release_calls == 0);

    TASK_CHECK(sodium_secure_buffer_return_view(buf) == 0);
    TASK_CHECK(sodium_secure_buffer_return_view(buf) ==
               SODIUM_SECURE_BUFFER_ERROR_STATE);

    /* Lift protection first, then erase the whole usable region. */
    TASK_CHECK(sodium_secure_buffer_reset(buf) == 0);
    TASK_CHECK(g_real.rw_calls == 1 && g_real.last_rw_rc == 0);
    TASK_CHECK(g_real.zero_calls == 1);
    TASK_CHECK(g_real.last_zero_len == 32U);
    TASK_CHECK(sodium_secure_buffer_length(buf) == 0U);
    TASK_CHECK(sodium_secure_buffer_is_sealed(buf) == 0);

    TASK_CHECK(sodium_secure_buffer_free(buf) == 0);
    TASK_CHECK(g_real.release_calls == 1);
    return 0;
}

static int
case_real_reuse_after_reset(void)
{
    sodium_secure_buffer *buf;
    const unsigned char  *view;
    size_t                vlen;

    TASK_CHECK(sodium_init() >= 0);

    memset(&g_real, 0, sizeof g_real);

    buf = sodium_secure_buffer_alloc_with_ops(24U, &real_ops);
    TASK_CHECK(buf != NULL);

    /* First fill/seal/borrow/reset cycle. */
    TASK_CHECK(sodium_secure_buffer_append(buf, tag_a, sizeof tag_a) == 0);
    TASK_CHECK(sodium_secure_buffer_seal(buf) == 0);
    view = sodium_secure_buffer_view(buf, &vlen);
    TASK_CHECK(view != NULL && vlen == sizeof tag_a);
    TASK_CHECK(memcmp(view, tag_a, sizeof tag_a) == 0);
    TASK_CHECK(sodium_secure_buffer_return_view(buf) == 0);
    TASK_CHECK(sodium_secure_buffer_reset(buf) == 0);
    TASK_CHECK(sodium_secure_buffer_length(buf) == 0U);

    /* Background recovery: the same buffer is back in service. */
    TASK_CHECK(sodium_secure_buffer_append(buf, tag_c, sizeof tag_c) == 0);
    TASK_CHECK(sodium_secure_buffer_length(buf) == sizeof tag_c);
    TASK_CHECK(sodium_secure_buffer_seal(buf) == 0);
    TASK_CHECK(g_real.ro_calls == 2);
    view = sodium_secure_buffer_view(buf, &vlen);
    TASK_CHECK(view != NULL && vlen == sizeof tag_c);
    TASK_CHECK(memcmp(view, tag_c, sizeof tag_c) == 0);
    TASK_CHECK(sodium_secure_buffer_return_view(buf) == 0);

    TASK_CHECK(sodium_secure_buffer_reset(buf) == 0);
    TASK_CHECK(g_real.rw_calls == 2);
    TASK_CHECK(g_real.zero_calls == 2);
    TASK_CHECK(g_real.last_zero_len == 24U);
    TASK_CHECK(sodium_secure_buffer_free(buf) == 0);
    TASK_CHECK(g_real.release_calls == 1);
    return 0;
}

/* =========================== boundary ============================= */

static int
case_stub_seal_failure_then_retry(void)
{
    sodium_secure_buffer *buf;
    size_t                dummy_len = 1U;

    TASK_CHECK(sodium_init() >= 0);

    stub_reset();
    g_stub.ro_fail_left = 1; /* first read-only switch fails */

    buf = sodium_secure_buffer_alloc_with_ops(16U, &stub_ops);
    TASK_CHECK(buf != NULL);
    TASK_CHECK(sodium_secure_buffer_append(buf, tag_a, sizeof tag_a) == 0);

    /* Failed seal: object stays with the caller, nothing released. */
    TASK_CHECK(sodium_secure_buffer_seal(buf) ==
               SODIUM_SECURE_BUFFER_ERROR_PROTECT);
    TASK_CHECK(g_stub.ro_calls == 1);
    TASK_CHECK(g_stub.zero_calls == 0);
    TASK_CHECK(g_stub.release_calls == 0);
    TASK_CHECK(g_stub.log_count == 1);
    TASK_CHECK(g_stub.log[0] == STUB_EV_RO);
    TASK_CHECK(sodium_secure_buffer_is_sealed(buf) == 0);

    /* Failed state: appends disabled, old views invalid, no free. */
    TASK_CHECK(sodium_secure_buffer_append(buf, tag_b, 1U) ==
               SODIUM_SECURE_BUFFER_ERROR_STATE);
    TASK_CHECK(sodium_secure_buffer_view(buf, &dummy_len) == NULL);
    TASK_CHECK(sodium_secure_buffer_free(buf) ==
               SODIUM_SECURE_BUFFER_ERROR_STATE);
    TASK_CHECK(g_stub.release_calls == 0);

    /* Explicit retry enters the erasable state without erasing. */
    TASK_CHECK(sodium_secure_buffer_recover(buf) == 0);
    TASK_CHECK(g_stub.rw_calls == 1);
    TASK_CHECK(g_stub.zero_calls == 0);
    TASK_CHECK(g_stub.log_count == 2);
    TASK_CHECK(g_stub.log[1] == STUB_EV_RW);

    /* Retry succeeded: normal operation resumes. */
    TASK_CHECK(sodium_secure_buffer_append(buf, tag_b, sizeof tag_b) == 0);
    TASK_CHECK(sodium_secure_buffer_length(buf) ==
               sizeof tag_a + sizeof tag_b);
    TASK_CHECK(sodium_secure_buffer_seal(buf) == 0);
    TASK_CHECK(g_stub.ro_calls == 2);
    TASK_CHECK(sodium_secure_buffer_return_view(buf) ==
               SODIUM_SECURE_BUFFER_ERROR_STATE);
    (void) sodium_secure_buffer_view(buf, NULL);
    TASK_CHECK(sodium_secure_buffer_return_view(buf) == 0);

    TASK_CHECK(sodium_secure_buffer_free(buf) == 0);
    TASK_CHECK(g_stub.zero_calls == 1);
    TASK_CHECK(g_stub.release_calls == 1);
    TASK_CHECK(g_stub.log[g_stub.log_count - 2] == STUB_EV_ZERO);
    TASK_CHECK(g_stub.log[g_stub.log_count - 1] == STUB_EV_RELEASE);
    return 0;
}

static int
case_stub_reset_lift_failure_keeps_ownership(void)
{
    sodium_secure_buffer *buf;

    TASK_CHECK(sodium_init() >= 0);
    stub_reset();

    buf = sodium_secure_buffer_alloc_with_ops(16U, &stub_ops);
    TASK_CHECK(buf != NULL);
    TASK_CHECK(sodium_secure_buffer_append(buf, tag_a, sizeof tag_a) == 0);
    TASK_CHECK(sodium_secure_buffer_seal(buf) == 0);
    (void) sodium_secure_buffer_view(buf, NULL);
    TASK_CHECK(sodium_secure_buffer_return_view(buf) == 0);

    /* The protection lift during reset fails once. */
    g_stub.rw_fail_left = 1;
    TASK_CHECK(sodium_secure_buffer_reset(buf) ==
               SODIUM_SECURE_BUFFER_ERROR_PROTECT);

    /* No erase, no release, no cleanup claim after a failed lift. */
    TASK_CHECK(g_stub.rw_calls == 1);
    TASK_CHECK(g_stub.zero_calls == 0);
    TASK_CHECK(g_stub.release_calls == 0);
    TASK_CHECK(g_stub.log[g_stub.log_count - 1] == STUB_EV_RW);

    /* Destruction is refused while the failure is unresolved. */
    TASK_CHECK(sodium_secure_buffer_free(buf) ==
               SODIUM_SECURE_BUFFER_ERROR_STATE);
    TASK_CHECK(g_stub.release_calls == 0);

    /* Retry the lift, then cleanup is allowed and ordered correctly. */
    TASK_CHECK(sodium_secure_buffer_recover(buf) == 0);
    TASK_CHECK(g_stub.rw_calls == 2);
    TASK_CHECK(sodium_secure_buffer_append(buf, tag_b, 1U) == 0);
    TASK_CHECK(sodium_secure_buffer_free(buf) == 0);
    TASK_CHECK(g_stub.zero_calls == 1);
    TASK_CHECK(g_stub.release_calls == 1);
    TASK_CHECK(g_stub.log[g_stub.log_count - 2] == STUB_EV_ZERO);
    TASK_CHECK(g_stub.log[g_stub.log_count - 1] == STUB_EV_RELEASE);
    return 0;
}

static int
case_stub_capacity_limit_and_borrow_rejection(void)
{
    sodium_secure_buffer *buf;
    const unsigned char  *view;
    unsigned char         slot[8];

    TASK_CHECK(sodium_init() >= 0);

    stub_reset();

    buf = sodium_secure_buffer_alloc_with_ops(8U, &stub_ops);
    TASK_CHECK(buf != NULL);
    memset(slot, 0x5a, sizeof slot);

    /* Fill exactly to capacity. */
    TASK_CHECK(sodium_secure_buffer_append(buf, slot, 4U) == 0);
    TASK_CHECK(sodium_secure_buffer_append(buf, slot, 4U) == 0);
    TASK_CHECK(sodium_secure_buffer_length(buf) == 8U);

    /* Capacity is checked first; the failed append grows nothing. */
    TASK_CHECK(sodium_secure_buffer_append(buf, slot, 1U) ==
               SODIUM_SECURE_BUFFER_ERROR_WOULD_EXCEED);
    TASK_CHECK(sodium_secure_buffer_length(buf) == 8U);
    TASK_CHECK(sodium_secure_buffer_append(buf, NULL, 0U) == 0);
    TASK_CHECK(sodium_secure_buffer_length(buf) == 8U);

    TASK_CHECK(sodium_secure_buffer_seal(buf) == 0);
    view = sodium_secure_buffer_view(buf, NULL);
    TASK_CHECK(view != NULL);

    /* An unreturned borrow explicitly rejects reset and destruction. */
    TASK_CHECK(sodium_secure_buffer_reset(buf) ==
               SODIUM_SECURE_BUFFER_ERROR_BORROWED);
    TASK_CHECK(sodium_secure_buffer_free(buf) ==
               SODIUM_SECURE_BUFFER_ERROR_BORROWED);
    TASK_CHECK(g_stub.zero_calls == 0);
    TASK_CHECK(g_stub.release_calls == 0);
    TASK_CHECK(g_stub.log_count == 1);
    TASK_CHECK(g_stub.log[0] == STUB_EV_RO);

    TASK_CHECK(sodium_secure_buffer_return_view(buf) == 0);
    TASK_CHECK(sodium_secure_buffer_free(buf) == 0);
    TASK_CHECK(g_stub.log_count == 4);
    TASK_CHECK(g_stub.log[0] == STUB_EV_RO);
    TASK_CHECK(g_stub.log[1] == STUB_EV_RW);
    TASK_CHECK(g_stub.log[2] == STUB_EV_ZERO);
    TASK_CHECK(g_stub.log[3] == STUB_EV_RELEASE);
    TASK_CHECK(g_stub.release_calls == 1);
    return 0;
}

static int
case_stub_zero_length_commits(void)
{
    sodium_secure_buffer *buf;
    const unsigned char  *view;
    size_t                vlen = 999U;

    TASK_CHECK(sodium_init() >= 0);

    stub_reset();

    buf = sodium_secure_buffer_alloc_with_ops(4U, &stub_ops);
    TASK_CHECK(buf != NULL);
    TASK_CHECK(sodium_secure_buffer_append(buf, NULL, 0U) == 0);
    TASK_CHECK(sodium_secure_buffer_append(buf, tag_a, 0U) == 0);
    TASK_CHECK(sodium_secure_buffer_length(buf) == 0U);

    /* A zero-length region can still be sealed and borrowed. */
    TASK_CHECK(sodium_secure_buffer_seal(buf) == 0);
    TASK_CHECK(sodium_secure_buffer_is_sealed(buf) == 1);
    view = sodium_secure_buffer_view(buf, &vlen);
    TASK_CHECK(view != NULL);
    TASK_CHECK(vlen == 0U);
    TASK_CHECK(sodium_secure_buffer_return_view(buf) == 0);
    TASK_CHECK(sodium_secure_buffer_free(buf) == 0);
    TASK_CHECK(g_stub.last_zero_len == 4U);
    TASK_CHECK(g_stub.release_calls == 1);
    return 0;
}

/* ========================= compatibility ========================== */

static int
case_raw_sodium_abi_unchanged(void)
{
    unsigned char *p;

    TASK_CHECK(sodium_init() >= 0);
    /* The pre-existing sodium_malloc/free ABI and behavior are intact. */
    p = sodium_allocarray(3U, 7U);
    TASK_CHECK(p != NULL);
    memset(p, 0x75, 21);
    TASK_CHECK(sodium_mprotect_readonly(p) == 0);
    TASK_CHECK(p[20] == 0x75);
    TASK_CHECK(sodium_mprotect_readwrite(p) == 0);
    sodium_memzero(p, 21);
    TASK_CHECK(sodium_is_zero(p, 21) == 1);
    sodium_free(p);
    sodium_free(NULL); /* documented no-op */
    return 0;
}

static int
case_protection_unavailable_simulation(void)
{
    sodium_secure_buffer      *buf;
    const sodium_secure_buffer_ops no_protect_ops = {
        stub_protect_readonly,
        stub_protect_readwrite,
        stub_zero,
        stub_release
    };

    TASK_CHECK(sodium_init() >= 0);

    stub_reset();
    g_stub.ro_always_fail = 1; /* models a platform that cannot seal */

    /*
     * This build does have page protection; the failing double stands
     * in for a platform where sodium_secure_buffer_page_protection_
     * available() returns 0. The observable contract is the same: a
     * seal is never announced as successful.
     */
    TASK_CHECK(sodium_secure_buffer_page_protection_available() == 1);

    buf = sodium_secure_buffer_alloc_with_ops(16U, &no_protect_ops);
    TASK_CHECK(buf != NULL);
    TASK_CHECK(sodium_secure_buffer_append(buf, tag_a, sizeof tag_a) == 0);
    TASK_CHECK(sodium_secure_buffer_seal(buf) ==
               SODIUM_SECURE_BUFFER_ERROR_PROTECT);
    TASK_CHECK(sodium_secure_buffer_is_sealed(buf) == 0);
    TASK_CHECK(sodium_secure_buffer_view(buf, NULL) == NULL);

    /* The caller retains ownership; nothing was released on failure. */
    TASK_CHECK(sodium_secure_buffer_free(buf) ==
               SODIUM_SECURE_BUFFER_ERROR_STATE);
    TASK_CHECK(g_stub.release_calls == 0);

    /* Recover, then the region can be erased and released exactly once. */
    TASK_CHECK(sodium_secure_buffer_recover(buf) == 0);
    TASK_CHECK(sodium_secure_buffer_free(buf) == 0);
    TASK_CHECK(g_stub.zero_calls == 1);
    TASK_CHECK(g_stub.release_calls == 1);
    return 0;
}

static int
case_zero_capacity_and_ops_validation(void)
{
    sodium_secure_buffer     *buf;
    sodium_secure_buffer_ops  partial = stub_ops;

    TASK_CHECK(sodium_init() >= 0);

    buf = sodium_secure_buffer_alloc(0U);
    TASK_CHECK(buf != NULL);
    TASK_CHECK(sodium_secure_buffer_capacity(buf) == 0U);
    TASK_CHECK(sodium_secure_buffer_append(buf, NULL, 0U) == 0);
    TASK_CHECK(sodium_secure_buffer_append(buf, tag_a, 1U) ==
               SODIUM_SECURE_BUFFER_ERROR_WOULD_EXCEED);
    TASK_CHECK(sodium_secure_buffer_free(buf) == 0);

    /* An incomplete ops table is rejected rather than crashing later. */
    partial.zero = NULL;
    TASK_CHECK(sodium_secure_buffer_alloc_with_ops(8U, &partial) == NULL);
    return 0;
}

/* ========================== registration ========================== */

const struct task_case task_cases[] = {
    { "normal", "real_writable_sealed_view",       case_real_writable_sealed_view },
    { "normal", "real_reuse_after_reset",          case_real_reuse_after_reset },
    { "boundary", "stub_seal_failure_then_retry",  case_stub_seal_failure_then_retry },
    { "boundary", "stub_reset_lift_failure",       case_stub_reset_lift_failure_keeps_ownership },
    { "boundary", "stub_capacity_and_borrow",      case_stub_capacity_limit_and_borrow_rejection },
    { "boundary", "stub_zero_length_commits",      case_stub_zero_length_commits },
    { "compatibility", "raw_sodium_abi_unchanged", case_raw_sodium_abi_unchanged },
    { "compatibility", "protection_unavailable",   case_protection_unavailable_simulation },
    { "compatibility", "zero_capacity_ops_check",  case_zero_capacity_and_ops_validation }
};

const size_t task_case_count = sizeof task_cases / sizeof task_cases[0];

/*
 * Standalone fallback so `task_checks/run.sh target` links and runs the
 * same cases without a separate main. The review build attaches
 * task_review/driver.c, whose strong main() and task_check() override
 * these weak definitions; on its own, this harness still proves every
 * case executes assertions before printing the completion marker.
 */
#if defined(__clang__) || defined(__GNUC__)

static unsigned standalone_checks;

__attribute__((weak)) int
task_check(int value, const char *expr, const char *file, int line)
{
    ++standalone_checks;
    if (!value) {
        fprintf(stderr, "FAIL %s:%d %s\n", file, line, expr);
    }
    return value;
}

__attribute__((weak)) int
main(void)
{
    static const char *groups[] = { "normal", "boundary", "compatibility" };
    size_t g, i;

    if (sodium_init() < 0) {
        return 1;
    }
    for (g = 0; g < sizeof groups / sizeof groups[0]; ++g) {
        unsigned ran = 0U;
        for (i = 0; i < task_case_count; ++i) {
            if (strcmp(groups[g], task_cases[i].group) != 0) {
                continue;
            }
            standalone_checks = 0U;
            if (task_cases[i].run() != 0 || standalone_checks == 0U) {
                return 2;
            }
            printf("CASE %s %s checks=%u\n", groups[g],
                   task_cases[i].name, standalone_checks);
            ++ran;
        }
        if (ran == 0U) {
            return 3;
        }
        printf("GROUP %s cases=%u COMPLETE\n", groups[g], ran);
    }
    puts("TASK_TARGET_STANDALONE_OK");
    return 0;
}

#endif
