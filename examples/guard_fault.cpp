// -*- C++ -*-

/**
 * @file guard_fault.cpp
 * @brief Demonstrates the DieHard large-object guard-page attribution mode.
 *
 * The parent process creates a non-blocking report pipe and forks two
 * children.  Each child switches the guard mode on (diehard_guard_begin),
 * allocates a large object through the production xxmalloc/xxfree entry
 * point (which reaches TheLargeHeap with DIEHARD_GUARDED_LARGE=1), and
 * triggers one out-of-bounds access:
 *
 *   - child "front": one-byte underflow at p[-1]  -> front guard page, side 1
 *   - child "back" : write at p[size]            -> back guard page,  side 2
 *
 * The parent reads the fixed-layout records from the pipe, checks every
 * field (version, ids, addresses, sizes, extent, fault address, side and
 * signal), and verifies with waitpid(2) that each child really terminated
 * from the same signal reported in its record.
 *
 * Build (via task_support/run.sh target) and run:
 *   .task-build/guard_fault
 *
 * Exit status 0 means all parent-side checks passed.
 */

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cerrno>
#include <ctime>

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include "guard_api.h"

extern "C" void * xxmalloc(size_t);
extern "C" void xxfree(void *);

namespace {

constexpr size_t kLargeSize = 2u * 1024u * 1024u;  // Above DieHard's 1 MiB small-heap cap.
constexpr int kReadTimeoutMs = 30000;
constexpr int kReapTimeoutMs = 30000;

[[noreturn]] void fail(const char * message) {
    std::fprintf(stderr, "guard_fault: %s\n", message);
    _Exit(1);
}

/// Read exactly @p n bytes or fail/timeout.  Returns false on EOF/timeout.
bool read_full_bounded(int fd, void * buffer, size_t n, int timeout_ms) {
    auto * out = static_cast<unsigned char *>(buffer);
    size_t got = 0;
    const int step_ms = 100;
    int waited = 0;
    while (got < n) {
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = ::poll(&pfd, 1, step_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (pr == 0) {
            waited += step_ms;
            if (waited >= timeout_ms) return false;
            continue;
        }
        if ((pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            // Drain whatever is available before declaring EOF.
        }
        ssize_t r = ::read(fd, out + got, n - got);
        if (r < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) {
                continue;
            }
            return false;
        }
        if (r == 0) {
            return false;  // EOF before the full record set arrived.
        }
        got += static_cast<size_t>(r);
    }
    return true;
}

/// Reap a child, bounded.  Returns true and fills @p status on success.
bool reap_bounded(pid_t pid, int * status, int timeout_ms) {
    int waited = 0;
    for (;;) {
        pid_t r = ::waitpid(pid, status, WNOHANG);
        if (r == pid) return true;
        if (r < 0) return false;
        if (waited >= timeout_ms) {
            (void) ::kill(pid, SIGKILL);
            (void) ::waitpid(pid, status, 0);
            return false;
        }
        struct timespec ts {0, 20 * 1000 * 1000};  // 20 ms
        (void) ::nanosleep(&ts, nullptr);
        waited += 20;
    }
}

/// Child scenario.  @p which == 0 -> front-page fault, == 1 -> back-page fault.
void run_child(int report_fd, int which) {
    if (diehard_guard_begin(report_fd, 8) != 0) {
        const char msg[] = "diehard_guard_begin failed in child\n";
        (void) ::write(2, msg, sizeof(msg) - 1);
        _Exit(20);
    }

    unsigned char * p = static_cast<unsigned char *>(xxmalloc(kLargeSize));
    if (p == nullptr) {
        const char msg[] = "xxmalloc returned NULL in child\n";
        (void) ::write(2, msg, sizeof(msg) - 1);
        _Exit(21);
    }
    std::memset(p, 0x5a, kLargeSize);
    p[kLargeSize - 1] = 0xa5;

    if (which == 0) {
        // Exactly one byte before the user pointer: inside the front guard page.
        volatile unsigned char * q = p;
        q[-1] = static_cast<unsigned char>(0xab);
    } else {
        // kLargeSize is a multiple of the runtime page size on every
        // supported platform (4K/16K/64K), so the data extent equals
        // kLargeSize and p[kLargeSize] is the first back-guard byte.
        volatile unsigned char * q = p;
        q[kLargeSize] = static_cast<unsigned char>(0xcd);
    }

    // The handler chains the fault to SIG_DFL; reaching here is impossible.
    _Exit(0);
}

int validate_record(const diehard_guard_record_t & rec,
                    uint32_t expected_side, size_t page_size) {
    if (rec.version != DIEHARD_GUARD_RECORD_VERSION) {
        std::fprintf(stderr, "bad version %llu\n",
                     (unsigned long long)rec.version);
        return 1;
    }
    if (rec.side != expected_side) {
        std::fprintf(stderr, "side mismatch: got %u expected %u\n",
                     rec.side, expected_side);
        return 1;
    }
    if (rec.signal != static_cast<uint32_t>(SIGSEGV) &&
        rec.signal != static_cast<uint32_t>(SIGBUS)) {
        std::fprintf(stderr, "unexpected signal %u\n", rec.signal);
        return 1;
    }
    if (rec.size != kLargeSize) {
        std::fprintf(stderr, "size mismatch: %llu != %zu\n",
                     (unsigned long long)rec.size, kLargeSize);
        return 1;
    }
    if (rec.extent != kLargeSize) {
        std::fprintf(stderr, "extent mismatch: %llu != %zu\n",
                     (unsigned long long)rec.extent, kLargeSize);
        return 1;
    }
    if ((rec.user % page_size) != 0) {
        std::fprintf(stderr, "user %llx not page aligned (ps=%zu)\n",
                     (unsigned long long)rec.user, page_size);
        return 1;
    }
    if (rec.allocation_id == 0) {
        std::fprintf(stderr, "allocation_id must be >= 1\n");
        return 1;
    }
    if (expected_side == DIEHARD_GUARD_SIDE_FRONT) {
        if (rec.fault != rec.user - 1ULL) {
            std::fprintf(stderr, "front fault %llx != user-1 %llx\n",
                         (unsigned long long)rec.fault,
                         (unsigned long long)(rec.user - 1));
            return 1;
        }
    } else {
        if (rec.fault != rec.user + rec.extent) {
            std::fprintf(stderr, "back fault %llx != user+extent %llx\n",
                         (unsigned long long)rec.fault,
                         (unsigned long long)(rec.user + rec.extent));
            return 1;
        }
    }
    return 0;
}

void print_record(const char * tag, const diehard_guard_record_t & rec) {
    std::printf("GUARD_EXAMPLE %s id=%llu user=0x%llx size=%llu "
                "extent=%llu fault=0x%llx side=%u signal=%u\n",
                tag,
                (unsigned long long)rec.allocation_id,
                (unsigned long long)rec.user,
                (unsigned long long)rec.size,
                (unsigned long long)rec.extent,
                (unsigned long long)rec.fault,
                rec.side, rec.signal);
}

}  // namespace

int main() {
    const size_t page_size = static_cast<size_t>(::sysconf(_SC_PAGESIZE));
    if (page_size == 0) fail("sysconf(_SC_PAGESIZE) failed");

    int pipe_fd[2];
    if (::pipe(pipe_fd) != 0) fail("pipe() failed");
    // The report write end is required to be non-blocking.
    int fl = ::fcntl(pipe_fd[1], F_GETFL);
    if (fl < 0 || ::fcntl(pipe_fd[1], F_SETFL, fl | O_NONBLOCK) != 0) {
        fail("fcntl(O_NONBLOCK) failed");
    }
    (void) ::fcntl(pipe_fd[0], F_SETFD, FD_CLOEXEC);
    (void) ::fcntl(pipe_fd[1], F_SETFD, FD_CLOEXEC);

    pid_t pid_front = ::fork();
    if (pid_front < 0) fail("fork(front) failed");
    if (pid_front == 0) {
        ::close(pipe_fd[0]);
        run_child(pipe_fd[1], 0);
        _Exit(0);
    }

    pid_t pid_back = ::fork();
    if (pid_back < 0) fail("fork(back) failed");
    if (pid_back == 0) {
        ::close(pipe_fd[0]);
        run_child(pipe_fd[1], 1);
        _Exit(0);
    }

    // Parent keeps only the read end.
    ::close(pipe_fd[1]);

    diehard_guard_record_t records[2] = {};
    if (!read_full_bounded(pipe_fd[0], records, sizeof(records),
                           kReadTimeoutMs)) {
        fail("timed out or EOF while reading guard records");
    }
    ::close(pipe_fd[0]);

    const diehard_guard_record_t * front_rec = nullptr;
    const diehard_guard_record_t * back_rec = nullptr;
    for (const auto & rec : records) {
        if (rec.side == DIEHARD_GUARD_SIDE_FRONT) front_rec = &rec;
        if (rec.side == DIEHARD_GUARD_SIDE_BACK) back_rec = &rec;
    }
    if (front_rec == nullptr || back_rec == nullptr) {
        fail("did not receive exactly one front and one back record");
    }

    if (validate_record(*front_rec, DIEHARD_GUARD_SIDE_FRONT, page_size) != 0) {
        return 1;
    }
    if (validate_record(*back_rec, DIEHARD_GUARD_SIDE_BACK, page_size) != 0) {
        return 1;
    }
    print_record("front", *front_rec);
    print_record("back ", *back_rec);

    int status_front = 0;
    int status_back = 0;
    if (!reap_bounded(pid_front, &status_front, kReapTimeoutMs) ||
        !reap_bounded(pid_back, &status_back, kReapTimeoutMs)) {
        fail("timed out waiting for a faulting child");
    }

    if (!WIFSIGNALED(status_front) ||
        WTERMSIG(status_front) != static_cast<int>(front_rec->signal)) {
        std::fprintf(stderr,
                     "front child did not die from record signal: "
                     "status=0x%x\n", status_front);
        return 1;
    }
    if (!WIFSIGNALED(status_back) ||
        WTERMSIG(status_back) != static_cast<int>(back_rec->signal)) {
        std::fprintf(stderr,
                     "back child did not die from record signal: "
                     "status=0x%x\n", status_back);
        return 1;
    }

    std::printf("GUARD_EXAMPLE front_child killed by signal %d\n",
                WTERMSIG(status_front));
    std::printf("GUARD_EXAMPLE back_child  killed by signal %d\n",
                WTERMSIG(status_back));
    std::printf("GUARD_EXAMPLE_COMPLETE records=2 page_size=%zu\n",
                page_size);
    return 0;
}
