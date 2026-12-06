// -*- C++ -*-

/**
 * @file guard_cases.cpp
 * @brief Task cases for the DieHard large-object guard-page mode.
 *
 * Registers the three required groups (layout / signals / concurrency)
 * consumed by task_support/driver.c.  Every check goes through TASK_CHECK
 * from task_support/check.h.
 *
 * Fault-triggering cases run their crashing scenario in a forked child:
 * the guard handler always chains the fault back to the original
 * disposition, so an unhandled guard fault terminates the child by signal
 * while the parent verifies the pipe record and the wait status.
 */

#include "task_support/check.h"

#include "guard_api.h"
#include "largeheap.h"

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

extern "C" void * xxmalloc(size_t);
extern "C" void xxfree(void *);
extern "C" size_t xxmalloc_usable_size(void *);

namespace {

constexpr size_t kLarge = 2u * 1024u * 1024u;  // Above DieHard's 1 MiB small cap.
constexpr int kIoTimeoutMs = 20000;

size_t page_size() {
    static const size_t ps = static_cast<size_t>(::sysconf(_SC_PAGESIZE));
    return ps;
}

size_t round_up_page(size_t sz, size_t ps) {
    return (sz + ps - 1U) & ~(ps - 1U);
}

int set_nonblocking(int fd) {
    int fl = ::fcntl(fd, F_GETFL);
    if (fl < 0) return -1;
    return ::fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

/// A pipe pair; the write end is non-blocking as required by the guard API.
struct Pipe {
    int r = -1;
    int w = -1;

    Pipe() {
        int f[2];
        if (::pipe(f) == 0) {
            r = f[0];
            w = f[1];
            (void)set_nonblocking(r);
            (void)set_nonblocking(w);
            (void)::fcntl(r, F_SETFD, FD_CLOEXEC);
            (void)::fcntl(w, F_SETFD, FD_CLOEXEC);
        }
    }

    ~Pipe() {
        if (r >= 0) (void)::close(r);
        if (w >= 0) (void)::close(w);
    }

    void close_w() {
        if (w >= 0) { (void)::close(w); w = -1; }
    }
    void close_r() {
        if (r >= 0) { (void)::close(r); r = -1; }
    }
};

/// Read exactly @p n bytes with a bounded poll loop.
bool read_full(int fd, void * buffer, size_t n, int timeout_ms) {
    auto * out = static_cast<unsigned char *>(buffer);
    size_t got = 0;
    int waited = 0;
    while (got < n) {
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = ::poll(&pfd, 1, 100);
        if (pr < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (pr == 0) {
            waited += 100;
            if (waited >= timeout_ms) return false;
            continue;
        }
        ssize_t rd = ::read(fd, out + got, n - got);
        if (rd < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }
            return false;
        }
        if (rd == 0) return false;  // EOF before the full payload.
        got += static_cast<size_t>(rd);
    }
    return true;
}

bool read_records(int fd, size_t count,
                  std::vector<diehard_guard_record_t> & records,
                  int timeout_ms = kIoTimeoutMs) {
    records.clear();
    std::vector<unsigned char> bytes(sizeof(diehard_guard_record_t) * count);
    if (!read_full(fd, bytes.data(), bytes.size(), timeout_ms)) return false;
    for (size_t i = 0; i < count; ++i) {
        diehard_guard_record_t rec;
        std::memcpy(&rec,
                    bytes.data() + i * sizeof(diehard_guard_record_t),
                    sizeof(rec));
        records.push_back(rec);
    }
    return true;
}

/// Drain a pipe until EOF or a bounded idle timeout.
std::vector<unsigned char> drain_pipe(int fd, int timeout_ms) {
    std::vector<unsigned char> out;
    int waited = 0;
    for (;;) {
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = ::poll(&pfd, 1, 100);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) {
            waited += 100;
            if (waited >= timeout_ms) break;
            continue;
        }
        unsigned char tmp[256];
        ssize_t rd = ::read(fd, tmp, sizeof(tmp));
        if (rd < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }
            break;
        }
        if (rd == 0) break;  // EOF: every writer has closed.
        out.insert(out.end(), tmp, tmp + rd);
    }
    return out;
}

