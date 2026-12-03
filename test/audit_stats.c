/* ----------------------------------------------------------------------------
Regression for the structured release-check audit window (`mi_audit_*`).

Registration follows task_support/README.md: `task_cases` / `task_case_count`
with the required groups `ownership`, `policy`, `replay`; the shared driver
provides `main`.

The ownership group uses only legitimate allocations, real cross-thread
returns and two fixed barriers to verify unique heap/generation attribution of
the ending worker thread. The policy group feeds finite enum results through
the in-layer pure recording seam and the pure classifier (default and custom
policies); no allocator memory is corrupted to manufacture samples.
-----------------------------------------------------------------------------*/

#include "task_support/check.h"

#include "mimalloc.h"
#include "mimalloc/audit_stats.h"

#include <pthread.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// ---------------------------------------------------------------------------
// Small test infrastructure
// ---------------------------------------------------------------------------

/* A fixed-count reusable barrier (macOS has no pthread_barrier). */
typedef struct task_barrier_s {
  pthread_mutex_t lock;
  pthread_cond_t  cond;
  int parties;
  int phase;
  int waiting;
} task_barrier_t;

static void task_barrier_init(task_barrier_t* b, int parties) {
  pthread_mutex_init(&b->lock, NULL);
  pthread_cond_init(&b->cond, NULL);
  b->parties = parties;
  b->phase = 0;
  b->waiting = 0;
}

static void task_barrier_destroy(task_barrier_t* b) {
  pthread_mutex_destroy(&b->lock);
  pthread_cond_destroy(&b->cond);
}

static void task_barrier_wait(task_barrier_t* b) {
  pthread_mutex_lock(&b->lock);
  const int my_phase = b->phase;
  b->waiting++;
  if (b->waiting == b->parties) {
    b->waiting = 0;
    b->phase++;
    pthread_cond_broadcast(&b->cond);
  }
  else {
    while (b->phase == my_phase) pthread_cond_wait(&b->cond, &b->lock);
  }
  pthread_mutex_unlock(&b->lock);
}

/* Two-phase range read: query the required row count, allocate with the C
   runtime (the library hot path itself never allocates), then read. */
static mi_audit_row_t* audit_read_all(mi_audit_cursor_t start, mi_audit_cursor_t end, size_t* out_n) {
  size_t needed = 0;
  mi_audit_status_t st = mi_audit_read(start, end, NULL, 0, &needed);
  if (st != MI_AUDIT_OK && st != MI_AUDIT_ERR_NEED_CAPACITY) {
    printf("audit_read_all: count failed status=%d\n", (int)st);
    *out_n = 0;
    return NULL;
  }
  mi_audit_row_t* rows = (mi_audit_row_t*)calloc(needed ? needed : 1, sizeof(mi_audit_row_t));
  if (rows == NULL) { *out_n = 0; return NULL; }
  size_t got = 0;
  st = mi_audit_read(start, end, rows, needed, &got);
  if (st != MI_AUDIT_OK) {
    printf("audit_read_all: read failed status=%d\n", (int)st);
    free(rows);
    *out_n = 0;
    return NULL;
  }
  *out_n = got;
  return rows;
}

static const mi_audit_row_t* audit_find_row(const mi_audit_row_t* rows, size_t n,
                                            uint64_t heap_id, uint64_t generation) {
  for (size_t i = 0; i < n; i++) {
    if (rows[i].heap_id == heap_id && rows[i].generation == generation) return &rows[i];
  }
  return NULL;
}

static uint64_t audit_sum_outcome(const mi_audit_row_t* r, mi_audit_outcome_t o) {
  return r ? r->outcome[o] : 0;
}

/* Error callback capture used by the policy/ordering checks. */
typedef struct task_err_capture_s {
  int calls;
  int last_err;
  uint64_t active_total_at_callback;
} task_err_capture_t;

static void task_error_callback(int err, void* arg) {
  task_err_capture_t* cap = (task_err_capture_t*)arg;
  cap->calls++;
  cap->last_err = err;
  /* The audit record for the dispatched check must already be visible. */
  cap->active_total_at_callback = mi_audit_active_total();
}

