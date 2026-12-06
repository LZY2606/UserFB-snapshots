/* -*- C++ -*- */

/**
 * @file guard_api.cpp
 * @brief Implementation of the optional guard-page attribution mode.
 *
 * Layout of every guarded large object (all sizes in bytes):
 *
 * @code
 *   base                         base+ps            base+ps+extent          base+total
 *   +---------------------------+------------------+----------------------+
 *   | front guard page (PROT_NONE) | data region R/W | back guard page NONE |
 *   +---------------------------+------------------+----------------------+
 *                                ^ user pointer == base + ps
 * @endcode
 *
 * @p ps is the runtime page size (sysconf(_SC_PAGESIZE)); @p extent is the
 * request size rounded up to @p ps.  All rounding and the two guard-page
 * additions use overflow-checked arithmetic.
 *
 * Signal-context design
 * ---------------------
 * The SIGSEGV/SIGBUS handler is async-signal-safe: it never calls malloc/
 * free, never touches STL containers, never takes a mutex and never calls
 * formatting output.  Slot metadata is published through aligned
 * std::atomic fields.  On every supported target (Linux and macOS on
 * x86-64 and arm64) aligned 32/64-bit std::atomic loads/stores are
 * lock-free (`is_always_lock_free`) and compile to plain aligned load/store
 * instructions (atomic RMW to LL/SC or xchg/CAS), so they execute in
 * signal context without entering the kernel or a lock implementation.
 * Volatile alone would be insufficient: it neither establishes the
 * acquire/release ordering that makes a published slot's fields visible
 * together nor prevents the compiler from caching/reordering them.
 *
 * A per-slot seqlock sequence (odd = publish/reuse in progress, even =
 * stable) lets a handler that races with slot reuse either read a fully
 * consistent generation or skip the slot; a skipped concurrent transition
 * is explicitly allowed, while a fault on a stable LIVE mapping is always
 * attributed because the stable checks pass.
 */

#include "guard_api.h"

#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <mutex>
#include <new>

#include "wrappers/mmapwrapper.h"

namespace {

constexpr uint32_t SLOT_FREE    = 0;  ///< Slot unused.
constexpr uint32_t SLOT_LIVE    = 2;  ///< Mapping published and stable.
constexpr uint32_t SLOT_DYING   = 3;  ///< free() has claimed it; unmapping.

/// Upper bound on caller-requested slots (each slot is a few dozen bytes).
constexpr size_t MAX_MAX_LIVE = (1u << 20);

/// One attribution slot.  All fields are lock-free atomics so the signal
/// handler can read them without any lock.
struct GuardSlot {
    std::atomic<uint64_t> seq{0};            ///< Seqlock generation (odd=update).
    std::atomic<uint64_t> allocation_id{0};  ///< Monotonic process-wide id.
    std::atomic<uintptr_t> user{0};         ///< Data-region start (user pointer).
    std::atomic<uint64_t> size{0};           ///< Size received by LargeHeap.
    std::atomic<uint64_t> extent{0};         ///< Page-rounded data span.
    std::atomic<uint32_t> state{SLOT_FREE};  ///< SLOT_* lifecycle.
};

// The handler reads these fields from signal context.  On every supported
// target (Linux/macOS, x86-64/arm64) the aligned integer atomics are
// always lock-free: the compiler emits plain aligned loads/stores (and
// LL/SC or xchg/CAS for RMW), with no call into a mutex or the kernel.
static_assert(std::atomic<uint64_t>::is_always_lock_free,
              "64-bit slot atomics must be lock-free for signal-context use");
static_assert(std::atomic<uint32_t>::is_always_lock_free,
              "32-bit slot atomics must be lock-free for signal-context use");

struct GuardState {
    /// Serializes begin/end and slot-table allocation/release.  Never taken
    /// by the signal handler.
    std::mutex mu;

    std::atomic<bool> active{false};
    std::atomic<int> report_fd{-1};
    std::atomic<size_t> page_size{0};
    std::atomic<size_t> max_live{0};
    std::atomic<GuardSlot *> slots{nullptr};

    std::atomic<uint64_t> next_id{1};
    std::atomic<unsigned> live_count{0};
    std::atomic<unsigned> in_flight{0};