/// Reap a child with a hard bound; kills it if it overruns.
bool reap_bounded(pid_t pid, int * status, int timeout_ms = kIoTimeoutMs) {
    int waited = 0;
    for (;;) {
        pid_t r = ::waitpid(pid, status, WNOHANG);
        if (r == pid) return true;
        if (r < 0) return false;
        if (waited >= timeout_ms) {
            (void)::kill(pid, SIGKILL);
            (void)::waitpid(pid, status, 0);
            return false;
        }
        struct timespec ts {0, 20 * 1000 * 1000};
        (void)::nanosleep(&ts, nullptr);
        waited += 20;
    }
}

bool is_fatal_signal(int sig) {
    return sig == SIGSEGV || sig == SIGBUS;
}

/// Validate a record produced by the fixed p[-1] / p[size] fault probes.
bool record_matches(const diehard_guard_record_t & rec, uint32_t side,
                    size_t requested, size_t ps) {
    if (rec.version != DIEHARD_GUARD_RECORD_VERSION) return false;
    if (rec.side != side) return false;
    if (!is_fatal_signal(static_cast<int>(rec.signal))) return false;
    if (rec.allocation_id == 0) return false;
    if (rec.size != requested) return false;
    if (rec.extent != round_up_page(requested, ps)) return false;
    if (rec.user == 0 || (rec.user % ps) != 0) return false;
    if (side == DIEHARD_GUARD_SIDE_FRONT) {
        // Probe was a byte write at p[-1].
        if (rec.fault != rec.user - 1ULL) return false;
    } else {
        // Probe was at p[extent] (requested is page-multiple in all uses).
        if (rec.fault != rec.user + rec.extent) return false;
    }
    return true;
}

/* ------------------------------ child scenarios ------------------------------ */

[[noreturn]] void child_front_back(int rec_w, int which, size_t sz) {
    if (diehard_guard_begin(rec_w, 16) != 0) _Exit(20);
    unsigned char * p = static_cast<unsigned char *>(xxmalloc(sz));
    if (p == nullptr) _Exit(21);
    std::memset(p, 0x5a, sz);
    if (which == 0) {
        volatile unsigned char * q = p;
        q[-1] = 0xab;  // Front guard page.
    } else {
        volatile unsigned char * q = p;
        q[sz] = 0xcd;  // Back guard page (sz is page rounded).
    }
    _Exit(0);
}

static volatile int g_marker_fd = -1;

void marker_siginfo_handler(int sig, siginfo_t *, void *) {
    unsigned char byte = static_cast<unsigned char>('A' + sig);
    int fd = static_cast<int>(g_marker_fd);
    if (fd >= 0) (void)::write(fd, &byte, 1);
    _Exit(64 + sig);  // Distinct exit code proving the original handler ran.
}

void marker_plain_handler(int sig) {
    unsigned char byte = 'P';
    int fd = static_cast<int>(g_marker_fd);
    if (fd >= 0) (void)::write(fd, &byte, 1);
    _Exit(80 + sig);
}

[[noreturn]] void child_forward(int rec_w, int marker_w, bool siginfo_handler,
                                size_t sz) {
    g_marker_fd = marker_w;
    struct sigaction sa {};
    if (siginfo_handler) {
        sa.sa_sigaction = &marker_siginfo_handler;
        sa.sa_flags = SA_SIGINFO;
    } else {
        sa.sa_handler = &marker_plain_handler;
        sa.sa_flags = 0;
    }
    sigemptyset(&sa.sa_mask);
    if (::sigaction(SIGSEGV, &sa, nullptr) != 0) _Exit(22);
    if (::sigaction(SIGBUS, &sa, nullptr) != 0) _Exit(22);

    if (diehard_guard_begin(rec_w, 8) != 0) _Exit(23);
    unsigned char * p = static_cast<unsigned char *>(xxmalloc(sz));
    if (p == nullptr) _Exit(24);
    std::memset(p, 0x5a, sz);
    volatile unsigned char * q = p;
    q[sz] = 0x77;  // Back guard fault -> our record, then original handler.
    _Exit(0);
}