static int policy_expect(int err, int secure_build, int has_cb, int guaranteed,
                         mi_audit_policy_t want, const char* what) {
  const mi_audit_policy_t got = mi_audit_classify_policy(err, secure_build, has_cb, guaranteed);
  if (got != want) {
    printf("policy %s: err=%d secure=%d cb=%d guar=%d -> got %d want %d\n",
           what, err, secure_build, has_cb, guaranteed, (int)got, (int)want);
    return 0;
  }
  return 1;
}

// ---------------------------------------------------------------------------
// Group: ownership -- real allocations, cross-thread returns, two barriers
// ---------------------------------------------------------------------------

#define OWN_K 16

typedef struct own_worker_s {
  mi_heap_t*       heap;
  void*            ptrs[OWN_K];
  task_barrier_t*  b1;   /* allocation published */
  task_barrier_t*  b2;   /* cross-thread window closed; local returns start */
} own_worker_t;

static void* own_worker_main(void* arg) {
  own_worker_t* w = (own_worker_t*)arg;
  for (int i = 0; i < OWN_K; i++) {
    w->ptrs[i] = mi_heap_malloc(w->heap, 64);
  }
  task_barrier_wait(w->b1);          /* barrier 1: allocations are published */
  task_barrier_wait(w->b2);          /* barrier 2: main finished cross returns + boundary */
  /* These returns happen after the first sampling boundary -> later window. */
  for (int i = OWN_K / 2; i < OWN_K; i++) mi_free(w->ptrs[i]);
  /* Stop recording before the thread's theap exit tears down metadata so the
     counted events are exactly the release checks above; the theap-exit and
     stats-merge paths never feed the audit window anyway. */
  mi_audit_close();
  return NULL;
}

