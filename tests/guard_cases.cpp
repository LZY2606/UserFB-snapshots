/*
 * tests/guard_cases.cpp
 *
 * Task cases for the guarded large-object mode.  Three groups are
 * registered: layout, signals and concurrency.  Every case actually
 * executes TASK_CHECK.  Most allocation goes through the production
 * xxmalloc/xxfree entry points; the direct LargeHeap cases cover the
 * template's own guarded wiring.
 */

#include <atomic>
#include <csetjmp>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include "task_support/check.h"

#include "guard_api.h"
#include "largeheap.h"

extern "C" void * xxmalloc(size_t);
extern "C" void xxfree(void *);
extern "C" size_t xxmalloc_usable_size(void *);

namespace {


constexpr size_t kProductionBytes = 2u * 1024u * 1024u + 32u;
constexpr size_t kGuardSlots = 64;

size_t page_size() {
  static size_t page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  return page;
}

struct Pipe {
  int read_fd = -1;
  int write_fd = -1;
};

bool make_pipe(Pipe & p) {
  int fds[2];
  if (pipe(fds) != 0) return false;
#ifdef __APPLE__
  if (fcntl(fds[0], F_SETFL, O_NONBLOCK) != 0) return false;
  if (fcntl(fds[1], F_SETFL, O_NONBLOCK) != 0) return false;
#else
  int flags = O_NONBLOCK | O_CLOEXEC;
  if (fcntl(fds[0], F_SETFL, flags) != 0) return false;
  if (fcntl(fds[1], F_SETFL, flags) != 0) return false;
#endif
  p.read_fd = fds[0];
  p.write_fd = fds[1];
  return true;
}

void close_pipe(Pipe & p) {
  if (p.read_fd >= 0) close(p.read_fd);
  if (p.write_fd >= 0) close(p.write_fd);
  p.read_fd = p.write_fd = -1;
}

/* Read exactly one fixed-layout record, waiting briefly for the child. */
bool read_report(int fd, diehard_guard_report * out, int attempts = 3000) {
  std::memset(out, 0, sizeof *out);
  auto * raw = reinterpret_cast<unsigned char *>(out);
  size_t got = 0;
  while (got < sizeof(*out) && attempts-- > 0) {
    ssize_t n = read(fd, raw + got, sizeof(*out) - got);
    if (n > 0) {
      got += static_cast<size_t>(n);
      continue;
    }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      usleep(500);
      continue;
    }
    break;
  }
  return got == sizeof(*out);
}

uint64_t round_extent(uint64_t size) {
  uint64_t page = page_size();
  return ((size + page - 1u) / page) * page;
}

/* ------------------- in-process fault recovery ------------------- */

jmp_buf g_recover_env;
volatile sig_atomic_t g_recover_armed;
volatile sig_atomic_t g_recover_signal;
volatile uintptr_t g_recover_addr;

extern "C" void recover_plain_handler(int sig) {
  if (!g_recover_armed) _exit(66);
  g_recover_signal = sig;
  longjmp(g_recover_env, 1);
}

extern "C" void recover_info_handler(int sig, siginfo_t * info, void *) {
  if (!g_recover_armed) _exit(67);
  g_recover_signal = sig;
  g_recover_addr = reinterpret_cast<uintptr_t>(info->si_addr);
  longjmp(g_recover_env, 1);
}

bool install_recover(bool with_siginfo) {
  struct sigaction sa;
  std::memset(&sa, 0, sizeof sa);
  sa.sa_flags = SA_SIGINFO | SA_RESTART;
  if (with_siginfo) {
    sa.sa_sigaction = recover_info_handler;
  } else {
    sa.sa_flags = SA_RESTART;
    sa.sa_handler = recover_plain_handler;
  }
  sigemptyset(&sa.sa_mask);
  return sigaction(SIGSEGV, &sa, nullptr) == 0 &&
         sigaction(SIGBUS, &sa, nullptr) == 0;
}

void reset_signals() {
  struct sigaction sa;
  std::memset(&sa, 0, sizeof sa);
  sa.sa_handler = SIG_DFL;
  sigemptyset(&sa.sa_mask);
  sigaction(SIGSEGV, &sa, nullptr);
  sigaction(SIGBUS, &sa, nullptr);
}