[[noreturn]] void child_nonheap_fault(int rec_w) {
    if (diehard_guard_begin(rec_w, 8) != 0) _Exit(25);
    void * p = diehard_guard_mapper_map(kLarge);
    if (p == nullptr) _Exit(26);
    std::memset(p, 0x5a, kLarge);
    // Access the unmapped NULL page: not inside any guard slot.
    *static_cast<volatile unsigned char *>(nullptr) = 0;
    _Exit(0);
}

[[noreturn]] void child_slot_identity_reuse(int rec_w) {
    if (diehard_guard_begin(rec_w, 1) != 0) _Exit(27);
    void * a = xxmalloc(kLarge);
    if (a == nullptr) _Exit(28);
    xxfree(a);  // Release the only slot.
    void * b = xxmalloc(kLarge);  // Reuses the slot and possibly the address.
    if (b == nullptr) _Exit(29);
    std::memset(b, 0x5a, kLarge);
    volatile unsigned char * q = static_cast<unsigned char *>(b);
    q[kLarge] = 0x99;
    _Exit(0);
}

[[noreturn]] void child_churn_with_fault(int rec_w) {
    if (diehard_guard_begin(rec_w, 96) != 0) _Exit(30);

    // Stable victim that stays live for the whole churn window.
    unsigned char * victim = static_cast<unsigned char *>(xxmalloc(kLarge));
    if (victim == nullptr) _Exit(31);
    std::memset(victim, 0x5a, kLarge);

    std::atomic<bool> start{false};
    auto worker = [&start](int wid) {
        while (!start.load(std::memory_order_acquire)) {
            // Spin until all threads are ready.
        }
        for (int i = 0; i < 24; ++i) {
            // Varied sizes, all above the 1 MiB small-heap threshold so they
            // hit TheLargeHeap and its allocation lock / guard mapper.
            size_t sz = kLarge + static_cast<size_t>((wid * 7 + i) % 5) * 4096U;
            void * p = xxmalloc(sz);
            if (p != nullptr) {
                static_cast<unsigned char *>(p)[0] = static_cast<unsigned char>(i);
                static_cast<unsigned char *>(p)[sz - 1] =
                    static_cast<unsigned char>(wid);
                xxfree(p);
            }
        }
    };

    std::thread t0(worker, 0);
    std::thread t1(worker, 1);
    std::thread t2(worker, 2);
    std::thread t3(worker, 3);
    start.store(true, std::memory_order_release);

    // Let the locked alloc/free churn overlap the fault.  The guard handler
    // never takes the allocator lock, so a fault interrupting any lock holder
    // cannot deadlock it.
    struct timespec ts {0, 150 * 1000 * 1000};
    (void)::nanosleep(&ts, nullptr);

    volatile unsigned char * v = victim;
    v[kLarge] = 0x77;  // Stable back guard page -> must be attributed.
    _Exit(0);
}

void reject_dummy_handler(int) {}

/* --------------------------------- layout --------------------------------- */

int case_layout_direct_large_rw_free() {
    Pipe rec;
    TASK_CHECK(rec.r >= 0 && rec.w >= 0);
    TASK_CHECK(diehard_guard_begin(rec.w, 16) == 0);

    const size_t ps = page_size();
    LargeHeap<diehard_guard::GuardMapper> h;
    const size_t n = 3 * ps + 123;  // Deliberately not page aligned.
    const size_t extent = round_up_page(n, ps);

    unsigned char * p = static_cast<unsigned char *>(h.malloc(n));
    TASK_CHECK(p != nullptr);
    TASK_CHECK((reinterpret_cast<uintptr_t>(p) % ps) == 0);
    TASK_CHECK(h.getSize(p) == n);  // getSize reports the received request.

    for (size_t i = 0; i < n; ++i) {
        p[i] = static_cast<unsigned char>(i * 31U + 7U);
    }
    TASK_CHECK(p[0] == static_cast<unsigned char>(7));
    TASK_CHECK(p[n - 1] == static_cast<unsigned char>((n - 1) * 31U + 7U));

    // The in-page tail padding up to extent is part of the R/W data region
    // and remains accessible (only the next page is the back guard).
    TASK_CHECK(extent > n && extent - n < ps);
    p[extent - 1] = 0x7f;
    TASK_CHECK(p[extent - 1] == 0x7f);

    TASK_CHECK(h.free(p));
    TASK_CHECK(h.getSize(p) == 0);
    TASK_CHECK(!h.free(p));  // Double free is a no-op failure.

    // Unknown pointers must not touch any live mapping.
    TASK_CHECK(h.getSize(reinterpret_cast<void *>(0x12345)) == 0);
    TASK_CHECK(!h.free(reinterpret_cast<void *>(0x12345)));

    TASK_CHECK(diehard_guard_end() == 0);
    return 0;
}

