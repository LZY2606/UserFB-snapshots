/*
 * Guarded large-object mode: implementation.
 *
 * Every guarded allocation maps one inaccessible page, then a
 * page-rounded read/write data region, then one inaccessible page.
 * Faults that land in either guard page are attributed to the live
 * allocation that owns it and reported through a caller-owned pipe.
 *
 * The signal handler is deliberately minimal: it only performs atomic
 * loads, one fixed-layout write(), sigprocmask() and the original
 * handler call.  No allocation, locking, STL or formatted output.
 *
 * Slot metadata is stored in an mmap-backed array that is never handed
 * to the allocator being replaced, and the handler always reads a
 * seqlock-consistent snapshot.  On every supported platform the atomics
 * used here (uint32_t/uint64_t/uintptr_t/int and Slot*) are lock-free;
 * static_asserts below enforce that so is_always_lock_free would not
 * silently degrade to a libatomic call (which would not be
 * async-signal-safe and could take a lock).
 */

#include "guard_api.h"

#include <atomic>
#include <csignal>
#include <cstdint>
#include <cstring>
#include <fcntl.h>
#include <new>
#include <pthread.h>
#include <sched.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>

namespace {

using std::atomic;

static_assert(std::atomic<uint32_t>::is_always_lock_free,
              "guard: 32-bit atomics must be lock-free in signal context");
static_assert(std::atomic<int>::is_always_lock_free,
              "guard: int atomics must be lock-free in signal context");
static_assert(std::atomic<uint64_t>::is_always_lock_free,
              "guard: 64-bit atomics must be lock-free in signal context");
static_assert(std::atomic<uintptr_t>::is_always_lock_free,
              "guard: pointer-width atomics must be lock-free in signal context");
static_assert(std::atomic<void *>::is_always_lock_free,
              "guard: pointer atomics must be lock-free in signal context");
static_assert(sizeof(diehard_guard_report) == 56, "fixed wire layout");

enum SlotState : uint32_t {
  SLOT_FREE = 0,
  SLOT_PUBLISHING = 1,
  SLOT_LIVE = 2,
  SLOT_RETIRING = 3
};

/*
 * One attribution slot.  Writers (allocation/free) hold g_mutex, so
 * they never race each other.  The signal handler is the only
 * concurrent reader, and it uses the seq seqlock to detect a writer in
 * progress.  seq is even when the metadata below is stable and odd
 * while a writer is changing it.
 */
struct Slot {
  atomic<uint64_t> seq;
  atomic<uint64_t> id;
  atomic<uintptr_t> user;
  atomic<uint64_t> size;
  atomic<uint64_t> extent;
  atomic<uintptr_t> guard_lo;
  atomic<uintptr_t> guard_hi;
  atomic<uint32_t> state;
};

/* ---- process-wide guarded mode state ---- */

atomic<bool> g_active{false};
atomic<int> g_report_fd{-1};
atomic<Slot *> g_slots{nullptr};
// Written by the control path; the handler reads them atomically so the
// handler never races a plain size_t.  Slot storage is published before
// the handlers are installed, and detached before it is unmapped.
atomic<size_t> g_slot_count{0};
atomic<size_t> g_page_size{0};
atomic<int> g_live{0};
atomic<int> g_calls{0};
atomic<uint64_t> g_next_id{1};    // allocation identities are never reused

pthread_mutex_t g_mutex = PTHREAD_MUTEX_INITIALIZER;

struct SavedAction {
  struct sigaction action;
  bool valid;
  int signo;
};

SavedAction g_saved[2] = {{{}, false, SIGSEGV}, {{}, false, SIGBUS}};


// Set before the handler is installed; read by the handler.
atomic<int> g_handler_inflight{0};

/* ---- async-signal-safe helpers ---- */

SavedAction * saved_for(int sig) {
  if (sig == SIGSEGV) return &g_saved[0];
  if (sig == SIGBUS) return &g_saved[1];
  return nullptr;
}

/*
 * Invoke the disposition that was installed before guarded mode.
 * SIG_IGN and SA_RESETHAND/SA_NODEFER were rejected by begin(), so the
 * only possibilities are SIG_DFL and a normal (possibly SA_SIGINFO)
 * handler.  For SIG_DFL we restore the default action and return; the
 * faulting instruction then faults again and receives that default
 * action, which keeps the process's termination signal intact.
 * The original handler's signal mask is reconstructed as
 * (mask at entry) union (original sa_mask) union {sig} (unless the
 * original asked for SA_NODEFER, which begin rejects).
 */
void chain_original(int sig, siginfo_t * info, void * context) {
  SavedAction * saved = saved_for(sig);
  if (!saved || !saved->valid) {
    return; // nothing sensible to do; let the fault recur
  }
  struct sigaction & orig = saved->action;

  bool is_default = (orig.sa_flags & SA_SIGINFO)
                        ? (orig.sa_sigaction == nullptr ||
                           reinterpret_cast<void *>(orig.sa_sigaction) ==
                               reinterpret_cast<void *>(SIG_DFL))
                        : (orig.sa_handler == SIG_DFL);
  if (is_default) {
    struct sigaction dfl;
    std::memset(&dfl, 0, sizeof dfl);
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    sigaction(sig, &dfl, nullptr);
    return; // retried instruction faults again under SIG_DFL
  }

  // Build the mask the original handler would have run under.
  sigset_t previous;
  sigprocmask(SIG_SETMASK, nullptr, &previous);
  sigset_t target = previous;
  for (int s = 1; s < NSIG; ++s) {
    if (sigismember(&orig.sa_mask, s) == 1) {
      sigaddset(&target, s);
    }
  }
  if (!(orig.sa_flags & SA_NODEFER)) {
    sigaddset(&target, sig);
  }
  sigset_t restore;
  sigprocmask(SIG_SETMASK, &target, &restore);

  if (orig.sa_flags & SA_SIGINFO) {
    orig.sa_sigaction(sig, info, context);
  } else {
    orig.sa_handler(sig); // normal handler; SIG_IGN was rejected
  }

  sigprocmask(SIG_SETMASK, &restore, nullptr);
}

extern "C" void guard_signal_handler(int sig, siginfo_t * info, void * context) {
  g_handler_inflight.fetch_add(1, std::memory_order_seq_cst);

  Slot * slots = g_slots.load(std::memory_order_seq_cst);
  size_t count = g_slot_count.load(std::memory_order_acquire);
  size_t page = g_page_size.load(std::memory_order_acquire);

  if (slots != nullptr && info != nullptr && info->si_addr != nullptr &&
      page != 0) {
    uintptr_t fault = reinterpret_cast<uintptr_t>(info->si_addr);
    for (size_t i = 0; i < count; ++i) {
      Slot & slot = slots[i];
      uint64_t s1 = slot.seq.load(std::memory_order_acquire);
      if ((s1 & 1u) != 0u) {
        continue; // a writer is publishing or retiring this slot
      }
      uint64_t id = slot.id.load(std::memory_order_relaxed);
      uintptr_t user = slot.user.load(std::memory_order_relaxed);
      uint64_t size = slot.size.load(std::memory_order_relaxed);
      uint64_t extent = slot.extent.load(std::memory_order_relaxed);
      uintptr_t lo = slot.guard_lo.load(std::memory_order_relaxed);
      uintptr_t hi = slot.guard_hi.load(std::memory_order_relaxed);
      std::atomic_thread_fence(std::memory_order_acquire);
      uint64_t s2 = slot.seq.load(std::memory_order_relaxed);

      if (s1 != s2 || id == 0u || user == 0u) {
        continue; // torn/empty snapshot; do not attribute
      }

      uint32_t side = 0;
      if (lo != 0u && fault >= lo && fault - lo < page) {
        side = DIEHARD_GUARD_SIDE_FRONT;
      } else if (hi != 0u && fault >= hi && fault - hi < page) {
        side = DIEHARD_GUARD_SIDE_BACK;
      }
      if (side == 0u) {
        continue; // fault is not in this allocation's guard pages
      }

      diehard_guard_report report;
      report.version = DIEHARD_GUARD_REPORT_VERSION;
      report.allocation_id = id;
      report.user = static_cast<uint64_t>(user);
      report.size = size;
      report.extent = extent;
      report.fault = static_cast<uint64_t>(fault);
      report.side = side;
      report.signal = static_cast<uint32_t>(sig);

      int fd = g_report_fd.load(std::memory_order_relaxed);
      if (fd >= 0) {
        // Exactly one non-blocking write; a full pipe drops the report.
        ssize_t ignored = ::write(fd, &report, sizeof report);
        (void)ignored;
      }
      break; // one fault belongs to at most one guard page
    }
  }

  // No more access to slot storage from here on.
  g_handler_inflight.fetch_sub(1, std::memory_order_seq_cst);

  chain_original(sig, info, context);
}

/* ---- slot helpers; caller holds g_mutex ---- */

void clear_slot(Slot & slot) {
  slot.seq.fetch_add(1, std::memory_order_acq_rel); // odd: invalidate
  slot.id.store(0, std::memory_order_relaxed);
  slot.user.store(0, std::memory_order_relaxed);
  slot.size.store(0, std::memory_order_relaxed);
  slot.extent.store(0, std::memory_order_relaxed);
  slot.guard_lo.store(0, std::memory_order_relaxed);
  slot.guard_hi.store(0, std::memory_order_relaxed);
  slot.state.store(SLOT_FREE, std::memory_order_relaxed);
  slot.seq.fetch_add(1, std::memory_order_release); // even: stable empty
}

void publish_slot(Slot & slot, uint64_t id, uintptr_t user, uint64_t size,
                  uint64_t extent, uintptr_t lo, uintptr_t hi) {
  slot.seq.fetch_add(1, std::memory_order_acq_rel); // odd: writes in progress
  slot.id.store(id, std::memory_order_relaxed);
  slot.user.store(user, std::memory_order_relaxed);
  slot.size.store(size, std::memory_order_relaxed);
  slot.extent.store(extent, std::memory_order_relaxed);
  slot.guard_lo.store(lo, std::memory_order_relaxed);
  slot.guard_hi.store(hi, std::memory_order_relaxed);
  slot.state.store(SLOT_LIVE, std::memory_order_relaxed);
  slot.seq.fetch_add(1, std::memory_order_release); // even: stable live
}

Slot * find_free_slot() {
  if (g_slots.load(std::memory_order_relaxed) == nullptr) return nullptr;
  size_t count = g_slot_count.load(std::memory_order_relaxed);
  Slot * slots = g_slots.load(std::memory_order_relaxed);
  if (slots == nullptr) return nullptr;
  for (size_t i = 0; i < count; ++i) {
    Slot & slot = slots[i];
    uint32_t expected = SLOT_FREE;
    if (slot.state.compare_exchange_strong(expected, SLOT_PUBLISHING,
                                           std::memory_order_acq_rel,
                                           std::memory_order_relaxed)) {
      return &slot;
    }
  }
  return nullptr;
}

Slot * find_live_by_user(uintptr_t user) {
  Slot * slots = g_slots.load(std::memory_order_relaxed);
  if (slots == nullptr || user == 0) return nullptr;
  size_t count = g_slot_count.load(std::memory_order_relaxed);
  for (size_t i = 0; i < count; ++i) {
    Slot & slot = slots[i];
    if (slot.state.load(std::memory_order_relaxed) == SLOT_LIVE &&
        slot.user.load(std::memory_order_relaxed) == user) {
      return &slot;
    }
  }
  return nullptr;
}

/* Caller holds g_mutex; unmaps and retires one live slot. */
void release_slot(Slot & slot) {
  slot.state.store(SLOT_RETIRING, std::memory_order_relaxed);
  uintptr_t base = slot.guard_lo.load(std::memory_order_relaxed);
  uint64_t extent = slot.extent.load(std::memory_order_relaxed);
  // Invalidate metadata before unmapping so a concurrent signal cannot
  // attribute a fault to an object that is going away.
  clear_slot(slot);
  if (base != 0) {
    size_t page = g_page_size.load(std::memory_order_relaxed);
    munmap(reinterpret_cast<void *>(base), page + extent + page);
  }
  g_live.fetch_sub(1, std::memory_order_relaxed);
}

int begin_locked(int fd, size_t max_live) {
  if (g_active.load(std::memory_order_relaxed)) {
    return -1;
  }
  if (max_live == 0) {
    return -1;
  }
  size_t page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  if (page == 0 || (page & (page - 1)) != 0) {
    return -1; // page size must be a power of two for our rounding
  }
  if (max_live > SIZE_MAX / sizeof(Slot)) {
    return -1;
  }

  // Reject dispositions we cannot chain faithfully.
  SavedAction candidates[2];
  for (int i = 0; i < 2; ++i) {
    int sig = (i == 0) ? SIGSEGV : SIGBUS;
    candidates[i].signo = sig;
    candidates[i].valid = false;
    if (sigaction(sig, nullptr, &candidates[i].action) != 0) {
      return -1;
    }
    const struct sigaction & a = candidates[i].action;
    // Both flags change how the original handler must be invoked, which
    // cannot be reproduced faithfully while also reporting the fault.
    // SA_RESETHAND is only meaningful with a handler; a SIG_DFL
    // disposition can retain stale flag bits on some kernels, so check
    // flags only when a handler is actually installed.
    bool has_handler =
        (a.sa_flags & SA_SIGINFO) ? true : (a.sa_handler != SIG_DFL);
    if (has_handler && (a.sa_flags & (SA_RESETHAND | SA_NODEFER))) {

      return -1;
    }
    bool is_ignored;
    if (a.sa_flags & SA_SIGINFO) {
      is_ignored = reinterpret_cast<void *>(a.sa_sigaction) ==
                   reinterpret_cast<void *>(SIG_IGN);
    } else {
      is_ignored = a.sa_handler == SIG_IGN;
    }
    if (is_ignored) {
      return -1; // cannot both report and hand back SIG_IGN
    }
    candidates[i].valid = true;
  }

  size_t bytes = max_live * sizeof(Slot);
  void * memory = mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (memory == MAP_FAILED) {
    return -1;
  }
  Slot * slots = static_cast<Slot *>(memory);
  for (size_t i = 0; i < max_live; ++i) {
    new (&slots[i]) Slot();
    slots[i].seq.store(0, std::memory_order_relaxed);
    slots[i].id.store(0, std::memory_order_relaxed);
    slots[i].user.store(0, std::memory_order_relaxed);
    slots[i].size.store(0, std::memory_order_relaxed);
    slots[i].extent.store(0, std::memory_order_relaxed);
    slots[i].guard_lo.store(0, std::memory_order_relaxed);
    slots[i].guard_hi.store(0, std::memory_order_relaxed);
    slots[i].state.store(SLOT_FREE, std::memory_order_relaxed);
  }

  // Publish the state the handler needs before installing it.
  g_page_size.store(page, std::memory_order_relaxed);
  g_slot_count.store(max_live, std::memory_order_relaxed);
  g_slots.store(slots, std::memory_order_seq_cst);
  g_report_fd.store(fd, std::memory_order_seq_cst);
  g_live.store(0, std::memory_order_relaxed);
  g_calls.store(0, std::memory_order_relaxed);

  // The handler needs the original dispositions before it can be
  // installed, otherwise a fault delivered during installation would
  // have nothing to chain to.
  g_saved[0] = candidates[0];
  g_saved[1] = candidates[1];

  for (int i = 0; i < 2; ++i) {
    int sig = (i == 0) ? SIGSEGV : SIGBUS;
    struct sigaction mine;
    std::memset(&mine, 0, sizeof mine);
    mine.sa_sigaction = guard_signal_handler;
    mine.sa_flags = SA_SIGINFO;
    if (candidates[i].action.sa_flags & SA_ONSTACK) {
      mine.sa_flags |= SA_ONSTACK;
    }
    sigemptyset(&mine.sa_mask);
    if (sigaction(sig, &mine, nullptr) != 0) {
      // Roll back whatever was installed so far; leave no half mode.
      for (int j = 0; j < i; ++j) {
        int prev = (j == 0) ? SIGSEGV : SIGBUS;
        sigaction(prev, &candidates[j].action, nullptr);
      }
      g_saved[0].valid = false;
      g_saved[1].valid = false;
      g_slots.store(nullptr, std::memory_order_seq_cst);
      g_report_fd.store(-1, std::memory_order_seq_cst);
      g_slot_count.store(0, std::memory_order_relaxed);
      g_page_size.store(0, std::memory_order_relaxed);
      munmap(memory, bytes);
      return -1;
    }
  }

  g_active.store(true, std::memory_order_release);
  return 0;
}

} // namespace

