/*
 * examples/guard_fault.cpp
 *
 * Demonstrates the guarded large-object mode end to end.
 *
 * For each side (front and back guard page) a child process enters
 * guarded mode through the C API, allocates a large object through the
 * real production entry point (xxmalloc), and writes one byte outside
 * the accessible data region.  The fault is reported on a non-blocking
 * pipe; the parent validates the fixed-layout record and confirms the
 * child really terminated because of that signal.
 */

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>

#include "guard_api.h"

extern "C" void * xxmalloc(size_t);
extern "C" void xxfree(void *);
extern "C" size_t xxmalloc_usable_size(void *);

namespace {

const size_t kRequested = (2u * 1024u * 1024u) + 17u; // 2 MiB + 17

struct Pipe {
  int read_fd = -1;
  int write_fd = -1;
};

bool make_pipe(Pipe & p) {
#ifdef __APPLE__
  int fds[2];
  if (pipe(fds) != 0) return false;
  fcntl(fds[0], F_SETFL, O_NONBLOCK);
  fcntl(fds[1], F_SETFL, O_NONBLOCK);
  p.read_fd = fds[0];
  p.write_fd = fds[1];
#else
  int fds[2];
  if (pipe2(fds, O_CLOEXEC | O_NONBLOCK) != 0) return false;
  p.read_fd = fds[0];
  p.write_fd = fds[1];
#endif
  return true;
}

bool read_report(int fd, diehard_guard_report * out) {
  auto * raw = reinterpret_cast<unsigned char *>(out);
  size_t got = 0;
  for (int attempt = 0; attempt < 2000 && got < sizeof(*out); ++attempt) {
    ssize_t n = read(fd, raw + got, sizeof(*out) - got);
    if (n > 0) {
      got += static_cast<size_t>(n);
      continue;
    }
    if (n == 0) return false;
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
      usleep(1000); // report is written from the child's signal handler
      continue;
    }
    return false;
  }
  return got == sizeof(*out);
}

[[noreturn]] void fail(const char * why) {
  std::fprintf(stderr, "guard_fault: %s\n", why);
  std::_Exit(1);
}

/* Runs in the child and never returns. */
[[noreturn]] void child_trigger(int write_fd, int side) {
  if (diehard_guard_begin(write_fd, 4) != 0) fail("begin");

  unsigned char * obj = static_cast<unsigned char *>(xxmalloc(kRequested));
  if (!obj) fail("xxmalloc");
  obj[0] = 1;
  obj[kRequested - 1] = 2;

  // Locate the accessible extent via the allocator's own size query so
  // the example faults exactly one byte outside the mapped data region
  // (the request itself is rounded by the layers above LargeHeap).
  size_t extent = xxmalloc_usable_size(obj);
  size_t page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  extent = ((extent + page - 1) / page) * page;
  if (side == DIEHARD_GUARD_SIDE_FRONT) {
    obj[-1] = 0x7f; // one byte before the data region
  } else {
    obj[extent] = 0x7f; // one byte after the data region
  }
  fail("out-of-bounds write did not fault");
}

} // namespace

int main() {
  const size_t page = static_cast<size_t>(sysconf(_SC_PAGESIZE));

  for (int side = DIEHARD_GUARD_SIDE_FRONT; side <= DIEHARD_GUARD_SIDE_BACK;
       ++side) {
    Pipe p;
    if (!make_pipe(p)) fail("pipe");
    pid_t pid = fork();
    if (pid < 0) fail("fork");
    if (pid == 0) {
      close(p.read_fd);
      child_trigger(p.write_fd, side);
    }

    diehard_guard_report report;
    std::memset(&report, 0, sizeof report);
    bool got = read_report(p.read_fd, &report);

    close(p.read_fd);

    int status = 0;
    if (waitpid(pid, &status, 0) != pid) fail("waitpid");
    if (!got) fail("no report");
    if (!WIFSIGNALED(status)) fail("child was not killed by a signal");

    int signal_number = WTERMSIG(status);
    if (signal_number != SIGSEGV && signal_number != SIGBUS) {
      fail("child died from an unexpected signal");
    }
    if (report.version != DIEHARD_GUARD_REPORT_VERSION) fail("version");

    if (report.allocation_id == 0) fail("allocation_id");
    // Reported size is the size received by LargeHeap, i.e. the request
    // after the outer layers' minimum/alignment rounding.
    if (report.size == 0) fail("zero size");
    if (report.size > kRequested + 64) fail("size");
    uint64_t expected_extent =
        ((report.size + page - 1) / page) * static_cast<uint64_t>(page);
    if (report.extent != expected_extent) fail("extent");
    if (report.side != static_cast<uint32_t>(side)) fail("side");
    if (report.signal != static_cast<uint32_t>(signal_number)) fail("signal");
    if (report.user == 0 || report.fault == 0) fail("addresses");
    if (report.user % page != 0) fail("user alignment");
    if (side == DIEHARD_GUARD_SIDE_FRONT) {
      if (report.fault >= report.user) fail("front fault address");
      if (report.user - report.fault >= page) fail("front fault distance");
    } else {
      if (report.user + report.extent != report.fault) {
        fail("back fault address");
      }
    }

    std::printf("SIDE %d id=%llu user=%#llx size=%llu extent=%llu fault=%#llx "
                "sig=%u OK\n",
                side,
                static_cast<unsigned long long>(report.allocation_id),
                static_cast<unsigned long long>(report.user),
                static_cast<unsigned long long>(report.size),
                static_cast<unsigned long long>(report.extent),
                static_cast<unsigned long long>(report.fault), report.signal);
  }

  std::printf("GUARD_FAULT_EXAMPLE_COMPLETE\n");
  return 0;
}