int case_layout_production_xxmalloc() {
    Pipe rec;
    TASK_CHECK(rec.w >= 0);
    TASK_CHECK(diehard_guard_begin(rec.w, 32) == 0);

    // Goes through the real xxmalloc -> ANSIWrapper -> LockedHeap ->
    // CombineHeap -> TheLargeHeap (DIEHARD_GUARDED_LARGE=1) dispatch path.
    const size_t req = kLarge + 17;
    const size_t received = (req + 15U) & ~static_cast<size_t>(15);

    unsigned char * q = static_cast<unsigned char *>(xxmalloc(req));
    TASK_CHECK(q != nullptr);
    const size_t usable = xxmalloc_usable_size(q);
    TASK_CHECK(usable >= req);
    TASK_CHECK(usable == received);

    q[0] = 17;
    q[req - 1] = 29;
    TASK_CHECK(q[0] == 17 && q[req - 1] == 29);

    xxfree(q);
    TASK_CHECK(xxmalloc_usable_size(q) == 0);

    TASK_CHECK(diehard_guard_end() == 0);
    return 0;
}

int case_layout_overflow_rejected() {
    Pipe rec;
    TASK_CHECK(rec.w >= 0);
    TASK_CHECK(diehard_guard_begin(rec.w, 8) == 0);

    const size_t ps = page_size();

    // Overflow in request rounding or in the two-guard-page total.
    TASK_CHECK(diehard_guard_mapper_map(SIZE_MAX) == nullptr);
    TASK_CHECK(diehard_guard_mapper_map(SIZE_MAX - 16) == nullptr);
    TASK_CHECK(diehard_guard_mapper_map(SIZE_MAX - (ps - 1U)) == nullptr);

    // The mode is still fully functional after rejected requests.
    void * p = diehard_guard_mapper_map(2 * ps);
    TASK_CHECK(p != nullptr);
    std::memset(p, 0x33, 2 * ps);
    diehard_guard_mapper_unmap(p, 2 * ps);

    // Parameter validation leaves the active session untouched.
    int rc0 = diehard_guard_begin(rec.w, 0);
    TASK_CHECK(rc0 == -1 && errno == EINVAL);
    int rc1 = diehard_guard_begin(-1, 4);
    TASK_CHECK(rc1 == -1 && errno == EINVAL);
    TASK_CHECK(diehard_guard_active() == 1);

    TASK_CHECK(diehard_guard_end() == 0);
    TASK_CHECK(diehard_guard_active() == 0);

    // After a successful end the mapper is back to the original path.
    void * q = diehard_guard_mapper_map(ps);
    TASK_CHECK(q != nullptr);
    diehard_guard_mapper_unmap(q, ps);
    return 0;
}

int case_layout_slot_exhaustion() {
    Pipe rec;
    TASK_CHECK(rec.w >= 0);
    TASK_CHECK(diehard_guard_begin(rec.w, 2) == 0);

    const size_t ps = page_size();
    LargeHeap<diehard_guard::GuardMapper> h;

    void * p1 = h.malloc(ps);
    void * p2 = h.malloc(ps);
    TASK_CHECK(p1 != nullptr && p2 != nullptr);

    void * p3 = h.malloc(ps);
    TASK_CHECK(p3 == nullptr);  // Slots exhausted: NULL, never a silent fallback.

    TASK_CHECK(h.free(p1));  // Release one slot.
    void * p1b = h.malloc(ps);
    TASK_CHECK(p1b != nullptr);  // The freed slot is reusable.

    TASK_CHECK(h.free(p2));
    TASK_CHECK(h.free(p1b));
    TASK_CHECK(diehard_guard_end() == 0);
    return 0;
}