static int task_case_ownership_unique(void) {
  (void)mi_heap_main();  // ensure the allocator (and audit init) is up
  TASK_CHECK(mi_audit_generation_slots() == (unsigned)MI_AUDIT_GEN_SLOTS);
  TASK_CHECK(mi_audit_open() == MI_AUDIT_OK);
  TASK_CHECK(mi_audit_is_open());

  const uint64_t main_id = mi_audit_heap_id(mi_heap_main());
  mi_heap_t* const h = mi_heap_new();
  TASK_CHECK(h != NULL);
  const uint64_t hid = mi_audit_heap_id(h);
  /* The library sequence of the process main heap may be 0 (counter starts at
     zero and fetch_add returns the old value); every heap still gets a unique
     library number. */
  TASK_CHECK(hid != main_id);
  printf("ownership heap ids: main=%llu worker=%llu slots=%u\n",
         (unsigned long long)main_id, (unsigned long long)hid, mi_audit_generation_slots());

  /* A few ordinary main-heap returns give a second real library heap number. */
  void* main_ptrs[4];
  for (int i = 0; i < 4; i++) main_ptrs[i] = mi_malloc(64);
  for (int i = 0; i < 4; i++) mi_free(main_ptrs[i]);

  task_barrier_t b1, b2;
  task_barrier_init(&b1, 2);
  task_barrier_init(&b2, 2);
  own_worker_t w;
  memset(&w, 0, sizeof(w));
  w.heap = h;
  w.b1 = &b1;
  w.b2 = &b2;

  pthread_t thread;
  TASK_CHECK(pthread_create(&thread, NULL, own_worker_main, &w) == 0);

  task_barrier_wait(&b1);  /* barrier 1 */

  /* Cross-thread returns: main frees blocks allocated by the worker's theap. */
  for (int i = 0; i < OWN_K / 2; i++) mi_free(w.ptrs[i]);

  /* Actively divide the sampling boundary after the cross-thread returns. */
  const mi_audit_cursor_t c0 = mi_audit_cursor_start();
  const mi_audit_cursor_t c1 = mi_audit_boundary();
  TASK_CHECK(c1.gen == 1 && c1.slot == 0);

  task_barrier_wait(&b2);  /* barrier 2 releases the worker's local returns */
  TASK_CHECK(pthread_join(thread, NULL) == 0);  /* worker theap exits during join */

  const mi_audit_cursor_t c2 = mi_audit_boundary();
  TASK_CHECK(c2.gen == 2);

  /* Window 1: the four main-heap returns + the eight cross-thread returns,
     each attributed to the object's owning library heap at decision time. */
  size_t n1 = 0;
  mi_audit_row_t* r1 = audit_read_all(c0, c1, &n1);
  TASK_CHECK(r1 != NULL && n1 >= 2);

  const mi_audit_row_t* rh1 = audit_find_row(r1, n1, hid, 1);
  TASK_CHECK(rh1 != NULL);
  if (rh1 != NULL) {
    TASK_CHECK(rh1->checks[MI_AUDIT_CHECK_PADDING] == (uint64_t)(OWN_K / 2));
    TASK_CHECK(rh1->checks[MI_AUDIT_CHECK_FREELIST_DF] == 0);
    TASK_CHECK(audit_sum_outcome(rh1, MI_AUDIT_OUTCOME_PASS) == (uint64_t)(OWN_K / 2));
    TASK_CHECK(audit_sum_outcome(rh1, MI_AUDIT_OUTCOME_REJECT) == 0);
    TASK_CHECK(audit_sum_outcome(rh1, MI_AUDIT_OUTCOME_INDETERMINATE) == 0);
  }
  const mi_audit_row_t* rm1 = audit_find_row(r1, n1, main_id, 1);
  TASK_CHECK(rm1 != NULL);
  if (rm1 != NULL) {
    TASK_CHECK(rm1->checks[MI_AUDIT_CHECK_PADDING] == 4);
    TASK_CHECK(audit_sum_outcome(rm1, MI_AUDIT_OUTCOME_PASS) == 4);
  }
  /* Every external row carries a library heap number and the generation. */
  for (size_t i = 0; i < n1; i++) {
    TASK_CHECK(r1[i].generation == 1);
    TASK_CHECK(r1[i].heap_id == main_id || r1[i].heap_id == hid);
  }

  /* Window 2: the worker's eight local (late) returns must land only here. */
  size_t n2 = 0;
  mi_audit_row_t* r2 = audit_read_all(c1, c2, &n2);
  TASK_CHECK(r2 != NULL && n2 >= 1);
  const mi_audit_row_t* rh2 = audit_find_row(r2, n2, hid, 2);
  TASK_CHECK(rh2 != NULL);
  if (rh2 != NULL) {
    TASK_CHECK(rh2->checks[MI_AUDIT_CHECK_PADDING] == (uint64_t)(OWN_K / 2));
    TASK_CHECK(audit_sum_outcome(rh2, MI_AUDIT_OUTCOME_PASS) == (uint64_t)(OWN_K / 2));
    TASK_CHECK(audit_sum_outcome(rh2, MI_AUDIT_OUTCOME_REJECT) == 0);
  }
  /* The late returns must not have been added to the earlier window. */
  TASK_CHECK(audit_find_row(r1, n1, hid, 2) == NULL);

  /* Unique attribution over the whole interval: exactly OWN_K settlements for
     the worker heap, split across the two generations -- no double counting
     from cross-thread handoff or the ending theap/statistics merge. */
  uint64_t hid_pass_total = 0;
  if (rh1 != NULL) hid_pass_total += audit_sum_outcome(rh1, MI_AUDIT_OUTCOME_PASS);
  if (rh2 != NULL) hid_pass_total += audit_sum_outcome(rh2, MI_AUDIT_OUTCOME_PASS);
  TASK_CHECK(hid_pass_total == (uint64_t)OWN_K);

  /* Repeated reads of the same cursor pair are identical while retained. */
  size_t n1b = 0;
  mi_audit_row_t* r1b = audit_read_all(c0, c1, &n1b);
  TASK_CHECK(r1b != NULL && n1b == n1);
  if (r1b != NULL && n1b == n1) {
    TASK_CHECK(memcmp(r1, r1b, n1 * sizeof(mi_audit_row_t)) == 0);
  }

  free(r1); free(r1b); free(r2);
  task_barrier_destroy(&b1);
  task_barrier_destroy(&b2);

  /* Recording was closed by the worker; cleanup runs outside the window and
     must not change the recorded counts. */
  TASK_CHECK(!mi_audit_is_open());
  mi_heap_destroy(h);
  return 0;
}

