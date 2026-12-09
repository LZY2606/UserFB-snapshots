// crashinj: fault-injection shim for binlog crash testing (macOS, DYLD_INSERT_LIBRARIES).
//
// Every write(2)/writev(2)/pwrite(2) that targets a file named binlog.* and
// carries at least one non-zero byte is counted as a "data write".  Calls that
// only write zero bytes (space preallocation) are passed through uncounted.
//
// Environment:
//   CRASHINJ_AT_WRITE=K   on the K-th data write, write only the first
//                         floor(CRASHINJ_FRAC * len) bytes, then SIGKILL self.
//   CRASHINJ_FRAC=F       fraction in [0,1), default 0.5.
//   CRASHINJ_AT_UNLINK=M  SIGKILL self right after the M-th unlink of a binlog.* file.
//   CRASHINJ_STATS=path   8-byte counters {data writes, data bytes, unlinks, all binlog bytes}
//                         are kept up to date in this file (mmap), so they survive SIGKILL.
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/param.h>
#include <sys/uio.h>
#include <unistd.h>

#define DYLD_INTERPOSE(_r, _o)                                                 \
    __attribute__((used)) static struct {                                      \
        const void *r;                                                         \
        const void *o;                                                         \
    } _interpose_##_o __attribute__((section("__DATA,__interpose"))) = {      \
        (const void *)(unsigned long)&_r, (const void *)(unsigned long)&_o};

static long at_write = -1, at_unlink = -1;
static double frac = 0.5;
static uint64_t local_stats[4];
static uint64_t *stats = local_stats;
static int inited;

static void
init(void)
{
    char *s;
    if (inited) return;
    inited = 1;
    if ((s = getenv("CRASHINJ_AT_WRITE"))) at_write = atol(s);
    if ((s = getenv("CRASHINJ_AT_UNLINK"))) at_unlink = atol(s);
    if ((s = getenv("CRASHINJ_FRAC"))) frac = atof(s);
    if ((s = getenv("CRASHINJ_STATS"))) {
        int fd = open(s, O_RDWR | O_CREAT, 0600);
        if (fd >= 0) {
            if (ftruncate(fd, sizeof local_stats) == 0) {
                void *p = mmap(0, sizeof local_stats, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
                if (p != MAP_FAILED) stats = p;
            }
            close(fd);
        }
    }
}

static int
isbinlogpath(const char *path)
{
    const char *b = strrchr(path, '/');
    b = b ? b + 1 : path;
    return strncmp(b, "binlog.", 7) == 0;
}

static int
isbinlogfd(int fd)
{
    char p[MAXPATHLEN];
    if (fcntl(fd, F_GETPATH, p) == -1) return 0;
    return isbinlogpath(p);
}

static int
nonzero(const void *buf, size_t n)
{
    const unsigned char *c = buf;
    for (size_t i = 0; i < n; i++)
        if (c[i]) return 1;
    return 0;
}

static void
die(void)
{
    kill(getpid(), SIGKILL);
    for (;;) pause();
}

// returns number of bytes to actually write; may not return (crash)
static size_t
account(size_t len, int data, int *crash)
{
    *crash = 0;
    stats[3] += len;
    if (!data) return len;
    stats[0]++;
    if (at_write > 0 && (long)stats[0] == at_write) {
        *crash = 1;
        size_t n = (size_t)(frac * (double)len);
        if (n >= len) n = len ? len - 1 : 0;
        stats[1] += n;
        return n;
    }
    stats[1] += len;
    return len;
}

static ssize_t
my_write(int fd, const void *buf, size_t len)
{
    init();
    if (len == 0 || !isbinlogfd(fd)) return write(fd, buf, len);
    int crash;
    size_t n = account(len, nonzero(buf, len), &crash);
    if (crash) {
        if (n) write(fd, buf, n);
        die();
    }
    return write(fd, buf, len);
}
DYLD_INTERPOSE(my_write, write)

static ssize_t
my_pwrite(int fd, const void *buf, size_t len, off_t off)
{
    init();
    if (len == 0 || !isbinlogfd(fd)) return pwrite(fd, buf, len, off);
    int crash;
    size_t n = account(len, nonzero(buf, len), &crash);
    if (crash) {
        if (n) pwrite(fd, buf, n, off);
        die();
    }
    return pwrite(fd, buf, len, off);
}
DYLD_INTERPOSE(my_pwrite, pwrite)

static ssize_t
my_writev(int fd, const struct iovec *iov, int cnt)
{
    init();
    if (!isbinlogfd(fd)) return writev(fd, iov, cnt);
    size_t len = 0;
    int data = 0;
    for (int i = 0; i < cnt; i++) {
        len += iov[i].iov_len;
        if (!data && nonzero(iov[i].iov_base, iov[i].iov_len)) data = 1;
    }
    if (len == 0) return writev(fd, iov, cnt);
    int crash;
    size_t n = account(len, data, &crash);
    if (crash) {
        for (int i = 0; i < cnt && n; i++) {
            size_t k = iov[i].iov_len < n ? iov[i].iov_len : n;
            write(fd, iov[i].iov_base, k);
            n -= k;
        }
        die();
    }
    return writev(fd, iov, cnt);
}
DYLD_INTERPOSE(my_writev, writev)

static void
after_unlink(const char *path, int r)
{
    if (r == 0 && isbinlogpath(path)) {
        stats[2]++;
        if (at_unlink > 0 && (long)stats[2] == at_unlink) die();
    }
}

static int
my_unlink(const char *path)
{
    init();
    int r = unlink(path);
    after_unlink(path, r);
    return r;
}
DYLD_INTERPOSE(my_unlink, unlink)

static int
my_unlinkat(int dfd, const char *path, int flags)
{
    init();
    int r = unlinkat(dfd, path, flags);
    after_unlink(path, r);
    return r;
}
DYLD_INTERPOSE(my_unlinkat, unlinkat)

static int
my_rename(const char *from, const char *to)
{
    init();
    int r = rename(from, to);
    after_unlink(from, r);
    return r;
}
DYLD_INTERPOSE(my_rename, rename)