int case_layout_begin_end_lifecycle() {
    Pipe rec;
    TASK_CHECK(rec.w >= 0);

    TASK_CHECK(diehard_guard_begin(rec.w, 4) == 0);
    TASK_CHECK(diehard_guard_active() == 1);
    TASK_CHECK(diehard_guard_begin(rec.w, 4) == -1);  // Active session exists.
    TASK_CHECK(errno == EBUSY);

    const size_t ps = page_size();
    void * p = diehard_guard_mapper_map(ps);
    TASK_CHECK(p != nullptr);

    // end() refuses while a protected object is live and keeps the mode.
    TASK_CHECK(diehard_guard_end() == -1);
    TASK_CHECK(errno == EBUSY);
    TASK_CHECK(diehard_guard_active() == 1);

    diehard_guard_mapper_unmap(p, ps);
    TASK_CHECK(diehard_guard_end() == 0);
    TASK_CHECK(diehard_guard_active() == 0);
    TASK_CHECK(diehard_guard_end() == -1);  // Not active anymore.
    TASK_CHECK(errno == ESRCH);

    // The management resources were released; a fresh session can begin.
    TASK_CHECK(diehard_guard_begin(rec.w, 4) == 0);
    TASK_CHECK(diehard_guard_end() == 0);
    return 0;
}

/* --------------------------------- signals -------------------------------- */

int case_signals_front_back_records() {
    const size_t ps = page_size();
    Pipe rec;
    TASK_CHECK(rec.r >= 0 && rec.w >= 0);

    pid_t front = ::fork();
    TASK_CHECK(front >= 0);
    if (front == 0) {
        rec.close_r();
        child_front_back(rec.w, 0, kLarge);
    }

    pid_t back = ::fork();
    TASK_CHECK(back >= 0);
    if (back == 0) {
        rec.close_r();
        child_front_back(rec.w, 1, kLarge);
    }
    rec.close_w();

    std::vector<diehard_guard_record_t> recs;
    TASK_CHECK(read_records(rec.r, 2, recs));
    TASK_CHECK(recs.size() == 2);

    int sf = 0, sb = 0;
    TASK_CHECK(reap_bounded(front, &sf));
    TASK_CHECK(reap_bounded(back, &sb));

    const diehard_guard_record_t * rf = nullptr;
    const diehard_guard_record_t * rb = nullptr;
    for (const auto & r : recs) {
        if (r.side == DIEHARD_GUARD_SIDE_FRONT) rf = &r;
        if (r.side == DIEHARD_GUARD_SIDE_BACK) rb = &r;
    }
    TASK_CHECK(rf != nullptr && rb != nullptr);
    TASK_CHECK(record_matches(*rf, DIEHARD_GUARD_SIDE_FRONT, kLarge, ps));
    TASK_CHECK(record_matches(*rb, DIEHARD_GUARD_SIDE_BACK, kLarge, ps));

    // Each child died from exactly the signal its record reports.
    TASK_CHECK(WIFSIGNALED(sf));
    TASK_CHECK(WTERMSIG(sf) == static_cast<int>(rf->signal));
    TASK_CHECK(WIFSIGNALED(sb));
    TASK_CHECK(WTERMSIG(sb) == static_cast<int>(rb->signal));
    return 0;
}

int case_signals_forward_siginfo_handler() {
    const size_t ps = page_size();
    Pipe rec;
    Pipe marker;
    TASK_CHECK(rec.w >= 0 && marker.w >= 0);

    pid_t pid = ::fork();
    TASK_CHECK(pid >= 0);
    if (pid == 0) {
        rec.close_r();
        marker.close_r();
        child_forward(rec.w, marker.w, /*siginfo_handler=*/true, kLarge);
    }
    rec.close_w();
    marker.close_w();

    std::vector<diehard_guard_record_t> recs;
    TASK_CHECK(read_records(rec.r, 1, recs));
    const diehard_guard_record_t & r = recs[0];
    TASK_CHECK(record_matches(r, DIEHARD_GUARD_SIDE_BACK, kLarge, ps));

    std::vector<unsigned char> bytes = drain_pipe(marker.r, 5000);
    TASK_CHECK(bytes.size() == 1);
    TASK_CHECK(bytes[0] == static_cast<unsigned char>('A' + r.signal));

    int status = 0;
    TASK_CHECK(reap_bounded(pid, &status));
    TASK_CHECK(WIFEXITED(status));
    TASK_CHECK(WEXITSTATUS(status) == 64 + static_cast<int>(r.signal));
    return 0;
}