    /// Original dispositions saved by begin; index 0 = SIGSEGV, 1 = SIGBUS.
    struct sigaction old_action[2] {};
};

GuardState g_state;

int signal_index(int sig) {
    return (sig == SIGSEGV) ? 0 : 1;
}

/// Dispositions that the mode refuses to chain through faithfully.
bool original_action_rejected(const struct sigaction & act) {
    if (act.sa_handler == SIG_IGN) {
        return true;
    }
    if ((act.sa_flags & (SA_RESETHAND | SA_NODEFER)) != 0) {
        return true;
    }
    return false;
}

/// Restore the caller's original disposition and re-deliver the signal so
/// that SIG_DFL / a plain handler / an SA_SIGINFO handler runs with its own
/// flags and signal mask.  Never returns for the fatal default case.
void forward_to_original(int sig, siginfo_t * info, void * ctx) {
    struct sigaction saved = g_state.old_action[signal_index(sig)];

    (void) ::sigaction(sig, &saved, nullptr);

    // Our wrapper runs with the caught signal blocked (we do not set
    // SA_NODEFER); unblock it so the restored disposition receives the
    // re-raised signal immediately with its natural mask semantics.
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, sig);
    (void) ::sigprocmask(SIG_UNBLOCK, &mask, nullptr);

    (void) ::raise(sig);

    // If the original handler returned anyway, return into the faulting
    // instruction; the restored disposition handles the retried fault.
    (void) info;
    (void) ctx;
}

/// The process-wide SIGSEGV/SIGBUS handler.  Does only async-signal-safe
/// work and always chains to the previous disposition afterwards.
void guard_signal_handler(int sig, siginfo_t * info, void * ctx) {
    if (!g_state.active.load(std::memory_order_acquire)) {
        forward_to_original(sig, info, ctx);
        return;
    }

    GuardSlot * slots = g_state.slots.load(std::memory_order_acquire);
    const int fd = g_state.report_fd.load(std::memory_order_acquire);
    const size_t ps = g_state.page_size.load(std::memory_order_acquire);
    const size_t n = g_state.max_live.load(std::memory_order_acquire);

    bool attributed = false;

    if (slots != nullptr && fd >= 0 && ps != 0 && n != 0) {
        const uintptr_t fault_addr =
            reinterpret_cast<uintptr_t>(info->si_addr);

        for (size_t i = 0; i < n; ++i) {
            GuardSlot & slot = slots[i];

            const uint64_t seq1 = slot.seq.load(std::memory_order_acquire);
            if ((seq1 & 1U) != 0) {
                continue;  // Publication/reuse in progress.
            }
            if (slot.state.load(std::memory_order_acquire) != SLOT_LIVE) {
                continue;  // FREE / DYING: not a stable live mapping.
            }

            const uint64_t id    = slot.allocation_id.load(std::memory_order_acquire);
            const uintptr_t user =
                static_cast<uintptr_t>(slot.user.load(std::memory_order_acquire));
            const uint64_t req_size = slot.size.load(std::memory_order_acquire);
            const uint64_t extent   = slot.extent.load(std::memory_order_acquire);
            const uint64_t seq2 = slot.seq.load(std::memory_order_acquire);

            // Seqlock re-check: reject a slot whose metadata changed while
            // we read it (slot reuse must never mix old address/new size).
            if (seq1 != seq2) {
                continue;
            }
            if (id == 0 || user == 0 || extent == 0 || user < ps) {
                continue;
            }

            const uintptr_t front_lo = user - ps;
            const uintptr_t front_hi = user;
            const uintptr_t back_lo  = user + static_cast<uintptr_t>(extent);
            const uintptr_t back_hi  = back_lo + static_cast<uintptr_t>(ps);

            uint32_t side = 0;
            if (fault_addr >= front_lo && fault_addr < front_hi) {
                side = DIEHARD_GUARD_SIDE_FRONT;
            } else if (fault_addr >= back_lo && fault_addr < back_hi) {
                side = DIEHARD_GUARD_SIDE_BACK;
            }

            if (side != 0) {
                diehard_guard_record_t record;
                record.version       = DIEHARD_GUARD_RECORD_VERSION;
                record.allocation_id = id;
                record.user          = static_cast<uint64_t>(user);
                record.size          = req_size;
                record.extent        = extent;
                record.fault         = static_cast<uint64_t>(fault_addr);
                record.side          = side;
                record.signal        = static_cast<uint32_t>(sig);

                // Exactly one write of the full fixed record.  The fd is a
                // non-blocking pipe: a full pipe yields EAGAIN and the
                // record is dropped; we never wait or retry.
                ssize_t written = ::write(fd, &record, sizeof(record));
                (void) written;

                attributed = true;
                break;  // One fault produces at most one record.
            }
        }
    }

    (void) attributed;  // Attribution is only used to keep the logic explicit.
    forward_to_original(sig, info, ctx);
}