// ---------------------------------------------------------------------------
// Group: policy -- finite enum classification and real dispatch ordering
// ---------------------------------------------------------------------------

static int task_case_policy_enum_table(void) {
  /* The linked target library is the non-secure release build with padding. */
  TASK_CHECK(mi_audit_build_secure() == 0);
  TASK_CHECK(mi_audit_build_padding() == 1);
  TASK_CHECK(mi_audit_default_terminates(EAGAIN) == 0);
  TASK_CHECK(mi_audit_default_terminates(EFAULT) == 0);

  /* Secure build + EFAULT => built-in termination, even with a callback that
     returns (the secure dispatch aborts after the handler). */
  TASK_CHECK(policy_expect(EFAULT, 1, 1, 0, MI_AUDIT_POLICY_BUILTIN_TERMINATE, "secure-efault-cb"));
  TASK_CHECK(policy_expect(EFAULT, 1, 0, 0, MI_AUDIT_POLICY_BUILTIN_TERMINATE, "secure-efault-default"));
  /* Secure build but EAGAIN has no static abort guarantee. */
  TASK_CHECK(policy_expect(EAGAIN, 1, 0, 0, MI_AUDIT_POLICY_DEFAULT, "secure-eagain-default"));

  /* Non-secure build, no custom callback: mark the actual default policy. */
  TASK_CHECK(policy_expect(EFAULT, 0, 0, 0, MI_AUDIT_POLICY_DEFAULT, "plain-efault-default"));
  TASK_CHECK(policy_expect(EAGAIN, 0, 0, 0, MI_AUDIT_POLICY_DEFAULT, "plain-eagain-default"));

  /* Custom callback without a static guarantee => decided by the callback. */
  TASK_CHECK(policy_expect(EFAULT, 0, 1, 0, MI_AUDIT_POLICY_CALLBACK, "custom-efault"));
  TASK_CHECK(policy_expect(EAGAIN, 0, 1, 0, MI_AUDIT_POLICY_CALLBACK, "custom-eagain"));

  /* An explicit static termination guarantee (e.g. secure EFAULT) wins. */
  TASK_CHECK(policy_expect(EFAULT, 0, 1, 1, MI_AUDIT_POLICY_BUILTIN_TERMINATE, "guaranteed"));

  /* Pass / no-dispatch events carry no error policy. */
  TASK_CHECK(policy_expect(0, 0, 0, 0, MI_AUDIT_POLICY_NONE, "pass"));
  return 0;
}

static int task_case_policy_real_default(void) {
  TASK_CHECK(mi_audit_open() == MI_AUDIT_OK);
  const uint64_t main_id = mi_audit_heap_id(mi_heap_main());

  /* A genuine double free of a legitimate allocation is detected by the real
     padding check (the canary is marked freed on the first free); no memory is
     corrupted. With no custom callback the record uses the actual default
     policy of this non-secure release build (report and reject the free). */
  void* p[4];
  for (int i = 0; i < 4; i++) p[i] = mi_malloc(32);
  mi_free(p[0]);   /* first free: padding check passes */
  mi_free(p[0]);   /* second free: EAGAIN double-free rejection */
  for (int i = 1; i < 4; i++) mi_free(p[i]);

  const mi_audit_cursor_t c0 = mi_audit_cursor_start();
  const mi_audit_cursor_t c1 = mi_audit_boundary();
  size_t n = 0;
  mi_audit_row_t* rows = audit_read_all(c0, c1, &n);
  TASK_CHECK(rows != NULL && n >= 1);
  const mi_audit_row_t* r = audit_find_row(rows, n, main_id, 1);
  TASK_CHECK(r != NULL);
  if (r != NULL) {
    TASK_CHECK(r->checks[MI_AUDIT_CHECK_PADDING] == 5);
    TASK_CHECK(r->checks[MI_AUDIT_CHECK_FREELIST_DF] == 0);
    TASK_CHECK(r->outcome[MI_AUDIT_OUTCOME_PASS] == 4);
    TASK_CHECK(r->outcome[MI_AUDIT_OUTCOME_REJECT] == 1);
    TASK_CHECK(r->outcome[MI_AUDIT_OUTCOME_INDETERMINATE] == 0);
    TASK_CHECK(r->policy[MI_AUDIT_POLICY_DEFAULT] == 1);
    TASK_CHECK(r->policy[MI_AUDIT_POLICY_CALLBACK] == 0);
    TASK_CHECK(r->policy[MI_AUDIT_POLICY_BUILTIN_TERMINATE] == 0);
    /* The three passing frees plus the pass part of... policy NONE counts the
       four pass settlements. */
    TASK_CHECK(r->policy[MI_AUDIT_POLICY_NONE] == 4);
  }
  free(rows);
  return 0;
}