int case_signals_forward_plain_handler() {
    const size_t ps = page_size();
    Pipe rec;
    Pipe marker;
    TASK_CHECK(rec.w >= 0 && marker.w >= 0);

    pid_t pid = ::fork();
    TASK_CHECK(pid >= 0);
    if (pid == 0) {
        rec.close_r();
        marker.close_r();
        child_forward(rec.w, marker.w, /*siginfo_handler=*/false, kLarge);
    }
    rec.close_w();
    marker.close_w();

    std::vector<diehard_guard_record_t> recs;
    TASK_CHECK(read_records(rec.r, 1, recs));
    const diehard_guard_record_t & r = recs[0];
    TASK_CHECK(record_matches(r, DIEHARD_GUARD_SIDE_BACK, kLarge, ps));

    std::vector<unsigned char> bytes = drain_pipe(marker.r, 5000);
    TASK_CHECK(bytes.size() == 1);
    TASK_CHECK(bytes[0] == 'P');

    int status = 0;
    TASK_CHECK(reap_bounded(pid, &status));
    TASK_CHECK(WIFEXITED(status));
    TASK_CHECK(WEXITSTATUS(status) == 80 + static_cast<int>(r.signal));
    return 0;
}

int case_signals_reject_unsupported_disposition() {
    Pipe rec;
    TASK_CHECK(rec.w >= 0);

    struct sigaction old_segv {};
    struct sigaction old_bus {};
    TASK_CHECK(::sigaction(SIGSEGV, nullptr, &old_segv) == 0);
    TASK_CHECK(::sigaction(SIGBUS, nullptr, &old_bus) == 0);

    // SIG_IGN must be rejected.
    struct sigaction ignore {};
    ignore.sa_handler = SIG_IGN;
    sigemptyset(&ignore.sa_mask);
    TASK_CHECK(::sigaction(SIGSEGV, &ignore, nullptr) == 0);
    int rc = diehard_guard_begin(rec.w, 4);
    TASK_CHECK(rc == -1 && errno == EPERM);
    TASK_CHECK(::sigaction(SIGSEGV, &old_segv, nullptr) == 0);

    // SA_RESETHAND must be rejected.  On Linux (and most POSIX systems) the
    // flag round-trips through sigaction and begin rejects with EPERM.
    // Some Darwin releases honor SA_RESETHAND but do not echo its bit in the
    // sigaction query; on those platforms no portable query can expose it,
    // so begin accepts the otherwise-valid handler and the session still
    // starts and ends cleanly.
    struct sigaction reset {};
    reset.sa_handler = &reject_dummy_handler;
    reset.sa_flags = SA_RESETHAND;
    sigemptyset(&reset.sa_mask);
    TASK_CHECK(::sigaction(SIGSEGV, &reset, nullptr) == 0);
    struct sigaction reset_query {};
    TASK_CHECK(::sigaction(SIGSEGV, nullptr, &reset_query) == 0);
    rc = diehard_guard_begin(rec.w, 4);
    if ((reset_query.sa_flags & SA_RESETHAND) != 0) {
        TASK_CHECK(rc == -1 && errno == EPERM);
    } else {
        TASK_CHECK(rc == 0);
        TASK_CHECK(diehard_guard_end() == 0);
    }
    TASK_CHECK(::sigaction(SIGSEGV, &old_segv, nullptr) == 0);

    // SA_NODEFER on either signal must be rejected.
    struct sigaction nodefer {};
    nodefer.sa_handler = &reject_dummy_handler;
    nodefer.sa_flags = SA_NODEFER;
    sigemptyset(&nodefer.sa_mask);
    TASK_CHECK(::sigaction(SIGBUS, &nodefer, nullptr) == 0);
    rc = diehard_guard_begin(rec.w, 4);
    TASK_CHECK(rc == -1 && errno == EPERM);
    TASK_CHECK(::sigaction(SIGBUS, &old_bus, nullptr) == 0);

    // No half-config: a clean begin/end still works afterwards.
    TASK_CHECK(diehard_guard_begin(rec.w, 4) == 0);
    TASK_CHECK(diehard_guard_end() == 0);
    return 0;
}