/// Overflow-checked computation of the data span and total mapping size.
bool compute_layout(size_t requested, size_t ps,
                    size_t & extent_out, size_t & total_out) {
    // Round the request up to the runtime page size.
    if (requested > SIZE_MAX - (ps - 1U)) {
        return false;
    }
    const size_t extent = (requested + ps - 1U) & ~(ps - 1U);

    // Add the front and back guard pages, checking every addition.
    if (extent > SIZE_MAX - 2U * ps) {
        return false;
    }
    const size_t total = extent + 2U * ps;

    extent_out = extent;
    total_out = total;
    return true;
}

}  // namespace

extern "C" int diehard_guard_begin(int report_fd, size_t max_live) {
    if (report_fd < 0 || max_live == 0 || max_live > MAX_MAX_LIVE) {
        errno = EINVAL;
        return -1;
    }

    // Validate the descriptor without assuming its type beyond the contract.
    const int fd_flags = ::fcntl(report_fd, F_GETFL);
    if (fd_flags < 0) {
        return -1;  // errno from fcntl.
    }
    // The report pipe must never make the signal handler wait: ensure the
    // write end is non-blocking (compliant callers already set it).  A full
    // pipe then makes the single record write fail with EAGAIN and the
    // record is dropped instead of blocking the fault context.
    if ((fd_flags & O_NONBLOCK) == 0) {
        if (::fcntl(report_fd, F_SETFL, fd_flags | O_NONBLOCK) != 0) {
            return -1;
        }
    }

    const long page_long = ::sysconf(_SC_PAGESIZE);
    if (page_long <= 0) {
        return -1;  // errno from sysconf.
    }
    const size_t ps = static_cast<size_t>(page_long);
    if ((ps & (ps - 1U)) != 0) {
        errno = EINVAL;  // Page size is expected to be a power of two.
        return -1;
    }

    if (max_live > SIZE_MAX / sizeof(GuardSlot)) {
        errno = EOVERFLOW;
        return -1;
    }
    const size_t slot_bytes = max_live * sizeof(GuardSlot);

    GuardState & st = g_state;
    std::lock_guard<std::mutex> lock(st.mu);

    if (st.active.load(std::memory_order_acquire)) {
        errno = EBUSY;  // A session is already active.
        return -1;
    }

    // Query and vet the original dispositions BEFORE allocating or changing
    // anything, so an unsupported disposition leaves no partial config.
    struct sigaction old_segv {};
    struct sigaction old_bus {};
    if (::sigaction(SIGSEGV, nullptr, &old_segv) != 0) {
        return -1;
    }
    if (::sigaction(SIGBUS, nullptr, &old_bus) != 0) {
        return -1;
    }
    if (original_action_rejected(old_segv) ||
        original_action_rejected(old_bus)) {
        errno = EPERM;
        return -1;
    }

    // The slot table is a direct anonymous mapping: its allocation does not
    // pass through the replaced xxmalloc path and cannot throw.
    void * slot_mem = ::mmap(nullptr, slot_bytes, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (slot_mem == MAP_FAILED) {
        return -1;  // errno from mmap.
    }
    GuardSlot * slots = static_cast<GuardSlot *>(slot_mem);
    for (size_t i = 0; i < max_live; ++i) {
        ::new (static_cast<void *>(&slots[i])) GuardSlot();
        slots[i].seq.store(0, std::memory_order_relaxed);
        slots[i].allocation_id.store(0, std::memory_order_relaxed);
        slots[i].user.store(0, std::memory_order_relaxed);
        slots[i].size.store(0, std::memory_order_relaxed);
        slots[i].extent.store(0, std::memory_order_relaxed);
        slots[i].state.store(SLOT_FREE, std::memory_order_relaxed);
    }

    // Commit the complete registry before installing any handler; a signal
    // can therefore never observe a half-published configuration.
    st.old_action[0] = old_segv;
    st.old_action[1] = old_bus;
    st.report_fd.store(report_fd, std::memory_order_release);
    st.page_size.store(ps, std::memory_order_release);
    st.max_live.store(max_live, std::memory_order_release);
    st.live_count.store(0, std::memory_order_relaxed);
    st.in_flight.store(0, std::memory_order_relaxed);
    st.next_id.store(1, std::memory_order_relaxed);
    st.slots.store(slots, std::memory_order_release);
    st.active.store(true, std::memory_order_release);

    struct sigaction new_segv {};
    new_segv.sa_sigaction = &guard_signal_handler;
    new_segv.sa_flags = SA_SIGINFO;  // No SA_RESETHAND / SA_NODEFER.
    sigemptyset(&new_segv.sa_mask);
    new_segv.sa_mask = old_segv.sa_mask;  // Preserve the old mask set.

    if (::sigaction(SIGSEGV, &new_segv, nullptr) != 0) {
        st.active.store(false, std::memory_order_release);
        st.slots.store(nullptr, std::memory_order_release);
        st.max_live.store(0, std::memory_order_release);
        (void) ::munmap(slot_mem, slot_bytes);
        return -1;
    }

    struct sigaction new_bus = new_segv;
    new_bus.sa_mask = old_bus.sa_mask;

    if (::sigaction(SIGBUS, &new_bus, nullptr) != 0) {
        // Roll the one installed action back to its original disposition.
        (void) ::sigaction(SIGSEGV, &old_segv, nullptr);
        st.active.store(false, std::memory_order_release);
        st.slots.store(nullptr, std::memory_order_release);
        st.max_live.store(0, std::memory_order_release);
        (void) ::munmap(slot_mem, slot_bytes);
        return -1;
    }

    return 0;
}

extern "C" int diehard_guard_end(void) {
    GuardState & st = g_state;
    std::lock_guard<std::mutex> lock(st.mu);

    if (!st.active.load(std::memory_order_acquire)) {
        errno = ESRCH;
        return -1;
    }

    if (st.live_count.load(std::memory_order_acquire) != 0 ||
        st.in_flight.load(std::memory_order_acquire) != 0) {
        // Active objects or concurrent mapper calls: keep the mode.
        errno = EBUSY;
        return -1;
    }

    const struct sigaction restore_segv = st.old_action[0];
    const struct sigaction restore_bus = st.old_action[1];

    // Restore the original signal actions first.
    if (::sigaction(SIGSEGV, &restore_segv, nullptr) != 0) {
        return -1;
    }
    if (::sigaction(SIGBUS, &restore_bus, nullptr) != 0) {
        (void) ::sigaction(SIGSEGV, &st.old_action[0], nullptr);
        return -1;
    }

    // Tear the registry down.  No mapper entry can observe active==true
    // after this point because dispatch takes st.mu for the active check
    // and this lock is still held here.
    st.active.store(false, std::memory_order_release);
    GuardSlot * slots = st.slots.load(std::memory_order_acquire);
    const size_t slot_bytes = st.max_live.load(std::memory_order_acquire) * sizeof(GuardSlot);
    st.slots.store(nullptr, std::memory_order_release);
    st.max_live.store(0, std::memory_order_release);
    st.report_fd.store(-1, std::memory_order_release);
    st.page_size.store(0, std::memory_order_release);

    if (slots != nullptr) {
        (void) ::munmap(static_cast<void *>(slots), slot_bytes);
    }
    return 0;
}

extern "C" int diehard_guard_active(void) {
    return g_state.active.load(std::memory_order_acquire) ? 1 : 0;
}

extern "C" void * diehard_guard_mapper_map(size_t requested_size) {
    GuardState & st = g_state;

    // The active check and the in-flight accounting are one critical
    // section: a concurrent end() either sees the increment (and fails)
    // or runs first and the caller takes the legacy delegation below.
    {
        std::lock_guard<std::mutex> lock(st.mu);
        if (!st.active.load(std::memory_order_acquire)) {
            return HL::MmapWrapper::map(requested_size);
        }
        st.in_flight.fetch_add(1, std::memory_order_acq_rel);
    }

    void * result = nullptr;
    const size_t ps = st.page_size.load(std::memory_order_acquire);

    // Zero requests are normalized to 16 bytes by the outer ANSIWrapper on
    // the production path, so the guarded mapper normally never sees zero.
    // For direct LargeHeap use, mirror MmapWrapper::map(0) -> NULL rather
    // than building a degenerate zero-extent layout.
    if (requested_size == 0) {
        st.in_flight.fetch_sub(1, std::memory_order_acq_rel);
        return nullptr;
    }

    size_t extent = 0;
    size_t total = 0;
    if (compute_layout(requested_size, ps, extent, total)) {
        void * base = ::mmap(nullptr, total, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (base != MAP_FAILED) {
            char * base_bytes = static_cast<char *>(base);
            void * user = base_bytes + ps;

            const bool guards_ok =
                ::mprotect(base, ps, PROT_NONE) == 0 &&
                ::mprotect(base_bytes + ps + extent, ps, PROT_NONE) == 0;

            if (guards_ok) {
                bool published = false;
                {
                    std::lock_guard<std::mutex> lock(st.mu);
                    GuardSlot * slots = st.slots.load(std::memory_order_acquire);
                    const size_t n = st.max_live.load(std::memory_order_acquire);
                    if (slots != nullptr) {
                        for (size_t i = 0; i < n; ++i) {
                            GuardSlot & slot = slots[i];
                            if (slot.state.load(std::memory_order_acquire) != SLOT_FREE) {
                                continue;
                            }

                            const uint64_t seq = slot.seq.load(std::memory_order_acquire);
                            slot.seq.store(seq + 1U, std::memory_order_release);  // odd

                            const uint64_t id =
                                st.next_id.fetch_add(1, std::memory_order_relaxed);
                            slot.allocation_id.store(id, std::memory_order_release);
                            slot.user.store(
                                reinterpret_cast<uintptr_t>(user),
                                std::memory_order_release);
                            slot.size.store(requested_size, std::memory_order_release);
                            slot.extent.store(extent, std::memory_order_release);
                            slot.state.store(SLOT_LIVE, std::memory_order_release);
                            slot.seq.store(seq + 2U, std::memory_order_release);  // even

                            st.live_count.fetch_add(1, std::memory_order_acq_rel);
                            published = true;
                            break;
                        }
                    }
                }

                if (published) {
                    result = user;
                } else {
                    // Slot exhaustion: release the mapping and report NULL.
                    // There is deliberately no fallback to an unguarded
                    // successful allocation.
                    (void) ::munmap(base, total);
                }
            } else {
                (void) ::munmap(base, total);
            }
        }
        // mmap failure or layout overflow simply leaves result == nullptr.
    }

    st.in_flight.fetch_sub(1, std::memory_order_acq_rel);
    return result;
}

extern "C" void diehard_guard_mapper_unmap(void * user_ptr,
                                           size_t received_size) {
    GuardState & st = g_state;

    bool active_now;
    {
        std::lock_guard<std::mutex> lock(st.mu);
        active_now = st.active.load(std::memory_order_acquire);
        if (active_now) {
            st.in_flight.fetch_add(1, std::memory_order_acq_rel);
        }
    }

    if (!active_now) {
        // Mode inactive (never begun / already ended): original behavior.
        HL::MmapWrapper::unmap(user_ptr, received_size);
        return;
    }

    const uintptr_t target = reinterpret_cast<uintptr_t>(user_ptr);
    void * mapping_base = nullptr;
    size_t mapping_total = 0;
    bool guarded = false;

    {
        std::lock_guard<std::mutex> lock(st.mu);
        GuardSlot * slots = st.slots.load(std::memory_order_acquire);
        const size_t n = st.max_live.load(std::memory_order_acquire);
        const size_t ps = st.page_size.load(std::memory_order_acquire);
        if (slots != nullptr) {
            for (size_t i = 0; i < n; ++i) {
                GuardSlot & slot = slots[i];
                if (slot.state.load(std::memory_order_acquire) == SLOT_LIVE &&
                    slot.user.load(std::memory_order_acquire) == target) {
                    // Claim the slot before unmapping so a concurrent
                    // signal cannot attribute against a disappearing map.
                    slot.state.store(SLOT_DYING, std::memory_order_release);
                    const size_t extent =
                        static_cast<size_t>(slot.extent.load(std::memory_order_acquire));
                    mapping_base = reinterpret_cast<void *>(target - ps);
                    mapping_total = extent + 2U * ps;
                    guarded = true;
                    break;
                }
            }
        }
    }

    if (!guarded) {
        // Not a guarded object (e.g. a legacy mapping created while the
        // mode was inactive): use the exact original release path.
        HL::MmapWrapper::unmap(user_ptr, received_size);
        st.in_flight.fetch_sub(1, std::memory_order_acq_rel);
        return;
    }

    // Release the whole three-part mapping immediately; no delay queue.
    (void) ::munmap(mapping_base, mapping_total);

    {
        std::lock_guard<std::mutex> lock(st.mu);
        GuardSlot * slots = st.slots.load(std::memory_order_acquire);
        const size_t n = st.max_live.load(std::memory_order_acquire);
        if (slots != nullptr) {
            for (size_t i = 0; i < n; ++i) {
                GuardSlot & slot = slots[i];
                if (slot.state.load(std::memory_order_acquire) == SLOT_DYING &&
                    slot.user.load(std::memory_order_acquire) == target) {
                    slot.state.store(SLOT_FREE, std::memory_order_release);
                    slot.allocation_id.store(0, std::memory_order_release);
                    slot.user.store(0, std::memory_order_release);
                    slot.size.store(0, std::memory_order_release);
                    slot.extent.store(0, std::memory_order_release);
                    // seq is left at its stable even value; the next
                    // publisher performs its own odd/even transition.
                    break;
                }
            }
        }
        st.live_count.fetch_sub(1, std::memory_order_acq_rel);
        st.in_flight.fetch_sub(1, std::memory_order_acq_rel);
    }
}