static int task_case_policy_custom_callback_order(void) {
  TASK_CHECK(mi_audit_open() == MI_AUDIT_OK);

  task_err_capture_t cap;
  memset(&cap, 0, sizeof(cap));
  mi_register_error(&task_error_callback, &cap);

  void* q[2];
  q[0] = mi_malloc(48);
  q[1] = mi_malloc(48);
  TASK_CHECK(q[0] != NULL && q[1] != NULL);
  mi_free(q[0]);   /* pass */
  mi_free(q[0]);   /* double free -> EAGAIN dispatched after recording */
  mi_free(q[1]);   /* pass cleanup */

  mi_register_error(NULL, NULL);  /* restore the default dispatch */

  /* The existing error scheduling is unchanged: the callback saw EAGAIN. */
  TASK_CHECK(cap.calls >= 1);
  TASK_CHECK(cap.last_err == EAGAIN);
  /* Recording completed before the callback ran: the active window already
     contains the first pass and the rejected settlement. */
  TASK_CHECK(cap.active_total_at_callback >= 2);

  const uint64_t main_id = mi_audit_heap_id(mi_heap_main());
  const mi_audit_cursor_t c0 = mi_audit_cursor_start();
  const mi_audit_cursor_t c1 = mi_audit_boundary();
  size_t n = 0;
  mi_audit_row_t* rows = audit_read_all(c0, c1, &n);
  TASK_CHECK(rows != NULL && n >= 1);
  const mi_audit_row_t* r = audit_find_row(rows, n, main_id, 1);
  TASK_CHECK(r != NULL);
  if (r != NULL) {
    TASK_CHECK(r->outcome[MI_AUDIT_OUTCOME_REJECT] == 1);
    TASK_CHECK(r->policy[MI_AUDIT_POLICY_CALLBACK] == 1);
    TASK_CHECK(r->policy[MI_AUDIT_POLICY_DEFAULT] == 0);
    TASK_CHECK(r->policy[MI_AUDIT_POLICY_BUILTIN_TERMINATE] == 0);
  }
  free(rows);
  return 0;
}

static int task_case_policy_toggle_dispatch(void) {
  TASK_CHECK(mi_audit_open() == MI_AUDIT_OK);

  task_err_capture_t cap;
  memset(&cap, 0, sizeof(cap));
  mi_register_error(&task_error_callback, &cap);

  /* Close recording: checks and error dispatch must keep working exactly. */
  TASK_CHECK(mi_audit_close() == MI_AUDIT_OK);
  TASK_CHECK(!mi_audit_is_open());

  void* r = mi_malloc(64);
  TASK_CHECK(r != NULL);
  mi_free(r);   /* real padding check runs, but is not recorded */
  mi_free(r);   /* real double-free check dispatches EAGAIN to the callback */

  mi_register_error(NULL, NULL);
  TASK_CHECK(cap.calls == 1);
  TASK_CHECK(cap.last_err == EAGAIN);

  /* Reopening resets the window; the closed-period settlements are absent. */
  TASK_CHECK(mi_audit_open() == MI_AUDIT_OK);
  const mi_audit_cursor_t c0 = mi_audit_cursor_start();
  const mi_audit_cursor_t c1 = mi_audit_boundary();
  size_t n = 99;
  mi_audit_row_t* rows = audit_read_all(c0, c1, &n);
  TASK_CHECK(rows != NULL);
  TASK_CHECK(n == 0);
  free(rows);
  return 0;
}