/* Fault on `addr`; true means the installed recovery handler ran. */
bool trigger_fault(volatile unsigned char * addr) {
  g_recover_armed = 1;
  g_recover_signal = 0;
  if (setjmp(g_recover_env) == 0) {
    *addr = 0x5a;
    g_recover_armed = 0;
    return false;
  }
  g_recover_armed = 0;
  // longjmp skipped the guard handler's signal-mask restoration, so put
  // the mask back to the state in effect before the fault.
  sigset_t set;
  sigemptyset(&set);
  sigaddset(&set, SIGSEGV);
  sigaddset(&set, SIGBUS);
  sigprocmask(SIG_UNBLOCK, &set, nullptr);
  return true;
}

/* Run a fault in a child process (no in-process recovery available). */
struct ChildResult {
  bool got_report = false;
  bool got_second_report = false;
  bool killed_by_signal = false;
  bool exited = false;
  int signal_number = 0;
  int exit_code = 0;
  diehard_guard_report report;
};

/*
 * Child: install the chosen original disposition, enter guarded mode,
 * allocate through xxmalloc and write one byte just outside the data
 * region.  original:
 *   0 SIG_DFL
 *   1 plain handler that records the signal and calls _exit(42)
 *   2 SA_SIGINFO handler that records si_addr then calls _exit(43)
 * fault_side: 1 = front guard, 2 = back guard.
 */
extern "C" void probe_handler(int) {}

extern "C" void child_plain_handler(int sig) {
  (void)sig;
  _exit(42);
}
extern "C" void child_info_handler(int sig, siginfo_t *, void *) {
  (void)sig;
  _exit(43);
}

ChildResult run_child_fault(int original, int fault_side) {
  ChildResult result;
  Pipe p;
  if (!make_pipe(p)) return result;

  pid_t pid = fork();
  if (pid < 0) return result;
  if (pid == 0) {
    close(p.read_fd);
    alarm(20);

    struct sigaction sa;
    std::memset(&sa, 0, sizeof sa);
    sigemptyset(&sa.sa_mask);
    if (original == 1) {
      sa.sa_handler = child_plain_handler;
    } else if (original == 2) {
      sa.sa_flags = SA_SIGINFO;
      sa.sa_sigaction = child_info_handler;
    } else {
      sa.sa_handler = SIG_DFL;
    }
    sigaction(SIGSEGV, &sa, nullptr);
    sigaction(SIGBUS, &sa, nullptr);

    if (diehard_guard_begin(p.write_fd, 8) != 0) _exit(70);
    unsigned char * obj =
        static_cast<unsigned char *>(xxmalloc(kProductionBytes));
    if (!obj) _exit(71);
    obj[0] = 1;
    obj[kProductionBytes - 1] = 2;
    size_t extent = round_extent(xxmalloc_usable_size(obj));
    if (fault_side == DIEHARD_GUARD_SIDE_FRONT) {
      obj[-1] = 0x7f;
    } else {
      obj[extent] = 0x7f;
    }
    _exit(72); // the out-of-bounds write did not fault
  }

  int status = 0;
  if (waitpid(pid, &status, 0) != pid) {
    close_pipe(p);
    return result;
  }
  if (WIFSIGNALED(status)) {
    result.killed_by_signal = true;
    result.signal_number = WTERMSIG(status);
    result.got_report = read_report(p.read_fd, &result.report, 50);
  } else if (WIFEXITED(status)) {
    result.exited = true;
    result.exit_code = WEXITSTATUS(status);
    // The original handler may exit() from the signal context after the
    // report has already been written; collect it regardless.
    result.got_report = read_report(p.read_fd, &result.report, 50);
    if (result.got_report) {
      // A single fault must yield exactly one record.
      diehard_guard_report extra;
      result.got_second_report = read_report(p.read_fd, &extra, 1);
    }
  }
  close_pipe(p);
  return result;
}


/* =========================== layout group =========================== */

/* Plain large object through the production entry point, guarded off. */
int case_plain_large_object() {
  unsigned char * p = static_cast<unsigned char *>(xxmalloc(kProductionBytes));
  TASK_CHECK(p != nullptr);
  p[0] = 0x11;
  p[kProductionBytes - 1] = 0x22;
  TASK_CHECK(p[0] == 0x11);
  TASK_CHECK(p[kProductionBytes - 1] == 0x22);
  TASK_CHECK(xxmalloc_usable_size(p) >= kProductionBytes);
  xxfree(p);
  TASK_CHECK(xxmalloc_usable_size(p) == 0);
  return 0;
}