/* ======================= C entry points ======================= */

extern "C" int diehard_guard_begin(int report_fd, size_t max_live) {
  if (report_fd < 0) {
    return -1;
  }
  pthread_mutex_lock(&g_mutex);
  int rc = begin_locked(report_fd, max_live);
  pthread_mutex_unlock(&g_mutex);
  return rc;
}

extern "C" int diehard_guard_end(void) {
  pthread_mutex_lock(&g_mutex);
  if (!g_active.load(std::memory_order_acquire)) {
    pthread_mutex_unlock(&g_mutex);
    return -1;
  }
  // Every guarded allocation/free/query path runs entirely under
  // g_mutex, so while we hold it no path is in flight.  A caller that
  // entered but is blocked on g_mutex is counted in g_calls; since we
  // fail here it will observe the still-active mode when it proceeds.
  if (g_live.load(std::memory_order_relaxed) != 0 ||
      g_calls.load(std::memory_order_relaxed) != 0) {
    pthread_mutex_unlock(&g_mutex);
    return -1;
  }

  // Restore the original dispositions.  If any restoration fails, put
  // the guard handlers back and leave the mode active rather than end
  // with a half-restored configuration.
  bool restored = true;
  for (int i = 0; i < 2; ++i) {
    if (!g_saved[i].valid) continue;
    if (sigaction(g_saved[i].signo, &g_saved[i].action, nullptr) != 0) {
      restored = false;
    }
  }
  if (!restored) {
    for (int i = 0; i < 2; ++i) {
      int sig = (i == 0) ? SIGSEGV : SIGBUS;
      struct sigaction mine;
      std::memset(&mine, 0, sizeof mine);
      mine.sa_sigaction = guard_signal_handler;
      mine.sa_flags = SA_SIGINFO;
      if (g_saved[i].action.sa_flags & SA_ONSTACK) mine.sa_flags |= SA_ONSTACK;
      sigemptyset(&mine.sa_mask);
      sigaction(sig, &mine, nullptr);
    }
    pthread_mutex_unlock(&g_mutex);
    return -1;
  }

  g_active.store(false, std::memory_order_release);

  // Detach slot storage from the handler, then wait for any invocation
  // that already picked it up.  A handler delivered afterwards observes
  // a null pointer and skips attribution.
  Slot * slots = g_slots.exchange(nullptr, std::memory_order_acq_rel);
  while (g_handler_inflight.load(std::memory_order_acquire) != 0) {
    sched_yield();
  }

  size_t bytes = g_slot_count.load(std::memory_order_relaxed) * sizeof(Slot);
  g_slot_count.store(0, std::memory_order_relaxed);
  g_page_size.store(0, std::memory_order_relaxed);
  g_report_fd.store(-1, std::memory_order_release);
  for (int i = 0; i < 2; ++i) {
    g_saved[i].valid = false;
  }
  if (slots != nullptr) {
    munmap(slots, bytes);
  }
  pthread_mutex_unlock(&g_mutex);
  return 0;
}