// ---------------------------------------------------------------------------
// Group: replay -- cursors, deterministic replay, eviction, capacity, saturation
// ---------------------------------------------------------------------------

static int task_case_replay_window(void) {
  TASK_CHECK(mi_audit_open() == MI_AUDIT_OK);
  const mi_audit_cursor_t c0 = mi_audit_cursor_start();
  TASK_CHECK(c0.gen == 0);

  /* Generation 1: finite enum results via the pure recording seam. */
  TASK_CHECK(mi_audit_inject(MI_AUDIT_CHECK_PADDING, MI_AUDIT_OUTCOME_PASS, 0, 101, 0, 0) == MI_AUDIT_OK);
  TASK_CHECK(mi_audit_inject(MI_AUDIT_CHECK_PADDING, MI_AUDIT_OUTCOME_PASS, 0, 101, 0, 0) == MI_AUDIT_OK);
  TASK_CHECK(mi_audit_inject(MI_AUDIT_CHECK_PADDING, MI_AUDIT_OUTCOME_REJECT, EAGAIN, 101, 0, 0) == MI_AUDIT_OK);
  TASK_CHECK(mi_audit_inject(MI_AUDIT_CHECK_FREELIST_DF, MI_AUDIT_OUTCOME_PASS, 0, 101, 0, 0) == MI_AUDIT_OK);
  /* An indeterminate enum result is its own bucket. */
  TASK_CHECK(mi_audit_inject(MI_AUDIT_CHECK_FREELIST_DF, MI_AUDIT_OUTCOME_INDETERMINATE, 0, 101, 0, 0) == MI_AUDIT_OK);

  const mi_audit_cursor_t c1 = mi_audit_boundary();
  TASK_CHECK(c1.gen == 1);

  /* Generation 2: a callback-decided EFAULT row for another heap number. */
  TASK_CHECK(mi_audit_inject(MI_AUDIT_CHECK_PADDING, MI_AUDIT_OUTCOME_PASS, 0, 101, 0, 0) == MI_AUDIT_OK);
  TASK_CHECK(mi_audit_inject(MI_AUDIT_CHECK_PADDING, MI_AUDIT_OUTCOME_REJECT, EFAULT, 202, 1, 0) == MI_AUDIT_OK);
  const mi_audit_cursor_t c2 = mi_audit_boundary();
  TASK_CHECK(c2.gen == 2);

  /* Capacity query reports the required row count and keeps the cursor pair. */
  size_t needed = 1234;
  mi_audit_status_t st = mi_audit_read(c0, c1, NULL, 0, &needed);
  TASK_CHECK(st == MI_AUDIT_ERR_NEED_CAPACITY);
  TASK_CHECK(needed == 1);
  TASK_CHECK(c1.gen == 1);  /* cursor value untouched */

  size_t n1 = 0;
  mi_audit_row_t* r1 = audit_read_all(c0, c1, &n1);
  TASK_CHECK(r1 != NULL && n1 == 1);
  const mi_audit_row_t* a = &r1[0];
  TASK_CHECK(a->heap_id == 101 && a->generation == 1);
  TASK_CHECK(a->checks[MI_AUDIT_CHECK_PADDING] == 3);
  TASK_CHECK(a->checks[MI_AUDIT_CHECK_FREELIST_DF] == 2);
  TASK_CHECK(a->outcome[MI_AUDIT_OUTCOME_PASS] == 3);
  TASK_CHECK(a->outcome[MI_AUDIT_OUTCOME_REJECT] == 1);
  TASK_CHECK(a->outcome[MI_AUDIT_OUTCOME_INDETERMINATE] == 1);
  TASK_CHECK(a->policy[MI_AUDIT_POLICY_DEFAULT] == 1);
  TASK_CHECK(a->policy[MI_AUDIT_POLICY_NONE] == 4);

  /* Repeated read of the same pair is byte-identical while retained. */
  size_t n1b = 0;
  mi_audit_row_t* r1b = audit_read_all(c0, c1, &n1b);
  TASK_CHECK(r1b != NULL && n1b == n1);
  if (r1b != NULL && n1b == n1) TASK_CHECK(memcmp(r1, r1b, n1 * sizeof(mi_audit_row_t)) == 0);
  free(r1b);

  /* The full (c0,c2) interval has three rows; an undersized buffer reports the
     required count without consuming the cursors. */
  size_t need3 = 0;
  TASK_CHECK(mi_audit_read(c0, c2, NULL, 0, &need3) == MI_AUDIT_ERR_NEED_CAPACITY && need3 == 3);
  mi_audit_row_t tiny[1];
  size_t got_tiny = 99;
  TASK_CHECK(mi_audit_read(c0, c2, tiny, 1, &got_tiny) == MI_AUDIT_ERR_NEED_CAPACITY && got_tiny == 3);

  size_t n2 = 0;
  mi_audit_row_t* r2 = audit_read_all(c1, c2, &n2);
  TASK_CHECK(r2 != NULL && n2 == 2);
  const mi_audit_row_t* b101 = audit_find_row(r2, n2, 101, 2);
  const mi_audit_row_t* b202 = audit_find_row(r2, n2, 202, 2);
  TASK_CHECK(b101 != NULL && b202 != NULL);
  if (b101 != NULL) {
    TASK_CHECK(b101->outcome[MI_AUDIT_OUTCOME_PASS] == 1);
    TASK_CHECK(b101->policy[MI_AUDIT_POLICY_NONE] == 1);
  }
  if (b202 != NULL) {
    TASK_CHECK(b202->outcome[MI_AUDIT_OUTCOME_REJECT] == 1);
    TASK_CHECK(b202->policy[MI_AUDIT_POLICY_CALLBACK] == 1);
    TASK_CHECK(b202->checks[MI_AUDIT_CHECK_PADDING] == 1);
  }
  /* Snapshot window 2 before the late event. */
  mi_audit_row_t* r2snap = audit_read_all(c1, c2, &n2);
  TASK_CHECK(r2snap != NULL && n2 == n2);

  /* A late return/settlement after c2 only enters the later window. */
  TASK_CHECK(mi_audit_inject(MI_AUDIT_CHECK_PADDING, MI_AUDIT_OUTCOME_PASS, 0, 101, 0, 0) == MI_AUDIT_OK);
  const mi_audit_cursor_t c3 = mi_audit_boundary();
  TASK_CHECK(c3.gen == 3);

  size_t n2late = 0;
  mi_audit_row_t* r2late = audit_read_all(c1, c2, &n2late);
  TASK_CHECK(r2late != NULL && n2late == n2);
  if (r2late != NULL && r2snap != NULL && n2late == n2) {
    TASK_CHECK(memcmp(r2late, r2snap, n2 * sizeof(mi_audit_row_t)) == 0);
  }
  size_t n3 = 0;
  mi_audit_row_t* r3 = audit_read_all(c2, c3, &n3);
  TASK_CHECK(r3 != NULL && n3 == 1);
  if (r3 != NULL) {
    TASK_CHECK(r3[0].heap_id == 101 && r3[0].generation == 3);
    TASK_CHECK(r3[0].outcome[MI_AUDIT_OUTCOME_PASS] == 1);
  }

  free(r1); free(r2); free(r2snap); free(r2late); free(r3);
  return 0;
}