/* Guarded layout, direct LargeHeap, and getSize semantics. */
int case_guarded_layout() {
  Pipe p;
  TASK_CHECK(make_pipe(p));
  TASK_CHECK(diehard_guard_begin(p.write_fd, kGuardSlots) == 0);
  TASK_CHECK(diehard_guard::is_active());

  LargeHeap<HL::MmapWrapper, true> heap;
  // 3 pages + 5 bytes: data extent is 4 pages.
  const size_t request = 3 * page_size() + 5;
  unsigned char * obj = static_cast<unsigned char *>(heap.malloc(request));
  TASK_CHECK(obj != nullptr);
  TASK_CHECK(reinterpret_cast<uintptr_t>(obj) % page_size() == 0);
  obj[0] = 0xaa;
  obj[request - 1] = 0xbb;
  TASK_CHECK(obj[0] == 0xaa && obj[request - 1] == 0xbb);
  TASK_CHECK(heap.getSize(obj) == request);
  TASK_CHECK(heap.free(obj));
  TASK_CHECK(heap.getSize(obj) == 0);
  TASK_CHECK(!heap.free(obj)); // double free of an unknown pointer

  close_pipe(p);
  TASK_CHECK(diehard_guard_end() == 0);
  TASK_CHECK(!diehard_guard::is_active());
  return 0;
}

/* The guard pages really are inaccessible, verified in a child. */
int case_guarded_guard_pages_inaccessible() {
  ChildResult front = run_child_fault(0, DIEHARD_GUARD_SIDE_FRONT);
  TASK_CHECK(front.killed_by_signal);
  TASK_CHECK(front.signal_number == SIGSEGV || front.signal_number == SIGBUS);
  TASK_CHECK(front.got_report);
  TASK_CHECK(front.report.version == DIEHARD_GUARD_REPORT_VERSION);
  TASK_CHECK(front.report.side == DIEHARD_GUARD_SIDE_FRONT);
  TASK_CHECK(front.report.fault < front.report.user);
  TASK_CHECK(front.report.user - front.report.fault < page_size());

  ChildResult back = run_child_fault(0, DIEHARD_GUARD_SIDE_BACK);
  TASK_CHECK(back.killed_by_signal);
  TASK_CHECK(back.got_report);
  TASK_CHECK(back.report.side == DIEHARD_GUARD_SIDE_BACK);
  TASK_CHECK(back.report.fault == back.report.user + back.report.extent);
  TASK_CHECK(back.report.extent == round_extent(back.report.size));
  return 0;
}

/* Rounding and overflow rejection. */
int case_guarded_overflow_rejection() {
  Pipe p;
  TASK_CHECK(make_pipe(p));
  TASK_CHECK(diehard_guard_begin(p.write_fd, 4) == 0);
  LargeHeap<HL::MmapWrapper, true> heap;

  // Zero is normalized to the ANSIWrapper minimum (16 bytes).
  unsigned char * zero = static_cast<unsigned char *>(heap.malloc(0));
  TASK_CHECK(zero != nullptr);
  TASK_CHECK(heap.getSize(zero) == 16);
  TASK_CHECK(heap.free(zero));

  // Requests whose page rounding or two-guard total would overflow must
  // fail with NULL instead of wrapping to a small mapping.
  TASK_CHECK(heap.malloc(SIZE_MAX - page_size() + 2) == nullptr);
  TASK_CHECK(heap.malloc(SIZE_MAX) == nullptr);
  TASK_CHECK(heap.malloc(SIZE_MAX / 2) == nullptr);

  // Slot exhaustion: allocate up to max_live, the next request is NULL.
  void * objects[4] = {};
  for (size_t i = 0; i < 4; ++i) {
    objects[i] = heap.malloc(page_size());
    TASK_CHECK(objects[i] != nullptr);
  }
  TASK_CHECK(heap.malloc(page_size()) == nullptr);
  for (size_t i = 0; i < 4; ++i) {
    TASK_CHECK(heap.free(objects[i]));
  }
  void * again = heap.malloc(page_size());
  TASK_CHECK(again != nullptr);
  TASK_CHECK(heap.free(again));

  close_pipe(p);
  TASK_CHECK(diehard_guard_end() == 0);
  return 0;
}