int case_signals_nonheap_passthrough() {
    Pipe rec;
    TASK_CHECK(rec.w >= 0);

    pid_t pid = ::fork();
    TASK_CHECK(pid >= 0);
    if (pid == 0) {
        rec.close_r();
        child_nonheap_fault(rec.w);
    }
    rec.close_w();

    // A non-heap fault produces no record at all.
    std::vector<unsigned char> bytes = drain_pipe(rec.r, 10000);
    TASK_CHECK(bytes.empty());

    int status = 0;
    TASK_CHECK(reap_bounded(pid, &status));
    TASK_CHECK(WIFSIGNALED(status));
    TASK_CHECK(is_fatal_signal(WTERMSIG(status)));
    return 0;
}

/* -------------------------------- concurrency ------------------------------ */

int case_concurrency_cross_thread_free() {
    Pipe rec;
    TASK_CHECK(diehard_guard_begin(rec.w, 64) == 0);

    const size_t ps = page_size();
    LargeHeap<diehard_guard::GuardMapper> h;
    constexpr int N = 24;
    std::vector<void *> ptrs(N);
    std::vector<size_t> sizes(N);

    for (int i = 0; i < N; ++i) {
        sizes[i] = ps * static_cast<size_t>(1 + (i % 4));
        ptrs[i] = h.malloc(sizes[i]);
        TASK_CHECK(ptrs[i] != nullptr);
        std::memset(ptrs[i], 0xA0 + (i & 0x3F), sizes[i]);
    }

    // Four threads free disjoint ranges of objects allocated by the main
    // thread: genuine cross-thread release through the same guarded heap.
    auto free_range = [&](int lo, int hi) {
        for (int i = lo; i < hi; ++i) {
            (void)h.free(ptrs[i]);
        }
    };
    std::thread t0(free_range, 0, 6);
    std::thread t1(free_range, 6, 12);
    std::thread t2(free_range, 12, 18);
    std::thread t3(free_range, 18, 24);
    t0.join();
    t1.join();
    t2.join();
    t3.join();

    for (int i = 0; i < N; ++i) {
        TASK_CHECK(h.getSize(ptrs[i]) == 0);
    }

    // Slots and mappings are reusable after cross-thread release.
    for (int i = 0; i < 8; ++i) {
        void * p = h.malloc(ps);
        TASK_CHECK(p != nullptr);
        std::memset(p, 0x11, ps);
        TASK_CHECK(h.free(p));
    }

    TASK_CHECK(diehard_guard_end() == 0);
    return 0;
}

int case_concurrency_others_survive_free_reuse() {
    Pipe rec;
    TASK_CHECK(diehard_guard_begin(rec.w, 8) == 0);

    const size_t ps = page_size();
    LargeHeap<diehard_guard::GuardMapper> h;

    const size_t sa = 2 * ps;
    const size_t sb = 3 * ps;
    const size_t sc = 4 * ps;
    unsigned char * a = static_cast<unsigned char *>(h.malloc(sa));
    unsigned char * b = static_cast<unsigned char *>(h.malloc(sb));
    unsigned char * c = static_cast<unsigned char *>(h.malloc(sc));
    TASK_CHECK(a && b && c);
    std::memset(a, 0x11, sa);
    std::memset(b, 0x22, sb);
    std::memset(c, 0x33, sc);

    TASK_CHECK(h.free(b));  // Remove only B.
    TASK_CHECK(h.getSize(a) == sa);
    TASK_CHECK(h.getSize(c) == sc);
    TASK_CHECK(a[0] == 0x11 && a[sa - 1] == 0x11);
    TASK_CHECK(c[0] == 0x33 && c[sc - 1] == 0x33);

    // Duplicate free and unknown-query must not remove the surviving mappings.
    TASK_CHECK(!h.free(b));
    TASK_CHECK(h.getSize(reinterpret_cast<void *>(reinterpret_cast<uintptr_t>(b))) == 0);
    TASK_CHECK(h.getSize(a) == sa && h.getSize(c) == sc);
    TASK_CHECK(a[sa / 2] == 0x11 && c[sc / 2] == 0x33);

    // Reuse the freed slot for a new object.
    unsigned char * d = static_cast<unsigned char *>(h.malloc(ps));
    TASK_CHECK(d != nullptr);
    std::memset(d, 0x44, ps);
    TASK_CHECK(d[ps - 1] == 0x44);

    TASK_CHECK(h.free(a));
    TASK_CHECK(h.free(c));
    TASK_CHECK(h.free(d));
    TASK_CHECK(diehard_guard_end() == 0);
    return 0;
}