static int task_case_replay_eviction_saturation(void) {
  TASK_CHECK(mi_audit_open() == MI_AUDIT_OK);
  const unsigned slots = mi_audit_generation_slots();
  TASK_CHECK(slots == (unsigned)MI_AUDIT_GEN_SLOTS);
  const mi_audit_cursor_t c0 = mi_audit_cursor_start();

  TASK_CHECK(mi_audit_inject(MI_AUDIT_CHECK_PADDING, MI_AUDIT_OUTCOME_PASS, 0, 404, 0, 0) == MI_AUDIT_OK);
  mi_audit_cursor_t cs[64];
  cs[0] = c0;
  cs[1] = mi_audit_boundary();  /* seals generation 1 (holds heap 404) */
  TASK_CHECK(cs[1].gen == 1);

  /* Rotate enough boundaries to recycle the oldest slots. */
  const unsigned K = slots + 3;
  TASK_CHECK(K + 1 < sizeof(cs) / sizeof(cs[0]));
  for (unsigned k = 2; k <= K; k++) cs[k] = mi_audit_boundary();
  TASK_CHECK(cs[K].gen == K);

  size_t needed = 0;
  /* The old interval covering generation 1 was evicted: explicit status. */
  TASK_CHECK(mi_audit_read(c0, cs[1], NULL, 0, &needed) == MI_AUDIT_ERR_INTERVAL_EVICTED);
  /* A recent (empty) interval is still coverable. */
  TASK_CHECK(mi_audit_read(cs[K - 1], cs[K], NULL, 0, &needed) == MI_AUDIT_OK && needed == 0);
  /* Malformed cursor pairs are rejected. */
  TASK_CHECK(mi_audit_read(cs[K], c0, NULL, 0, &needed) == MI_AUDIT_ERR_CURSOR);
  mi_audit_cursor_t future = c0;
  future.gen = K + 100;
  TASK_CHECK(mi_audit_read(c0, future, NULL, 0, &needed) == MI_AUDIT_ERR_CURSOR);
  /* Empty equal bounds are a valid empty interval. */
  TASK_CHECK(mi_audit_read(cs[K], cs[K], NULL, 0, &needed) == MI_AUDIT_OK && needed == 0);

  /* Saturation is reported without breaking the counters. */
  TASK_CHECK(mi_audit_open() == MI_AUDIT_OK);
  TASK_CHECK(mi_audit_inject(MI_AUDIT_CHECK_PADDING, MI_AUDIT_OUTCOME_PASS, 0, 505, 0, 0) == MI_AUDIT_OK);
  TASK_CHECK(mi_audit_test_prime_saturation(505) == MI_AUDIT_OK);
  TASK_CHECK(mi_audit_inject(MI_AUDIT_CHECK_PADDING, MI_AUDIT_OUTCOME_PASS, 0, 505, 0, 0) == MI_AUDIT_OK);
  const mi_audit_cursor_t c1 = mi_audit_boundary();
  size_t n = 0;
  mi_audit_row_t* rows = audit_read_all(c0, c1, &n);
  TASK_CHECK(rows != NULL && n == 1);
  const mi_audit_row_t* r = audit_find_row(rows, n, 505, 1);
  TASK_CHECK(r != NULL);
  if (r != NULL) {
    TASK_CHECK(r->outcome[MI_AUDIT_OUTCOME_PASS] == UINT64_MAX);
    TASK_CHECK(r->saturated >= 1);
    TASK_CHECK(mi_audit_saturated_total() >= 1);
    TASK_CHECK(r->checks[MI_AUDIT_CHECK_PADDING] == 2);
  }
  free(rows);

  /* Invalid enum inputs are rejected. */
  TASK_CHECK(mi_audit_inject((mi_audit_check_t)99, MI_AUDIT_OUTCOME_PASS, 0, 1, 0, 0) == MI_AUDIT_ERR_ARG);
  TASK_CHECK(mi_audit_inject(MI_AUDIT_CHECK_PADDING, (mi_audit_outcome_t)99, 0, 1, 0, 0) == MI_AUDIT_ERR_ARG);
  return 0;
}

// ---------------------------------------------------------------------------
// Registration (see task_support/README.md and task_support/driver.c)
// ---------------------------------------------------------------------------

const struct task_case task_cases[] = {
  { "ownership", "unique_ownership_cross_thread",      task_case_ownership_unique },
  { "policy",    "enum_classification_table",          task_case_policy_enum_table },
  { "policy",    "real_doublefree_default_policy",     task_case_policy_real_default },
  { "policy",    "custom_callback_before_dispatch",    task_case_policy_custom_callback_order },
  { "policy",    "toggle_keeps_checks_and_dispatch",   task_case_policy_toggle_dispatch },
  { "replay",    "cursor_window_replay",               task_case_replay_window },
  { "replay",    "eviction_capacity_saturation",      task_case_replay_eviction_saturation },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