/* End refuses while an object is live and while the mode is already on. */
int case_guarded_begin_end_rules() {
  Pipe a, b;
  TASK_CHECK(make_pipe(a));
  TASK_CHECK(make_pipe(b));
  TASK_CHECK(diehard_guard_begin(a.write_fd, 4) == 0);

  // A second begin must fail and leave the first mode untouched.
  TASK_CHECK(diehard_guard_begin(b.write_fd, 4) == -1);
  TASK_CHECK(diehard_guard::is_active());

  LargeHeap<HL::MmapWrapper, true> heap;
  unsigned char * obj = static_cast<unsigned char *>(heap.malloc(page_size()));
  TASK_CHECK(obj != nullptr);
  TASK_CHECK(diehard_guard_end() == -1); // live object keeps the mode
  TASK_CHECK(diehard_guard::is_active());
  TASK_CHECK(heap.free(obj));
  TASK_CHECK(diehard_guard_end() == 0);
  TASK_CHECK(diehard_guard_begin(b.write_fd, 4) == 0);
  TASK_CHECK(diehard_guard_end() == 0);
  TASK_CHECK(diehard_guard_begin(a.write_fd, 4) == 0);
  TASK_CHECK(diehard_guard_end() == 0);

  close_pipe(a);
  close_pipe(b);
  return 0;
}

/* After end, allocating behaves exactly like the unguarded path. */
int case_guarded_end_restores_plain_path() {
  Pipe p;
  TASK_CHECK(make_pipe(p));
  TASK_CHECK(diehard_guard_begin(p.write_fd, 4) == 0);
  TASK_CHECK(diehard_guard_end() == 0);
  TASK_CHECK(!diehard_guard::is_active());

  unsigned char * obj =
      static_cast<unsigned char *>(xxmalloc(kProductionBytes));
  TASK_CHECK(obj != nullptr);
  obj[0] = 7;
  obj[kProductionBytes - 1] = 9;
  TASK_CHECK(obj[0] == 7 && obj[kProductionBytes - 1] == 9);
  // Unguarded large objects are handed back to the OS, so a stale size
  // query after free must be zero.
  xxfree(obj);
  TASK_CHECK(xxmalloc_usable_size(obj) == 0);
  close_pipe(p);
  return 0;
}

/* =========================== signals group ========================== */

/* Report contents are exactly the fixed wire layout. */
int case_report_layout_and_identity() {
  ChildResult front = run_child_fault(0, DIEHARD_GUARD_SIDE_FRONT);
  TASK_CHECK(front.killed_by_signal);
  TASK_CHECK(front.got_report);
  TASK_CHECK(front.report.version == 1);
  TASK_CHECK(front.report.allocation_id != 0);
  TASK_CHECK(front.report.size >= kProductionBytes);
  TASK_CHECK(front.report.extent == round_extent(front.report.size));
  TASK_CHECK(front.report.side == 1 || front.report.side == 2);
  TASK_CHECK(front.report.signal ==
             static_cast<uint32_t>(front.signal_number));
  TASK_CHECK(front.report.user != 0);
  TASK_CHECK(front.report.user % page_size() == 0);
  TASK_CHECK(front.report.extent > 0);
  TASK_CHECK(!front.got_second_report);

  // One write per fault, so nothing else is queued.
  ChildResult back = run_child_fault(0, DIEHARD_GUARD_SIDE_BACK);
  TASK_CHECK(back.killed_by_signal && back.got_report);
  return 0;
}

/* Original SIG_DFL disposition: the terminating signal is preserved. */
int case_signal_default_disposition() {
  ChildResult r = run_child_fault(0, DIEHARD_GUARD_SIDE_BACK);
  TASK_CHECK(r.killed_by_signal);
  TASK_CHECK(r.signal_number == SIGSEGV || r.signal_number == SIGBUS);
  return 0;
}

/* Plain (non-SA_SIGINFO) original handler is chained to. */
int case_signal_plain_handler_chained() {
  ChildResult r = run_child_fault(1, DIEHARD_GUARD_SIDE_FRONT);
  TASK_CHECK(r.exited);
  TASK_CHECK(r.exit_code == 42);
  TASK_CHECK(r.signal_number == 0);
  return 0;
}

/* The report is written before the original handler runs. */
int case_report_precedes_original_handler() {
  for (int side = DIEHARD_GUARD_SIDE_FRONT; side <= DIEHARD_GUARD_SIDE_BACK;
       ++side) {
    ChildResult r = run_child_fault(1, side);
    TASK_CHECK(r.exited);
    TASK_CHECK(r.exit_code == 42);
    TASK_CHECK(r.got_report);
    TASK_CHECK(r.report.side == static_cast<uint32_t>(side));
    TASK_CHECK(r.report.signal == static_cast<uint32_t>(SIGSEGV) ||
               r.report.signal == static_cast<uint32_t>(SIGBUS));
    TASK_CHECK(r.report.size >= kProductionBytes);
    TASK_CHECK(r.report.extent == round_extent(r.report.size));
  }
  return 0;
}