int case_concurrency_lock_reentrancy_subprocess() {
    const size_t ps = page_size();
    Pipe rec;
    TASK_CHECK(rec.w >= 0);

    pid_t pid = ::fork();
    TASK_CHECK(pid >= 0);
    if (pid == 0) {
        rec.close_r();
        child_churn_with_fault(rec.w);
    }
    rec.close_w();

    std::vector<diehard_guard_record_t> recs;
    TASK_CHECK(read_records(rec.r, 1, recs));
    const diehard_guard_record_t & r = recs[0];
    TASK_CHECK(record_matches(r, DIEHARD_GUARD_SIDE_BACK, kLarge, ps));

    int status = 0;
    TASK_CHECK(reap_bounded(pid, &status));  // Bounded: no deadlock/hang.
    TASK_CHECK(WIFSIGNALED(status));
    TASK_CHECK(WTERMSIG(status) == static_cast<int>(r.signal));
    return 0;
}

int case_concurrency_slot_identity_reuse() {
    const size_t ps = page_size();
    Pipe rec;
    TASK_CHECK(rec.w >= 0);

    pid_t pid = ::fork();
    TASK_CHECK(pid >= 0);
    if (pid == 0) {
        rec.close_r();
        child_slot_identity_reuse(rec.w);
    }
    rec.close_w();

    std::vector<diehard_guard_record_t> recs;
    TASK_CHECK(read_records(rec.r, 1, recs));
    const diehard_guard_record_t & r = recs[0];

    // The slot (and possibly the virtual address) was reused, but the
    // identity counter must not be: this is the second allocation.
    TASK_CHECK(r.allocation_id == 2);
    TASK_CHECK(record_matches(r, DIEHARD_GUARD_SIDE_BACK, kLarge, ps));

    int status = 0;
    TASK_CHECK(reap_bounded(pid, &status));
    TASK_CHECK(WIFSIGNALED(status));
    TASK_CHECK(WTERMSIG(status) == static_cast<int>(r.signal));
    return 0;
}

}  // namespace

const struct task_case task_cases[] = {
    {"layout", "direct_large_rw_free",            case_layout_direct_large_rw_free},
    {"layout", "production_xxmalloc_guarded",     case_layout_production_xxmalloc},
    {"layout", "overflow_rejected",               case_layout_overflow_rejected},
    {"layout", "slot_exhaustion_then_reuse",       case_layout_slot_exhaustion},
    {"layout", "begin_end_lifecycle",              case_layout_begin_end_lifecycle},

    {"signals", "front_back_records",              case_signals_front_back_records},
    {"signals", "forward_siginfo_handler",         case_signals_forward_siginfo_handler},
    {"signals", "forward_plain_handler",            case_signals_forward_plain_handler},
    {"signals", "reject_unsupported_disposition",  case_signals_reject_unsupported_disposition},
    {"signals", "nonheap_passthrough",             case_signals_nonheap_passthrough},

    {"concurrency", "cross_thread_free",           case_concurrency_cross_thread_free},
    {"concurrency", "others_survive_free_reuse",   case_concurrency_others_survive_free_reuse},
    {"concurrency", "lock_reentrancy_subprocess",   case_concurrency_lock_reentrancy_subprocess},
    {"concurrency", "slot_identity_after_reuse",   case_concurrency_slot_identity_reuse},
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