/* ================= C++ glue used by LargeHeap<..., Guarded> ============ */

namespace diehard_guard {

bool is_active() noexcept {
  return g_active.load(std::memory_order_acquire);
}

bool report_fd(int32_t * out) noexcept {
  if (!g_active.load(std::memory_order_acquire)) return false;
  *out = g_report_fd.load(std::memory_order_acquire);
  return true;
}

bool allocate(std::size_t sz, void ** out) noexcept {
  if (!g_active.load(std::memory_order_acquire)) {
    return false; // not the guard allocator's business
  }
  // Count callers that may already be waiting on g_mutex so end() can
  // refuse while any are in flight.
  g_calls.fetch_add(1, std::memory_order_seq_cst);
  if (!g_active.load(std::memory_order_acquire)) {
    g_calls.fetch_sub(1, std::memory_order_seq_cst);
    return false;
  }

  pthread_mutex_lock(&g_mutex);
  void * result = nullptr;
  bool handled = g_active.load(std::memory_order_relaxed);
  if (handled) {
    // Zero follows ANSIWrapper's minimum-allocation normalization.
    if (sz == 0) sz = 16;
    size_t page = g_page_size.load(std::memory_order_relaxed);
    if (sz > SIZE_MAX - (page - 1)) {
      result = nullptr; // extent rounding would overflow
    } else {
      size_t extent = ((sz + page - 1) / page) * page;
      if (extent > SIZE_MAX - 2 * page) {
        result = nullptr; // total mapping would overflow
      } else {
        Slot * slot = find_free_slot();
        if (slot != nullptr) {
          size_t total = page + extent + page;
          void * base = mmap(nullptr, total, PROT_NONE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
          if (base != MAP_FAILED) {
            char * data = static_cast<char *>(base) + page;
            if (mprotect(data, extent, PROT_READ | PROT_WRITE) == 0) {
              uint64_t id = g_next_id.fetch_add(1, std::memory_order_relaxed);
              publish_slot(*slot, id, reinterpret_cast<uintptr_t>(data),
                           static_cast<uint64_t>(sz),
                           static_cast<uint64_t>(extent),
                           reinterpret_cast<uintptr_t>(base),
                           reinterpret_cast<uintptr_t>(data) +
                               static_cast<uintptr_t>(extent));
              g_live.fetch_add(1, std::memory_order_relaxed);
              result = data;
            } else {
              munmap(base, total);
              clear_slot(*slot);
            }
          } else {
            clear_slot(*slot); // release the reserved slot; no leak
          }
        }
      }
    }
  }
  pthread_mutex_unlock(&g_mutex);
  g_calls.fetch_sub(1, std::memory_order_seq_cst);
  *out = result;
  return handled;
}

bool deallocate(void * ptr, bool * owned) noexcept {
  *owned = false;
  if (!g_active.load(std::memory_order_acquire)) {
    return false;
  }
  g_calls.fetch_add(1, std::memory_order_seq_cst);
  if (!g_active.load(std::memory_order_acquire)) {
    g_calls.fetch_sub(1, std::memory_order_seq_cst);
    return false;
  }

  pthread_mutex_lock(&g_mutex);
  bool handled = g_active.load(std::memory_order_relaxed);
  if (handled && ptr != nullptr) {
    Slot * slot = find_live_by_user(reinterpret_cast<uintptr_t>(ptr));
    // Only an exact address recorded at allocation time owns the pointer.
    // A pointer into the middle of an object is not the user pointer, so
    // it never withdraws a live mapping.
    if (slot != nullptr) {
      release_slot(*slot);
      *owned = true;
    }
  }
  pthread_mutex_unlock(&g_mutex);
  g_calls.fetch_sub(1, std::memory_order_seq_cst);
  return handled;
}

bool get_size(void * ptr, std::size_t * out) noexcept {
  if (ptr == nullptr) return false;
  if (!g_active.load(std::memory_order_acquire)) {
    return false;
  }
  g_calls.fetch_add(1, std::memory_order_seq_cst);
  if (!g_active.load(std::memory_order_acquire)) {
    g_calls.fetch_sub(1, std::memory_order_seq_cst);
    return false;
  }

  bool found = false;
  pthread_mutex_lock(&g_mutex);
  if (g_active.load(std::memory_order_relaxed)) {
    Slot * slot = find_live_by_user(reinterpret_cast<uintptr_t>(ptr));
    if (slot != nullptr) {
      *out = static_cast<std::size_t>(slot->size.load(std::memory_order_relaxed));
      found = true;
    }
  }
  pthread_mutex_unlock(&g_mutex);
  g_calls.fetch_sub(1, std::memory_order_seq_cst);
  return found;
}

} // namespace diehard_guard