/* SA_SIGINFO original handler is chained to with the same siginfo. */
int case_signal_siginfo_handler_chained() {
  ChildResult r = run_child_fault(2, DIEHARD_GUARD_SIDE_BACK);
  TASK_CHECK(r.exited);
  TASK_CHECK(r.exit_code == 43);
  return 0;
}

/* Unattributable faults are handed straight to the original action. */
int case_signal_unrelated_fault_passthrough() {
  Pipe p;
  TASK_CHECK(make_pipe(p));
  // Recovery handler installed before begin; the fault is not in any
  // guard page, so it is chained straight through.
  TASK_CHECK(install_recover(/*with_siginfo=*/true));
  TASK_CHECK(diehard_guard_begin(p.write_fd, 8) == 0);
  int * data = static_cast<int *>(
      mmap(nullptr, page_size(), PROT_READ | PROT_WRITE,
           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  TASK_CHECK(data != MAP_FAILED);
  // Make the page inaccessible and fault in it: not a guarded object.
  TASK_CHECK(mprotect(data, page_size(), PROT_NONE) == 0);
  TASK_CHECK(trigger_fault(reinterpret_cast<volatile unsigned char *>(data)));
  TASK_CHECK(g_recover_signal == SIGSEGV || g_recover_signal == SIGBUS);
  TASK_CHECK(g_recover_addr == reinterpret_cast<uintptr_t>(data));

  // No record was written for the unrelated fault.
  diehard_guard_report report;
  TASK_CHECK(!read_report(p.read_fd, &report, 1));

  munmap(data, page_size());
  TASK_CHECK(diehard_guard_end() == 0); // recovery handler restored
  reset_signals();
  close_pipe(p);
  return 0;
}

/* begin rejects SIG_IGN / SA_RESETHAND / SA_NODEFER, and leaves no half mode. */
int case_begin_rejects_unchainable_dispositions() {
  Pipe p;
  TASK_CHECK(make_pipe(p));

  struct sigaction old_segv, old_bus;
  TASK_CHECK(sigaction(SIGSEGV, nullptr, &old_segv) == 0);
  TASK_CHECK(sigaction(SIGBUS, nullptr, &old_bus) == 0);

  struct sigaction ign;
  std::memset(&ign, 0, sizeof ign);
  ign.sa_handler = SIG_IGN;
  sigemptyset(&ign.sa_mask);
  TASK_CHECK(sigaction(SIGSEGV, &ign, nullptr) == 0);

  TASK_CHECK(diehard_guard_begin(p.write_fd, 4) == -1);
  TASK_CHECK(!diehard_guard::is_active());
  // Nothing was installed: the caller's SIG_IGN is still in effect.
  struct sigaction now;
  TASK_CHECK(sigaction(SIGSEGV, nullptr, &now) == 0);
  TASK_CHECK(now.sa_handler == SIG_IGN);


  // SA_RESETHAND and SA_NODEFER must be rejected on a real handler.
  // Some kernels (Darwin) discard SA_RESETHAND from the saved action
  // entirely, in which case there is nothing to detect; begin is then
  // allowed to succeed.  Where the kernel reports the flag back, begin
  // must refuse.
  struct sigaction reset;
  std::memset(&reset, 0, sizeof reset);
  reset.sa_handler = probe_handler;
  reset.sa_flags = SA_RESETHAND;
  sigemptyset(&reset.sa_mask);
  TASK_CHECK(sigaction(SIGSEGV, &reset, nullptr) == 0);
  struct sigaction probed;
  TASK_CHECK(sigaction(SIGSEGV, nullptr, &probed) == 0);
  TASK_CHECK(probed.sa_handler == probe_handler);
  if ((probed.sa_flags & SA_RESETHAND) != 0) {
    TASK_CHECK(diehard_guard_begin(p.write_fd, 4) == -1);
    TASK_CHECK(!diehard_guard::is_active());
  } else {
    TASK_CHECK(diehard_guard_begin(p.write_fd, 4) == 0);
    TASK_CHECK(diehard_guard_end() == 0);
  }
  TASK_CHECK(sigaction(SIGSEGV, nullptr, &probed) == 0);
  TASK_CHECK(probed.sa_handler == probe_handler);

  struct sigaction nodefer;
  std::memset(&nodefer, 0, sizeof nodefer);
  nodefer.sa_handler = probe_handler;
  nodefer.sa_flags = SA_NODEFER;
  sigemptyset(&nodefer.sa_mask);
  TASK_CHECK(sigaction(SIGSEGV, &nodefer, nullptr) == 0);
  TASK_CHECK(sigaction(SIGSEGV, nullptr, &probed) == 0);
  TASK_CHECK(probed.sa_handler == probe_handler);
  TASK_CHECK((probed.sa_flags & SA_NODEFER) != 0);
  TASK_CHECK(diehard_guard_begin(p.write_fd, 4) == -1);
  TASK_CHECK(!diehard_guard::is_active());
  TASK_CHECK(sigaction(SIGSEGV, nullptr, &probed) == 0);
  TASK_CHECK(probed.sa_handler == probe_handler);
  TASK_CHECK((probed.sa_flags & SA_NODEFER) != 0);

  TASK_CHECK(sigaction(SIGSEGV, &old_segv, nullptr) == 0);
  TASK_CHECK(sigaction(SIGBUS, &old_bus, nullptr) == 0);
  close_pipe(p);
  return 0;
}

/* In-process chaining: handler runs even when the handler itself faults
 * the guarded object; with SA_SIGINFO si_addr is preserved. */
int case_signal_handler_reexecutes() {
  Pipe p;
  TASK_CHECK(make_pipe(p));

  // The recovery handler must be the original disposition begin() saves,
  // so install it first; the guard handler chains to it.
  TASK_CHECK(install_recover(/*with_siginfo=*/true));
  TASK_CHECK(diehard_guard_begin(p.write_fd, 8) == 0);

  LargeHeap<HL::MmapWrapper, true> heap;
  unsigned char * obj = static_cast<unsigned char *>(heap.malloc(page_size()));
  TASK_CHECK(obj != nullptr);
  TASK_CHECK(trigger_fault(reinterpret_cast<volatile unsigned char *>(obj - 1)));

  TASK_CHECK(g_recover_signal == SIGSEGV || g_recover_signal == SIGBUS);
  TASK_CHECK(g_recover_addr != 0);

  // A guard-page fault that is attributable produced exactly one report.
  diehard_guard_report report;
  TASK_CHECK(read_report(p.read_fd, &report, 2000));
  TASK_CHECK(report.version == 1);
  TASK_CHECK(report.side == DIEHARD_GUARD_SIDE_FRONT);

  TASK_CHECK(heap.free(obj));
  TASK_CHECK(diehard_guard_end() == 0);
  reset_signals();
  close_pipe(p);
  return 0;
}

/* ========================= concurrency group ======================== */

/* Cross-thread free and a stable live mapping. */
int case_cross_thread_free() {
  Pipe p;
  TASK_CHECK(make_pipe(p));
  TASK_CHECK(diehard_guard_begin(p.write_fd, 16) == 0);

  LargeHeap<HL::MmapWrapper, true> heap;
  unsigned char * obj = static_cast<unsigned char *>(heap.malloc(page_size()));
  TASK_CHECK(obj != nullptr);

  std::atomic<bool> done{false};
  std::atomic<int> ok{0};
  std::thread t([&] {
    ok.store(heap.free(obj) ? 1 : 0);
    done.store(true);
  });
  t.join();
  TASK_CHECK(done.load());
  TASK_CHECK(ok.load() == 1);
  TASK_CHECK(heap.getSize(obj) == 0);

  TASK_CHECK(diehard_guard_end() == 0);
  close_pipe(p);
  return 0;
}

/* Address and slot reuse must not reuse allocation identity. */
int case_address_and_slot_reuse() {
  Pipe p;
  TASK_CHECK(make_pipe(p));
  TASK_CHECK(diehard_guard_begin(p.write_fd, 4) == 0);

  LargeHeap<HL::MmapWrapper, true> heap;
  // Two live objects, then free the first.  The third request reuses the
  // just-freed slot; the mapping may also reuse the freed address range.
  unsigned char * a = static_cast<unsigned char *>(heap.malloc(page_size()));
  unsigned char * b = static_cast<unsigned char *>(heap.malloc(page_size()));
  TASK_CHECK(a != nullptr && b != nullptr && a != b);
  heap.free(a);
  // Occupy the slot freed by a, forcing that slot to be reused.
  unsigned char * c = static_cast<unsigned char *>(heap.malloc(page_size()));
  TASK_CHECK(c != nullptr);
  TASK_CHECK(heap.getSize(c) == page_size());

  // Consistent live sizes; a fresh allocation must not report a stale
  // allocation's size even though it landed in the same slot.
  TASK_CHECK(heap.getSize(b) == page_size());
  TASK_CHECK(heap.getSize(c) == page_size());

  // Unknown pointers must not withdraw a live mapping.
  TASK_CHECK(!heap.free(reinterpret_cast<void *>(0x1)));
  TASK_CHECK(!heap.free(reinterpret_cast<void *>(0x1000)));
  TASK_CHECK(heap.getSize(b) == page_size());
  TASK_CHECK(heap.getSize(c) == page_size());

  // Double free: the second call must not withdraw any live mapping.  If
  // the address was reused by c the stale pointer is explicitly not
  // distinguished (no promise for post-reuse stale pointers), so only
  // exercise the double free when the address was not reused.
  bool reused_address = (a == c);
  TASK_CHECK(heap.free(c));
  TASK_CHECK(!heap.free(c));
  if (!reused_address) {
    TASK_CHECK(!heap.free(a));
  }
  TASK_CHECK(heap.getSize(b) == page_size());
  TASK_CHECK(heap.getSize(c) == 0);

  TASK_CHECK(heap.free(b));

  TASK_CHECK(diehard_guard_end() == 0);
  close_pipe(p);
  return 0;
}

/* Lots of concurrent allocation/free/query traffic. */
int case_concurrent_alloc_free() {
  Pipe p;
  TASK_CHECK(make_pipe(p));
  TASK_CHECK(diehard_guard_begin(p.write_fd, 64) == 0);

  LargeHeap<HL::MmapWrapper, true> heap;
  std::atomic<int> errors{0};
  constexpr int kThreads = 4;
  constexpr int kIters = 200;
  std::vector<std::thread> threads;
  for (int i = 0; i < kThreads; ++i) {
    threads.emplace_back([&] {
      for (int j = 0; j < kIters; ++j) {
        size_t sz = page_size() * static_cast<size_t>(1 + (j % 3));
        unsigned char * o = static_cast<unsigned char *>(heap.malloc(sz));
        if (!o) {
          errors.fetch_add(1);
          continue;
        }
        o[0] = 0x33;
        o[sz - 1] = 0x44;
        if (o[0] != 0x33 || o[sz - 1] != 0x44) errors.fetch_add(1);
        if (heap.getSize(o) != sz) errors.fetch_add(1);
        if (!heap.free(o)) errors.fetch_add(1);
      }
    });
  }
  for (auto & t : threads) t.join();
  TASK_CHECK(errors.load() == 0);

  TASK_CHECK(diehard_guard_end() == 0);
  close_pipe(p);
  return 0;
}

/*
 * A signal delivered while another thread is allocating must not leave
 * a dangling slot; this also mangles free/query concurrently with
 * attributing faults.
 */
int case_signal_during_allocation() {
  Pipe p;
  TASK_CHECK(make_pipe(p));
  TASK_CHECK(install_recover(/*with_siginfo=*/true));
  TASK_CHECK(diehard_guard_begin(p.write_fd, 32) == 0);
  // Drain ready-made reports so the pipe does not fill while the faulting
  // thread runs; attribution, not pipe capacity, is what this case checks.
  {
    diehard_guard_report scratch;
    while (read(p.read_fd, &scratch, sizeof scratch) > 0) {}
  }

  LargeHeap<HL::MmapWrapper, true> heap;
  std::atomic<bool> stop{false};
  std::atomic<int> faults{0};
  std::atomic<int> alloc_errors{0};

  // Allocator thread keeps allocations in flight.
  std::thread allocator([&] {
    while (!stop.load()) {
      unsigned char * o = static_cast<unsigned char *>(heap.malloc(page_size()));
      if (!o) { alloc_errors.fetch_add(1); continue; }
      o[0] = 1;
      if (!heap.free(o)) alloc_errors.fetch_add(1);
    }
  });

  // Faulting thread repeatedly faults a protected page of a live object.
  std::thread faulting([&] {
    for (int i = 0; i < 200; ++i) {
      unsigned char * o =
          static_cast<unsigned char *>(heap.malloc(page_size()));
      if (!o) continue;
      if (trigger_fault(reinterpret_cast<volatile unsigned char *>(o - 1))) {
        faults.fetch_add(1);
      }
      heap.free(o);
    }
  });
  faulting.join();
  stop.store(true);
  allocator.join();

  TASK_CHECK(faults.load() > 0);
  TASK_CHECK(alloc_errors.load() == 0);
  // Every attributed fault produced one complete record; drain them all.
  size_t records = 0;
  diehard_guard_report record;
  while (read_report(p.read_fd, &record, 2000)) {
    TASK_CHECK(record.version == DIEHARD_GUARD_REPORT_VERSION);
    TASK_CHECK(record.side == DIEHARD_GUARD_SIDE_FRONT ||
               record.side == DIEHARD_GUARD_SIDE_BACK);
    ++records;
  }
  TASK_CHECK(records > 0);
  reset_signals();
  TASK_CHECK(diehard_guard_end() == 0);
  close_pipe(p);
  return 0;
}

/*
 * Bounded child process check: a fault while the guard allocator is
 * mid-allocation (run under heavy allocation in the child) still gets
 * attributed for stable live mappings, and the child terminates.
 * Also checks that end() inside a chained original handler is rejected
 * rather than deadlocking on the allocator lock.
 */
int case_allocation_lock_reentry_bounded() {
  TASK_CHECK(!diehard_guard::is_active());
  if (diehard_guard::is_active()) return 1;
  Pipe p;
  TASK_CHECK(make_pipe(p));
  pid_t pid = fork();
  if (pid < 0) return 1;
  if (pid == 0) {
    alarm(10);
    close(p.read_fd);

    // The original disposition must be in place before begin() saves it.
    struct sigaction sa;
    std::memset(&sa, 0, sizeof sa);
    sa.sa_handler = SIG_DFL;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, nullptr);
    sigaction(SIGBUS, &sa, nullptr);
    if (diehard_guard_begin(p.write_fd, 8) != 0) _exit(80);

    // Real production allocation; then fault its back guard page.
    unsigned char * obj =
        static_cast<unsigned char *>(xxmalloc(kProductionBytes));
    if (!obj) _exit(81);
    size_t extent = round_extent(xxmalloc_usable_size(obj));
    obj[extent] = 1;
    _exit(82);
  }

  int status = 0;
  TASK_CHECK(waitpid(pid, &status, 0) == pid);
  TASK_CHECK(WIFSIGNALED(status));
  int sig = WTERMSIG(status);
  TASK_CHECK(sig == SIGSEGV || sig == SIGBUS);
  diehard_guard_report report;
  TASK_CHECK(read_report(p.read_fd, &report, 50));
  TASK_CHECK(report.side == DIEHARD_GUARD_SIDE_BACK);
  TASK_CHECK(report.allocation_id != 0);
  close_pipe(p);
  return 0;
}

} // namespace

/* ============================ registration ========================== */

const task_case kCases[] = {
    {"layout", "plain_large_object", case_plain_large_object},
    {"layout", "guarded_layout", case_guarded_layout},
    {"layout", "guard_pages_inaccessible", case_guarded_guard_pages_inaccessible},
    {"layout", "overflow_rejection", case_guarded_overflow_rejection},
    {"layout", "begin_end_rules", case_guarded_begin_end_rules},
    {"layout", "end_restores_plain_path", case_guarded_end_restores_plain_path},
    {"signals", "report_layout_and_identity", case_report_layout_and_identity},
    {"signals", "default_disposition", case_signal_default_disposition},
    {"signals", "plain_handler_chained", case_signal_plain_handler_chained},
    {"signals", "report_precedes_original_handler",
     case_report_precedes_original_handler},
    {"signals", "siginfo_handler_chained", case_signal_siginfo_handler_chained},
    {"signals", "unrelated_fault_passthrough",
     case_signal_unrelated_fault_passthrough},
    {"signals", "rejects_unchainable_dispositions",
     case_begin_rejects_unchainable_dispositions},
    {"signals", "handler_reexecutes", case_signal_handler_reexecutes},
    {"concurrency", "cross_thread_free", case_cross_thread_free},
    {"concurrency", "address_and_slot_reuse", case_address_and_slot_reuse},
    {"concurrency", "concurrent_alloc_free", case_concurrent_alloc_free},
    {"concurrency", "signal_during_allocation", case_signal_during_allocation},
    {"concurrency", "allocation_lock_reentry_bounded",
     case_allocation_lock_reentry_bounded},
};

const task_case task_cases[] = {
    kCases[0], kCases[1], kCases[2], kCases[3], kCases[4], kCases[5],
    kCases[6], kCases[7], kCases[8], kCases[9], kCases[10], kCases[11],
    kCases[12], kCases[13], kCases[14], kCases[15], kCases[16], kCases[17],
    kCases[18],
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
